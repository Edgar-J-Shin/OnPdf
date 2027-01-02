#include "onpdf/core/engine/pdfium_worker.h"
#include "onpdf/core/platform/path.h"

#include "../test_support.h"
#include "dialog_helpers.h"
#include "document_tab_bar.h"
#include "document_view.h"
#include "main_window.h"
#include "print_job.h"
#include "ui_dispatcher.h"
#include <QAbstractButton>
#include <QAction>
#include <QApplication>
#include <QDropEvent>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QInputDialog>
#include <QMessageBox>
#include <QMimeData>
#include <QPageRanges>
#include <QPageSize>
#include <QPrintDialog>
#include <QPrinter>
#include <QProgressDialog>
#include <QStringList>
#include <QTemporaryDir>
#include <QTimer>
#include <QUrl>
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <gtest/gtest.h>
#include <memory>
#include <string>

namespace onpdf::app {
namespace {

using onpdf::test::find_any_dialog;
using onpdf::test::open_dialog_count;
using onpdf::test::spin_until;
using onpdf::test::testdata;
using onpdf::test::when_dialog;

struct Box {
  int left = 1 << 30, top = 1 << 30, right = -1, bottom = -1, count = 0;
  [[nodiscard]] double cx() const { return (left + right) / 2.0; }
  [[nodiscard]] double cy() const { return (top + bottom) / 2.0; }
};

// 조건에 맞는 픽셀의 경계 상자
template <class Pred>
Box find_pixels(const Bitmap& bmp, Pred pred) {
  Box box;
  for (int y = 0; y < bmp.height; ++y) {
    const auto* row =
        bmp.pixels.data() + static_cast<std::size_t>(y) * static_cast<std::size_t>(bmp.stride);
    for (int x = 0; x < bmp.width; ++x) {
      const auto* p = row + static_cast<std::size_t>(x) * 4;
      if (pred(p[2], p[1], p[0])) {
        box.left = std::min(box.left, x);
        box.top = std::min(box.top, y);
        box.right = std::max(box.right, x);
        box.bottom = std::max(box.bottom, y);
        ++box.count;
      }
    }
  }
  return box;
}

bool blue(int r, int g, int b) {
  return b > 180 && r < 80 && g < 80;
}
bool green(int r, int g, int b) {
  return g > 100 && r < 80 && b < 80;
}
bool red(int r, int g, int b) {
  return r > 160 && g < 80 && b < 80;
}

class PrintTest : public ::testing::Test {
 protected:
  PrintTest() : worker_(options()), window_(worker_, dispatcher_) {
    window_.resize(900, 900);
    window_.show();
  }
  static engine::PdfiumWorker::Options options() {
    engine::PdfiumWorker::Options o;
    o.use_system_fonts = false;
    return o;
  }
  bool open(const char* name) {
    window_.open_file(QString::fromStdString(onpdf::path_to_utf8(testdata(name))));
    return spin_until([&] {
      return window_.windowTitle().contains(QString::fromUtf8(name)) &&
             window_.document_view()->has_document();
    });
  }
  std::unique_ptr<QPrinter> pdf_printer(const QString& file) {
    auto printer = std::make_unique<QPrinter>(QPrinter::HighResolution);
    printer->setOutputFormat(QPrinter::PdfFormat);
    printer->setOutputFileName(dir_.filePath(file));
    printer->setPageSize(QPageSize(QPageSize::Letter));
    return printer;
  }
  // 인쇄를 끝까지 기다린다
  bool print_and_wait(QPrinter& printer) {
    if (!window_.print_with(printer)) return false;
    return spin_until(
        [&] { return window_.print_job() != nullptr && !window_.print_job()->active(); });
  }
  // 출력 PDF 를 같은 워커로 연다
  Result<engine::DocumentHandle> open_output(const QString& file) {
    auto f = engine::DocumentHandle::open(worker_,
                                          onpdf::path_from_utf8(dir_.filePath(file).toStdString()));
    return f.get();
  }
  Result<Bitmap> render(const engine::DocumentHandle& doc, int page, float scale = 0.25f) {
    engine::RenderOptions o;
    o.scale = scale;
    return doc.render_page(page, o).get();
  }

  QTemporaryDir dir_;
  UiDispatcher dispatcher_;
  engine::PdfiumWorker worker_;
  MainWindow window_;
};

TEST_F(PrintTest, PrintsAllPagesFittedAndRotated) {
  ASSERT_TRUE(open("simple.pdf"));
  EXPECT_TRUE(window_.print_action()->isEnabled());
  auto printer = pdf_printer("simple.pdf");
  ASSERT_TRUE(print_and_wait(*printer));
  const PrintJob* job = window_.print_job();
  EXPECT_EQ(job->printed_sheets(), 2);
  EXPECT_TRUE(job->failed_pages().empty());
  EXPECT_LE(job->max_in_flight(), PrintJob::kMaxInFlight);
  std::printf("[print] max draw ms (300 dpi Letter): %lld\n",
              static_cast<long long>(job->max_draw_ms()));

  auto out = open_output("simple.pdf");
  ASSERT_TRUE(out) << out.error().message;
  ASSERT_EQ(out->info().page_count, 2);
  for (const auto& size : out->info().page_sizes) {  // 두 쪽 모두 세로 Letter 용지
    EXPECT_NEAR(size.width, 612.0, 1.0);
    EXPECT_NEAR(size.height, 792.0, 1.0);
  }
  // 1쪽: 원본 파란 사각형이 위쪽 왼편에
  auto p0 = render(*out, 0);
  ASSERT_TRUE(p0) << p0.error().message;
  const Box b = find_pixels(*p0, blue);
  ASSERT_GT(b.count, 50);
  EXPECT_LT(b.cx(), p0->width / 2.0);
  EXPECT_LT(b.cy(), p0->height / 2.0);
  // 2쪽(가로): 반시계 90° 회전 → 원본 왼쪽 가운데의 녹색 사각형이 아래쪽 오른편으로
  auto p1 = render(*out, 1);
  ASSERT_TRUE(p1) << p1.error().message;
  const Box g = find_pixels(*p1, green);
  ASSERT_GT(g.count, 50);
  EXPECT_GT(g.cx(), p1->width / 2.0);
  EXPECT_GT(g.cy(), p1->height / 2.0);
}

TEST_F(PrintTest, PageRangeCurrentPageAndCopies) {
  ASSERT_TRUE(open("simple.pdf"));
  {
    auto printer = pdf_printer("range.pdf");
    QPageRanges ranges;
    ranges.addRange(2, 2);
    printer->setPageRanges(ranges);
    printer->setPrintRange(QPrinter::PageRange);
    ASSERT_TRUE(print_and_wait(*printer));
    auto out = open_output("range.pdf");
    ASSERT_TRUE(out) << out.error().message;
    EXPECT_EQ(out->info().page_count, 1);
    auto p = render(*out, 0);
    ASSERT_TRUE(p);
    EXPECT_GT(find_pixels(*p, green).count, 50);  // 2쪽 내용
  }
  {
    window_.document_view()->go_to_page(0);
    auto printer = pdf_printer("current.pdf");
    printer->setPrintRange(QPrinter::CurrentPage);
    ASSERT_TRUE(print_and_wait(*printer));
    auto out = open_output("current.pdf");
    ASSERT_TRUE(out);
    EXPECT_EQ(out->info().page_count, 1);
  }
  {
    auto printer = pdf_printer("copies.pdf");
    printer->setCopyCount(2);
    printer->setCollateCopies(true);
    const bool driver_copies = printer->supportsMultipleCopies();
    ASSERT_TRUE(print_and_wait(*printer));
    auto out = open_output("copies.pdf");
    ASSERT_TRUE(out);
    // 인쇄 장치가 매수를 처리하지 않으면 앱이 반복한다 (한 부씩: 1,2,1,2)
    EXPECT_EQ(out->info().page_count, driver_copies ? 2 : 4);
    if (!driver_copies) {
      auto third = render(*out, 2);
      ASSERT_TRUE(third);
      EXPECT_GT(find_pixels(*third, blue).count, 50);  // 세 번째 장 = 1쪽
    }
  }
}

TEST_F(PrintTest, PrintFlagsAnnotations) {
  ASSERT_TRUE(open("print-flags.pdf"));
  auto printer = pdf_printer("flags.pdf");
  QPageRanges ranges;
  ranges.addRange(1, 1);
  printer->setPageRanges(ranges);
  printer->setPrintRange(QPrinter::PageRange);
  ASSERT_TRUE(print_and_wait(*printer));
  // 문서가 /PrintScaling None → 실제 크기
  EXPECT_EQ(window_.print_job()->request().scaling, view::PrintScaling::kActualSize);
  auto out = open_output("flags.pdf");
  ASSERT_TRUE(out);
  auto p = render(*out, 0);
  ASSERT_TRUE(p);
  EXPECT_GT(find_pixels(*p, red).count, 50);   // 인쇄 전용 주석은 나온다
  EXPECT_EQ(find_pixels(*p, green).count, 0);  // 화면 전용 주석은 빠진다
}

TEST_F(PrintTest, GrayscaleAndLowResolutionRequests) {
  ASSERT_TRUE(open("print-low-res.pdf"));
  auto printer = pdf_printer("gray.pdf");
  printer->setColorMode(QPrinter::GrayScale);
  ASSERT_TRUE(print_and_wait(*printer));
  EXPECT_TRUE(window_.print_job()->request().grayscale);
  EXPECT_FALSE(window_.print_job()->request().high_quality);  // 저해상도 권한 → 150 DPI
  auto out = open_output("gray.pdf");
  ASSERT_TRUE(out);
  auto p = render(*out, 0);
  ASSERT_TRUE(p);
  EXPECT_EQ(find_pixels(*p, blue).count, 0);  // 파란색이 회색으로
}

// 인쇄 금지 문서: 동작은 켜 두고(권한 암호 해제 안내로 이어진다, #23) 인쇄 자체는 거절한다
TEST_F(PrintTest, PermissionDeniedOffersUnlockInstead) {
  ASSERT_TRUE(open("encrypted-owner-only.pdf"));
  EXPECT_TRUE(window_.print_action()->isEnabled());
  EXPECT_EQ(window_.print_action()->statusTip(),
            QCoreApplication::translate(
                "onpdf::app::MainWindow",
                "This document does not allow printing. You can unlock it with its permissions "
                "password"));
  auto printer = pdf_printer("denied.pdf");
  EXPECT_FALSE(window_.print_with(*printer));
  EXPECT_EQ(window_.print_job(), nullptr);
  ASSERT_TRUE(open("simple.pdf"));
  EXPECT_TRUE(window_.print_action()->isEnabled());
  EXPECT_EQ(window_.print_action()->statusTip(),
            QCoreApplication::translate("onpdf::app::MainWindow", "Print the document"));
}

// ---- 권한 암호로 인쇄 해제 (#23) ----

QString mw_tr(const char* source) {
  return QCoreApplication::translate("onpdf::app::MainWindow", source);
}

// 해제 흐름의 모달 창에 자동으로 답한다: 안내 상자 → 수락, 암호 창 → passwords 를 차례로 (다 쓰면
// 취소), 해제 뒤 자동으로 뜨는 인쇄 대화상자 → 닫기. labels 에 암호 창의 라벨을 모은다
struct UnlockDriver {
  QStringList passwords;
  QStringList labels;
  bool question_seen = false;
  int print_dialogs_closed = 0;
  QTimer poll;
  explicit UnlockDriver(QStringList pw) : passwords(std::move(pw)) {
    poll.setInterval(10);
    QObject::connect(&poll, &QTimer::timeout, &poll, [this] {
      QWidget* modal = find_any_dialog();
      if (modal == nullptr) return;
      if (auto* box = qobject_cast<QMessageBox*>(modal);
          box != nullptr && box->objectName() == QStringLiteral("print_unlock_question")) {
        question_seen = true;
        for (QAbstractButton* button : box->buttons()) {
          if (box->buttonRole(button) == QMessageBox::AcceptRole) {
            button->click();
            return;
          }
        }
      }
      if (auto* input = qobject_cast<QInputDialog*>(modal);
          input != nullptr && input->objectName() == QStringLiteral("print_unlock_password")) {
        labels << input->labelText();
        if (passwords.isEmpty()) {
          input->reject();
        } else {
          input->setTextValue(passwords.takeFirst());
          input->accept();
        }
        return;
      }
      if (auto* print = qobject_cast<QPrintDialog*>(modal); print != nullptr) {
        ++print_dialogs_closed;
        print->reject();
      }
    });
    poll.start();
  }
};

TEST_F(PrintTest, OwnerPasswordUnlocksPrinting) {
  ASSERT_TRUE(open("encrypted-owner-only.pdf"));
  ASSERT_FALSE(window_.document_view()->has_document() &&
               window_.print_action()->statusTip() == mw_tr("Print the document"));
  window_.set_auto_print_after_unlock(false);  // 네이티브 인쇄 대화상자는 offscreen 에서 못 닫는다
  UnlockDriver driver({QStringLiteral("owner")});
  window_.print_action()->trigger();
  // 소유자 암호로 다시 열리면 권한이 전부 켜진다
  ASSERT_TRUE(spin_until([&] {
    return window_.print_action()->statusTip() == mw_tr("Print the document") &&
           open_dialog_count() == 0;
  }));
  EXPECT_TRUE(driver.question_seen);
  ASSERT_EQ(driver.labels.size(), 1);
  EXPECT_TRUE(driver.labels[0].contains(QStringLiteral("encrypted-owner-only.pdf")));
  EXPECT_TRUE(window_.document_view()->has_document());
  EXPECT_EQ(window_.print_action()->statusTip(), mw_tr("Print the document"));
  auto printer = pdf_printer("unlocked.pdf");
  ASSERT_TRUE(print_and_wait(*printer));
  auto out = open_output("unlocked.pdf");
  ASSERT_TRUE(out);
  EXPECT_EQ(out->info().page_count, 2);
}

TEST_F(PrintTest, WrongPermissionsPasswordAsksAgainAndCancelKeepsDocument) {
  ASSERT_TRUE(open("encrypted-owner-only.pdf"));
  UnlockDriver driver({QStringLiteral("nope")});  // 두 번째 창은 취소된다
  window_.print_action()->trigger();
  ASSERT_TRUE(spin_until([&] { return driver.labels.size() >= 2; }));
  EXPECT_TRUE(driver.labels[1].startsWith(mw_tr("Wrong password.")));
  ASSERT_TRUE(spin_until([&] { return open_dialog_count() == 0; }));
  EXPECT_TRUE(window_.document_view()->has_document()) << "틀린 암호는 기존 문서를 유지한다";
  EXPECT_EQ(window_.print_action()->statusTip(),
            mw_tr("This document does not allow printing. You can unlock it with its permissions "
                  "password"));
  EXPECT_EQ(driver.print_dialogs_closed, 0);
}

TEST_F(PrintTest, UserPasswordIsNotThePermissionsPassword) {
  ASSERT_TRUE(open("encrypted-owner-only.pdf"));
  UnlockDriver driver({QString()});  // 빈 사용자 암호: 열리지만 권한은 그대로
  window_.print_action()->trigger();
  ASSERT_TRUE(spin_until([&] { return driver.labels.size() >= 2; }));
  EXPECT_TRUE(driver.labels[1].startsWith(mw_tr("That is not the permissions password.")));
  ASSERT_TRUE(spin_until([&] { return open_dialog_count() == 0; }));
  EXPECT_TRUE(window_.document_view()->has_document());
  EXPECT_EQ(driver.print_dialogs_closed, 0);
}

TEST_F(PrintTest, ModifiedDocumentAsksToSaveBeforeUnlock) {
  // 인쇄 금지 + 내용 수정 허용: 텍스트 상자를 넣어 수정 상태로 만든다
  ASSERT_TRUE(open("perm-modify-only.pdf"));
  ASSERT_TRUE(window_.set_text_font(
      QString::fromStdString(onpdf::path_to_utf8(testdata("fonts") / "NotoSansKR-subset.ttf"))));
  ASSERT_TRUE(window_.add_text(0, {100.0, 100.0}, QStringLiteral("Modified")));
  ASSERT_TRUE(spin_until([&] {
    return window_.edit_controller()->is_modified() && !window_.edit_controller()->busy();
  }));
  bool save_question = false;
  QTimer poll;
  poll.setInterval(10);
  QObject::connect(&poll, &QTimer::timeout, &poll, [&] {
    auto* box = qobject_cast<QMessageBox*>(find_any_dialog());
    if (box == nullptr) return;
    if (box->objectName() == QStringLiteral("print_unlock_question")) {
      for (QAbstractButton* button : box->buttons()) {
        if (box->buttonRole(button) == QMessageBox::AcceptRole) button->click();
      }
    } else if (box->objectName() == QStringLiteral("save_changes_question")) {
      save_question = true;
      box->reject();  // 취소 → 해제 중단
    }
  });
  poll.start();
  window_.print_action()->trigger();
  ASSERT_TRUE(spin_until([&] { return save_question; }));
  ASSERT_TRUE(spin_until([&] { return open_dialog_count() == 0; }));
  EXPECT_TRUE(window_.edit_controller()->is_modified()) << "취소하면 문서는 그대로다";
}

// 한 턴에 한 장 (#225): 이벤트 하나(시작·렌더 결과·다음 턴 타이머)를 처리하는 동안 한 장만 그린다.
// 사본을 모으지 않으면 같은 쪽을 연달아 그리는데, 예전 코드는 그 사본들을 한 이벤트 안에서 모두
// 그렸다 (기계 속도·이벤트 순서와 무관한 결정적 검사 — 대기 호출로 재면 먼저 와 있던 렌더 결과가
// 새 턴에 그려도 실패로 잡혔다)
TEST_F(PrintTest, DrawsOneSheetPerEventTurn) {
  ASSERT_TRUE(open("simple.pdf"));
  auto printer = pdf_printer("turns.pdf");
  printer->setCopyCount(3);
  printer->setCollateCopies(false);
  if (printer->supportsMultipleCopies()) GTEST_SKIP() << "인쇄 장치가 매수를 처리한다";
  ASSERT_TRUE(window_.print_with(*printer));
  PrintJob* job = window_.print_job();
  ASSERT_NE(job, nullptr);
  EXPECT_EQ(job->total_sheets(), 6);
  bool done = false;
  QObject::connect(job, &PrintJob::finished, [&](PrintJob::Outcome) { done = true; });
  ASSERT_TRUE(spin_until([&] { return done; }));
  EXPECT_EQ(job->printed_sheets(), 6);
  EXPECT_EQ(job->max_sheets_per_turn(), 1) << "한 이벤트 안에서 두 장 이상 그렸다";
}

TEST_F(PrintTest, CancelLargeDocumentKeepsUiResponsive) {
  ASSERT_TRUE(open("large-1000.pdf"));
  auto printer = pdf_printer("large.pdf");
  // 이벤트 루프 간격 측정
  QElapsedTimer clock;
  clock.start();
  qint64 last = 0, worst_gap = 0,
         second_gap = 0;  // 가장 나쁜 간격 하나는 러너 이상치(백신·GC)일 수 있어 둘째를 본다
  QTimer tick;
  QObject::connect(&tick, &QTimer::timeout, [&] {
    const qint64 gap = clock.elapsed() - last;
    if (gap > worst_gap) {
      second_gap = worst_gap;
      worst_gap = gap;
    } else {
      second_gap = std::max(second_gap, gap);
    }
    last = clock.elapsed();
  });
  tick.start(10);
  ASSERT_TRUE(window_.print_with(*printer));
  EXPECT_FALSE(window_.print_action()->isEnabled());  // 인쇄 중에는 다시 인쇄할 수 없다
  PrintJob* job = window_.print_job();
  EXPECT_EQ(job->total_sheets(), 1000);
  ASSERT_TRUE(spin_until([&] { return job->printed_sheets() >= 6; }));
  bool cancelled = false;
  QObject::connect(job, &PrintJob::finished,
                   [&](PrintJob::Outcome o) { cancelled = o == PrintJob::Outcome::kCancelled; });
  job->cancel();
  tick.stop();
  EXPECT_FALSE(job->active());
  // 완료 신호는 cancel() 호출 스택 밖, 다음 이벤트 턴에 온다 (#12)
  EXPECT_FALSE(cancelled);
  ASSERT_TRUE(spin_until([&] { return cancelled; }, 3000));
  EXPECT_LT(job->printed_sheets(), 1000);
  EXPECT_LE(job->max_in_flight(), PrintJob::kMaxInFlight);
  // 한 턴에 한 장만 그린다 (#225): 구조 검사는 DrawsOneSheetPerEventTurn 과 같은
  // max_sheets_per_turn. 이벤트 루프 간격은 기록만 한다 — ctest 가 항목 4개를 병렬로 돌리면(#411)
  // corpus 와 CPU 를 나눠 간격이 "한 턴 + 여유 400ms" 를 넘긴다(Windows 디버그 실측: 한 턴 809ms,
  // 둘째 간격 1511ms). 예전 코드가 준비된 장을 한 턴에 모두 그려 생긴 간격(한 턴 627ms → 1180ms)과
  // 부하 아래 정상 간격은 시간으로 구별되지 않는다
  EXPECT_EQ(job->max_sheets_per_turn(), 1) << "한 이벤트 안에서 두 장 이상 그렸다";
  const qint64 turn = job->max_turn_ms();
  EXPECT_GT(turn, 0);
  RecordProperty("max_turn_ms", static_cast<int>(turn));
  RecordProperty("second_gap_ms", static_cast<int>(second_gap));
  RecordProperty("worst_gap_ms", static_cast<int>(worst_gap));
#ifdef NDEBUG
  // 최적화 빌드 실측: 장당 메인 스레드 ≤ 30ms (성능 회귀). 디버그(-O0)는 32MB 쪽 비트맵 처리가
  // 원소 단위 루프라 장당 수백 ms 가 들어 상한을 두지 않는다
  EXPECT_LT(turn, 250) << "drawing one sheet got slow";
#endif
  std::printf(
      "[print] sheets before cancel=%d worst event-loop gap=%lldms second=%lldms max turn=%lldms "
      "max draw=%lldms max handler=%lldms\n",
      job->printed_sheets(), static_cast<long long>(worst_gap), static_cast<long long>(second_gap),
      static_cast<long long>(turn), static_cast<long long>(job->max_draw_ms()),
      static_cast<long long>(job->max_handler_ms()));
  ASSERT_TRUE(spin_until([&] { return window_.print_action()->isEnabled(); }, 3000));
  // 워커가 계속 쓸 수 있다
  ASSERT_TRUE(open("simple.pdf"));
}

// 끌기 진입 이벤트. Qt 6.8(CI)에는 QPoint 생성자만 있고 6.12 는 그것을 구식으로 표시한다 → 공통
// 생성자 + 경고 억제
void send_drag_enter(QWidget& target, QPointF at, QMimeData& mime) {
  QT_WARNING_PUSH
  QT_WARNING_DISABLE_DEPRECATED
  QDragEnterEvent enter(at.toPoint(), Qt::CopyAction, &mime, Qt::LeftButton, Qt::NoModifier);
  QT_WARNING_POP
  QApplication::sendEvent(&target, &enter);
}

// 인쇄 중 확인 대화상자("print_busy_question")에 자동으로 답한다. cancel_and_open=false 면 "인쇄
// 계속하기"
void answer_print_question(bool cancel_and_open, bool* asked) {
  when_dialog("print_busy_question", [cancel_and_open, asked](QWidget* w) {
    auto* box = qobject_cast<QMessageBox*>(w);
    if (box == nullptr) return;
    *asked = true;
    for (QAbstractButton* button : box->buttons()) {
      const auto role = box->buttonRole(button);
      if ((cancel_and_open && role == QMessageBox::AcceptRole) ||
          (!cancel_and_open && role == QMessageBox::RejectRole)) {
        button->click();
        break;
      }
    }
  });
}

// 인쇄 중 다른 파일을 열면 새 탭에 열리고 인쇄는 그대로 간다 (#483). 인쇄 중인 탭을 닫을 때만
// 묻는다: "인쇄 계속하기" 면 닫지 않고, "인쇄 취소하고 닫기" 면 취소 후 닫는다 (#12)
TEST_F(PrintTest, OpeningWhilePrintingAsksFirst) {
  ASSERT_TRUE(open("large-1000.pdf"));
  auto printer = pdf_printer("busy.pdf");
  ASSERT_TRUE(window_.print_with(*printer));
  PrintJob* job = window_.print_job();
  ASSERT_TRUE(spin_until([&] { return job->printed_sheets() >= 2; }));
  auto* tabs = window_.findChild<DocumentTabBar*>(QStringLiteral("document_tabs"));
  ASSERT_NE(tabs, nullptr);

  // 1) 다른 파일 열기 → 묻지 않고 새 탭, 인쇄 계속 (묻는다면 모달이 열기를 막아 시간 초과)
  ASSERT_TRUE(open("bookmarks.pdf"));
  EXPECT_EQ(onpdf::test::find_dialog("print_busy_question"), nullptr);
  EXPECT_EQ(tabs->count(), 2);
  const int before = job->printed_sheets();
  ASSERT_TRUE(spin_until([&] { return job->printed_sheets() >= before + 3; }));
  EXPECT_TRUE(job->active());

  // 2) 인쇄 중인 탭 닫기 → 묻는다, "인쇄 계속하기" 면 그대로
  auto* prev = window_.findChild<QAction*>(QStringLiteral("prev_tab"));
  auto* close = window_.findChild<QAction*>(QStringLiteral("close_tab"));
  ASSERT_NE(prev, nullptr);
  ASSERT_NE(close, nullptr);
  prev->trigger();
  ASSERT_TRUE(window_.windowTitle().contains(QStringLiteral("large-1000.pdf")));
  bool asked = false;
  answer_print_question(false, &asked);
  close->trigger();
  EXPECT_TRUE(asked);
  EXPECT_EQ(tabs->count(), 2);
  EXPECT_EQ(window_.print_job(), job);
  EXPECT_TRUE(job->active());

  // 3) "인쇄 취소하고 닫기" → 탭이 닫히고 진행 창도 닫힌다
  asked = false;
  answer_print_question(true, &asked);
  close->trigger();
  EXPECT_TRUE(asked);
  ASSERT_TRUE(spin_until([&] { return tabs->count() == 1; }));
  EXPECT_TRUE(window_.windowTitle().contains(QStringLiteral("bookmarks.pdf")));
  EXPECT_EQ(window_.print_job(), nullptr);
  QApplication::processEvents();
  for (auto* dialog : window_.findChildren<QProgressDialog*>()) EXPECT_FALSE(dialog->isVisible());
  EXPECT_TRUE(window_.print_action()->isEnabled());
}

// 인쇄 중 파일을 끌어놓으면 drop 처리는 바로 끝나고 (끌기 원본(Finder)이 멈추지 않게, #27)
// 다음 이벤트 턴에 새 탭으로 열린다 — 인쇄는 원래 탭에서 계속된다 (#483)
TEST_F(PrintTest, DropWhilePrintingDoesNotBlockDropEvent) {
  ASSERT_TRUE(open("large-1000.pdf"));
  auto printer = pdf_printer("drop.pdf");
  ASSERT_TRUE(window_.print_with(*printer));
  PrintJob* job = window_.print_job();
  ASSERT_TRUE(spin_until([&] { return job->printed_sheets() >= 1; }));

  QMimeData mime;
  mime.setUrls({QUrl::fromLocalFile(
      QString::fromStdString(onpdf::path_to_utf8(testdata("bookmarks.pdf"))))});
  const QPointF at(window_.width() / 2.0, window_.height() / 2.0);
  send_drag_enter(window_, at, mime);
  QDropEvent drop(at, Qt::CopyAction, &mime, Qt::LeftButton, Qt::NoModifier);
  QApplication::sendEvent(&window_, &drop);
  EXPECT_TRUE(drop.isAccepted());
  EXPECT_TRUE(window_.windowTitle().contains(QStringLiteral("large-1000.pdf")));  // 아직 그대로
  ASSERT_TRUE(
      spin_until([&] { return window_.windowTitle().contains(QStringLiteral("bookmarks.pdf")); }));
  EXPECT_EQ(onpdf::test::find_dialog("print_busy_question"), nullptr);
  EXPECT_TRUE(job->active());  // 원래 탭의 인쇄 유지
  // 지역 프린터가 창보다 먼저 사라지므로 끝내기 전에 인쇄를 멈춘다 (앱에서는 창이 프린터를 소유)
  job->cancel();
  ASSERT_TRUE(spin_until([&] { return !job->active(); }));
}

// 인쇄 중이 아니면 끌어놓은 파일이 (다음 이벤트 턴에) 열린다
TEST_F(PrintTest, DropWhenIdleOpensFile) {
  ASSERT_TRUE(open("simple.pdf"));
  QMimeData mime;
  mime.setUrls({QUrl::fromLocalFile(
      QString::fromStdString(onpdf::path_to_utf8(testdata("bookmarks.pdf"))))});
  const QPointF at(window_.width() / 2.0, window_.height() / 2.0);
  send_drag_enter(window_, at, mime);
  QDropEvent drop(at, Qt::CopyAction, &mime, Qt::LeftButton, Qt::NoModifier);
  QApplication::sendEvent(&window_, &drop);
  EXPECT_TRUE(drop.isAccepted());
  ASSERT_TRUE(
      spin_until([&] { return window_.windowTitle().contains(QStringLiteral("bookmarks.pdf")); }));
}

// 인쇄 중이 아니면 묻지 않고 바로 연다
TEST_F(PrintTest, OpeningWhenIdleDoesNotAsk) {
  ASSERT_TRUE(open("simple.pdf"));
  bool asked = false;
  answer_print_question(true, &asked);
  ASSERT_TRUE(open("bookmarks.pdf"));
  EXPECT_FALSE(asked);
  QApplication::processEvents();
}

TEST(PrintRequest, MapsPrinterState) {
  engine::DocumentInfo info;
  info.page_count = 5;
  info.page_sizes.assign(5, engine::PageSize{612, 792});
  QPrinter printer(QPrinter::HighResolution);
  printer.setOutputFormat(QPrinter::PdfFormat);
  auto all = make_print_request(printer, info, 2);
  ASSERT_EQ(all.steps.size(), 5u);
  EXPECT_EQ(all.scaling, view::PrintScaling::kFit);
  EXPECT_TRUE(all.high_quality);

  printer.setPrintRange(QPrinter::CurrentPage);
  auto current = make_print_request(printer, info, 3);
  ASSERT_EQ(current.steps.size(), 1u);
  EXPECT_EQ(current.steps[0].page, 3);

  QPageRanges ranges;
  ranges.addRange(2, 3);
  ranges.addRange(5, 9);  // 쪽 수 밖은 잘린다
  printer.setPageRanges(ranges);
  printer.setPrintRange(QPrinter::PageRange);
  auto ranged = make_print_request(printer, info, 0);
  ASSERT_EQ(ranged.steps.size(), 3u);
  EXPECT_EQ(ranged.steps[0].page, 1);
  EXPECT_EQ(ranged.steps[2].page, 4);

  info.print.no_scaling = true;
  info.print.high_quality = false;
  auto prefs = make_print_request(printer, info, 0);
  EXPECT_EQ(prefs.scaling, view::PrintScaling::kActualSize);
  EXPECT_FALSE(prefs.high_quality);
}

TEST(PrintRequest, AppliesDocumentPreferences) {
  QPrinter printer(QPrinter::HighResolution);
  printer.setOutputFormat(QPrinter::PdfFormat);
  view::PrintPreferences prefs;
  prefs.copies = 3;
  prefs.page_ranges = {{1, 2}};
  prefs.duplex = view::Duplex::kFlipLongEdge;
  apply_print_preferences(printer, prefs, 5);
  EXPECT_EQ(printer.printRange(), QPrinter::PageRange);
  EXPECT_EQ(printer.pageRanges().toRangeList().size(), 1);
  EXPECT_EQ(printer.pageRanges().firstPage(), 2);
  EXPECT_EQ(printer.pageRanges().lastPage(), 3);
  // 다음 문서(기본값)에서는 범위가 지워진다
  apply_print_preferences(printer, view::PrintPreferences{}, 5);
  EXPECT_EQ(printer.printRange(), QPrinter::AllPages);
  EXPECT_TRUE(printer.pageRanges().isEmpty());
}

}  // namespace
}  // namespace onpdf::app
