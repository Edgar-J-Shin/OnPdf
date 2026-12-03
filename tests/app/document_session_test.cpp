#include "document_session.h"

#include "onpdf/core/engine/pdfium_worker.h"
#include "onpdf/core/engine/render_types.h"
#include "onpdf/core/engine/structure.h"
#include "onpdf/core/platform/path.h"

#include "../test_support.h"
#include "dialog_helpers.h"
#include "qt_image.h"
#include "ui_dispatcher.h"
#include <QEventLoop>
#include <QImage>
#include <QObject>
#include <QString>
#include <QTimer>
#include <gtest/gtest.h>
#include <vector>

namespace onpdf::app {
namespace {

using onpdf::test::expect_bitmap_matches_png;
using onpdf::test::pump_events;
using onpdf::test::ScopedTempDir;
using onpdf::test::spin_until;
using onpdf::test::testdata;

QString testdata_q(const char* name) {
  return QString::fromStdString(onpdf::path_to_utf8(testdata(name)));
}

class DocumentSessionTest : public ::testing::Test {
 protected:
  DocumentSessionTest() : worker_(make_options()), session_(worker_, dispatcher_) {
    QObject::connect(&session_, &DocumentSession::opened,
                     [&](const QString& p, int n) { opened_.push_back({p, n}); });
    QObject::connect(&session_, &DocumentSession::open_failed,
                     [&](const QString& p, const QString& m) { failed_.push_back({p, m}); });
    QObject::connect(&session_, &DocumentSession::password_required,
                     [&](const QString& p) { password_.push_back(p); });
    QObject::connect(
        &session_, &DocumentSession::page_rendered,
        [&](int page, const QImage& img, int ms) { rendered_.push_back({page, img, ms}); });
    QObject::connect(&session_, &DocumentSession::render_failed,
                     [&](int page, const QString& m) { render_failed_.push_back({page, m}); });
  }

  static engine::PdfiumWorker::Options make_options() {
    engine::PdfiumWorker::Options o;
    o.use_system_fonts = false;  // 기준 PNG 와 같은 폰트
    return o;
  }

  bool open_simple() {
    session_.open(testdata_q("simple.pdf"));
    return spin_until([&] { return !opened_.empty() || !failed_.empty(); });
  }

  struct Opened {
    QString path;
    int pages;
  };
  struct Failed {
    QString path;
    QString message;
  };
  struct Rendered {
    int page;
    QImage image;
    int ms;
  };
  struct RenderFailed {
    int page;
    QString message;
  };

  UiDispatcher dispatcher_;
  engine::PdfiumWorker worker_;
  DocumentSession session_;
  std::vector<Opened> opened_;
  std::vector<Failed> failed_;
  std::vector<QString> password_;
  std::vector<Rendered> rendered_;
  std::vector<RenderFailed> render_failed_;
};

TEST_F(DocumentSessionTest, OpenEmitsOpened) {
  ASSERT_TRUE(open_simple());
  ASSERT_EQ(opened_.size(), 1u);
  EXPECT_EQ(opened_[0].pages, 2);
  EXPECT_TRUE(failed_.empty());
  EXPECT_TRUE(session_.has_document());
  EXPECT_EQ(session_.info().page_sizes.size(), 2u);
  EXPECT_EQ(session_.path(), testdata_q("simple.pdf"));
}

TEST_F(DocumentSessionTest, OpenMissingEmitsFailed) {
  session_.open(testdata_q("does-not-exist.pdf"));
  ASSERT_TRUE(spin_until([&] { return !failed_.empty(); }));
  EXPECT_TRUE(opened_.empty());
  EXPECT_TRUE(failed_[0].message.contains("file not found"));
  EXPECT_FALSE(session_.has_document());
}

TEST_F(DocumentSessionTest, OpenGarbageEmitsFailed) {
  session_.open(testdata_q("not_a_pdf.txt"));
  ASSERT_TRUE(spin_until([&] { return !failed_.empty(); }));
  EXPECT_TRUE(failed_[0].message.contains("invalid PDF format"));
}

TEST_F(DocumentSessionTest, RenderEmitsImageMatchingReference) {
  ASSERT_TRUE(open_simple());
  session_.render_page(0, 1.0f, 1.0);
  ASSERT_TRUE(spin_until([&] { return !rendered_.empty() || !render_failed_.empty(); }));
  ASSERT_EQ(rendered_.size(), 1u);
  EXPECT_EQ(rendered_[0].page, 0);
  EXPECT_GE(rendered_[0].ms, 0);
  Bitmap actual = to_bitmap(rendered_[0].image);
  expect_bitmap_matches_png(actual, testdata("expected/simple-p0.png"), "session-simple-p0");
}

TEST_F(DocumentSessionTest, RenderAppliesDevicePixelRatio) {
  ASSERT_TRUE(open_simple());
  session_.render_page(1, 0.5f, 2.0);
  ASSERT_TRUE(spin_until([&] { return !rendered_.empty(); }));
  EXPECT_EQ(rendered_[0].image.width(), 396);  // 792 * 0.5
  EXPECT_DOUBLE_EQ(rendered_[0].image.devicePixelRatio(), 2.0);
}

TEST_F(DocumentSessionTest, NewRenderCancelsPrevious) {
  ASSERT_TRUE(open_simple());
  session_.render_page(0, 1.0f, 1.0);
  session_.render_page(1, 0.5f, 1.0);  // 첫 요청은 취소되거나, 완료돼도 세대 불일치로 무시
  ASSERT_TRUE(spin_until([&] { return !rendered_.empty(); }));
  // 잠깐 더 돌려 늦은 결과가 없는지 확인
  pump_events(200);
  ASSERT_EQ(rendered_.size(), 1u);
  EXPECT_EQ(rendered_[0].page, 1);
  EXPECT_TRUE(render_failed_.empty());
}

// #204: 입력한 암호는 SASLprep 결과(전각 → ASCII)로 먼저 열고, 틀리면 원문으로 한 번 더. 둘 다
// 틀려야 password_required
TEST_F(DocumentSessionTest, OpenTriesSaslprepThenRawPassword) {
  const auto wait = [&] {
    return spin_until(
        [&] { return !opened_.empty() || !password_.empty() || !failed_.empty(); });
  };
  session_.open(testdata_q("encrypted-aes256.pdf"), QStringLiteral("ｕｓｅｒ"));
  ASSERT_TRUE(wait());
  ASSERT_EQ(opened_.size(), 1u) << "전각으로 입력해도 ASCII 암호(user) 문서가 열린다";
  EXPECT_EQ(session_.password(), QStringLiteral("user")) << "세션 암호는 맞은 후보";
  EXPECT_TRUE(password_.empty());

  // 전각 그대로(SASLprep 없이) 잠근 문서 — qpdf·PDFium 계열 도구나 CLI 가 만든 파일
  ScopedTempDir dir;
  const auto raw = dir / "raw.pdf";
  engine::DocumentSecurity security;
  security.user_password = "ｕｓｅｒ";
  security.owner_password = "owner";
  ASSERT_TRUE(engine::merge_files_safely({{testdata("simple.pdf"), ""}}, raw,
                                         engine::OutputSecurity::set(security)));
  opened_.clear();
  session_.open(QString::fromStdString(onpdf::path_to_utf8(raw)), QStringLiteral("ｕｓｅｒ"));
  ASSERT_TRUE(wait());
  ASSERT_EQ(opened_.size(), 1u) << "SASLprep 결과가 틀리면 원문으로";
  EXPECT_EQ(session_.password(), QStringLiteral("ｕｓｅｒ"));
  EXPECT_TRUE(password_.empty()) << "중간 실패는 묻지 않는다";

  opened_.clear();
  session_.open(testdata_q("encrypted-aes256.pdf"), QStringLiteral("ｘｙｚ"));
  ASSERT_TRUE(wait());
  pump_events(200);
  EXPECT_TRUE(opened_.empty());
  EXPECT_EQ(password_.size(), 1u) << "둘 다 틀리면 한 번만 묻는다";
}

TEST_F(DocumentSessionTest, StaleOpenIgnored) {
  session_.open(testdata_q("simple.pdf"));
  session_.open(testdata_q("does-not-exist.pdf"));
  ASSERT_TRUE(spin_until([&] { return !failed_.empty(); }));
  pump_events(200);
  EXPECT_TRUE(opened_.empty());  // 첫 요청 결과는 무시
  EXPECT_FALSE(session_.has_document());
}

TEST_F(DocumentSessionTest, CloseThenRenderEmitsNothing) {
  ASSERT_TRUE(open_simple());
  session_.close();
  EXPECT_FALSE(session_.has_document());
  session_.render_page(0, 1.0f, 1.0);
  pump_events(200);
  EXPECT_TRUE(rendered_.empty());
  EXPECT_TRUE(render_failed_.empty());
}

TEST_F(DocumentSessionTest, RenderInvalidPageEmitsRenderFailed) {
  ASSERT_TRUE(open_simple());
  session_.render_page(9, 1.0f, 1.0);
  ASSERT_TRUE(spin_until([&] { return !render_failed_.empty(); }));
  EXPECT_EQ(render_failed_[0].page, 9);
  EXPECT_TRUE(render_failed_[0].message.contains("page not found"));
}

TEST(UiDispatcher, DropsCallbackAfterReceiverDeleted) {
  UiDispatcher dispatcher;
  auto* receiver = new QObject();
  bool called = false;
  dispatcher.post_to(receiver, [&](QObject*) { called = true; });
  delete receiver;
  pump_events(100);
  EXPECT_FALSE(called);

  QObject alive;
  dispatcher.post_to(&alive, [&](QObject*) { called = true; });
  ASSERT_TRUE(spin_until([&] { return called; }));
}

}  // namespace
}  // namespace onpdf::app
