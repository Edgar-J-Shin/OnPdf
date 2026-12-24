// 실행 취소 이력에서 한 시점으로 돌아가기 (#347): 이력 줄(최신 위·지금·다시 실행·저장됨·시작 줄),
// 여러 단계 점프(실행 취소·다시 실행), 진행·결과 안내, 바쁠 때 단추 꺼짐, 메뉴 진입, 중간 실패

#include "onpdf/core/engine/pdfium_worker.h"
#include "onpdf/core/platform/path.h"
#include "onpdf/edit/command.h"

#include "../test_support.h"
#include "dialog_helpers.h"
#include "document_view.h"
#include "edit_controller.h"
#include "input_helpers.h"
#include "main_window.h"
#include "properties_panel.h"
#include "ui_dispatcher.h"
#include <QAction>
#include <QApplication>
#include <QListWidget>
#include <QPushButton>
#include <QScrollBar>
#include <QStatusBar>
#include <filesystem>
#include <gtest/gtest.h>
#include <memory>

namespace onpdf::app {
namespace {

using onpdf::test::ScopedTempDir;
using onpdf::test::spin_until;
using onpdf::test::testdata;

// 실행은 되지만 취소는 실패하는 명령 (문서를 바꾸지 않는다) — 점프 중간 실패용
class UndoFailsCommand final : public edit::Command {
 public:
  [[nodiscard]] std::string_view id() const noexcept override { return "rotate"; }
  Result<engine::ChangeSet> execute(engine::EditableDocument&) override {
    return engine::ChangeSet{};
  }
  Result<engine::ChangeSet> undo(engine::EditableDocument&) override {
    return std::unexpected(Error{ErrorCode::kInvalidState, "test undo failure"});
  }
};

class UndoHistoryTest : public ::testing::Test {
 protected:
  UndoHistoryTest() : worker_(options()), window_(worker_, dispatcher_) {
    window_.resize(1200, 900);
    window_.show();
  }
  static engine::PdfiumWorker::Options options() {
    engine::PdfiumWorker::Options o;
    o.use_system_fonts = false;
    return o;
  }
  DocumentView* view() { return window_.document_view(); }
  EditController* edit() { return window_.edit_controller(); }
  bool idle() { return !edit()->busy() && !window_.saving(); }
  void open_copy(const char* name) {
    const auto copy = dir_ / name;
    std::filesystem::copy_file(testdata(name), copy);
    window_.open_file(QString::fromStdString(onpdf::path_to_utf8(copy)));
    ASSERT_TRUE(spin_until([&] {
      return window_.windowTitle().contains(QLatin1String(name)) && view()->has_document() &&
             idle();
    }));
  }
  template <typename T>
  T* find(const char* name) {
    auto* found = window_.findChild<T*>(QLatin1String(name));
    EXPECT_NE(found, nullptr) << name;
    return found;
  }
  bool wait_annotations(int page, std::size_t n) {
    return spin_until([&] {
      view()->go_to_page(page);
      return idle() && view()->annotations(page) != nullptr &&
             view()->annotations(page)->size() == n;
    });
  }
  // 편집 세 개: 메모 0쪽 → 메모 1쪽 → 메모 0쪽
  void three_notes() {
    ASSERT_TRUE(window_.add_note(0, {100, 100}, QStringLiteral("하나")));
    ASSERT_TRUE(spin_until([&] { return idle(); }));
    ASSERT_TRUE(window_.add_note(1, {100, 100}, QStringLiteral("둘")));
    ASSERT_TRUE(spin_until([&] { return idle(); }));
    ASSERT_TRUE(window_.add_note(0, {200, 200}, QStringLiteral("셋")));
    ASSERT_TRUE(spin_until([&] { return idle() && edit()->history().position == 3; }));
  }
  // 위치 p 의 줄
  QListWidgetItem* row_at(QListWidget* list, int position) {
    for (int i = 0; i < list->count(); ++i)
      if (list->item(i)->data(Qt::UserRole + 1).toInt() == position) return list->item(i);
    return nullptr;
  }
  void jump_by_button(QListWidget* list, int position) {
    QListWidgetItem* item = row_at(list, position);
    ASSERT_NE(item, nullptr);
    list->clearSelection();
    item->setSelected(true);
    auto* button = find<QPushButton>("recent_jump");
    ASSERT_TRUE(button->isEnabled()) << button->toolTip().toStdString();
    button->click();
  }

  ScopedTempDir dir_;
  UiDispatcher dispatcher_;  // 워커보다 오래 산다 (ui_dispatcher.h)
  engine::PdfiumWorker worker_;
  MainWindow window_;
};

TEST_F(UndoHistoryTest, JumpBackAndForwardThroughHistory) {
  open_copy("simple.pdf");
  window_.set_work_tab(WorkTab::kEdit);
  three_notes();
  auto* list = find<QListWidget>("recent_edits");
  ASSERT_EQ(list->count(), 4) << "편집 3 + 시작 줄";
  EXPECT_TRUE(list->item(0)->font().bold()) << "맨 위가 지금";
  EXPECT_EQ(list->item(3)->data(Qt::UserRole + 1).toInt(), 0);
  EXPECT_TRUE(list->item(3)->text().contains(QStringLiteral("연 상태")))
      << list->item(3)->text().toStdString();

  // 첫 편집 뒤로: 두 단계 실행 취소, 진행 문구가 보이고 끝나면 결과 안내
  QStringList messages;
  QObject::connect(window_.statusBar(), &QStatusBar::messageChanged,
                   [&](const QString& m) { messages << m; });
  jump_by_button(list, 1);
  ASSERT_TRUE(spin_until([&] { return idle() && edit()->history().position == 1; }));
  ASSERT_TRUE(wait_annotations(0, 1));
  ASSERT_TRUE(wait_annotations(1, 0));
  EXPECT_TRUE(messages.filter(QStringLiteral("실행 취소 중")).size() >= 1)
      << messages.join(QLatin1Char('|')).toStdString();
  EXPECT_TRUE(window_.statusBar()->currentMessage().contains(QStringLiteral("2")))
      << window_.statusBar()->currentMessage().toStdString();
  EXPECT_EQ(edit()->unsaved_steps(), std::optional<std::size_t>(1));
  int redo_rows = 0;
  for (int i = 0; i < list->count(); ++i)
    if (list->item(i)->text().contains(QStringLiteral("다시 실행 가능"))) ++redo_rows;
  EXPECT_EQ(redo_rows, 2);
  EXPECT_TRUE(row_at(list, 1)->font().bold());

  // 맨 위(다시 실행 줄)로: 두 단계 다시 실행
  ASSERT_NO_FATAL_FAILURE(jump_by_button(list, 3));
  EXPECT_EQ(find<QPushButton>("recent_jump")->isEnabled(), false) << "점프 중에는 꺼진다";
  ASSERT_TRUE(spin_until([&] { return idle() && edit()->history().position == 3; }));
  ASSERT_TRUE(wait_annotations(0, 2));
  ASSERT_TRUE(wait_annotations(1, 1));

  // 시작 줄로 (두 번 클릭): 연 상태 = 수정 없음
  emit list->itemDoubleClicked(row_at(list, 0));
  ASSERT_TRUE(spin_until([&] { return idle() && edit()->history().position == 0; }));
  ASSERT_TRUE(wait_annotations(0, 0));
  ASSERT_TRUE(wait_annotations(1, 0));
  EXPECT_FALSE(edit()->is_modified());
  EXPECT_FALSE(window_.isWindowModified());
}

TEST_F(UndoHistoryTest, SavedRowAndEnterKey) {
  open_copy("simple.pdf");
  window_.set_work_tab(WorkTab::kEdit);
  three_notes();
  window_.save_action()->trigger();
  ASSERT_TRUE(spin_until([&] { return idle() && !edit()->is_modified(); }));
  auto* list = find<QListWidget>("recent_edits");
  ASSERT_TRUE(spin_until([&] { return row_at(list, 3) != nullptr; }));
  EXPECT_TRUE(row_at(list, 3)->text().contains(QStringLiteral("저장됨")));
  // Enter: 고른 줄로
  list->clearSelection();
  row_at(list, 2)->setSelected(true);
  onpdf::test::key_click(list, Qt::Key_Return);
  ASSERT_TRUE(spin_until([&] { return idle() && edit()->history().position == 2; }));
  EXPECT_TRUE(edit()->is_modified());
  EXPECT_TRUE(row_at(list, 3)->text().contains(QStringLiteral("저장됨")));
  // 지금 줄을 고르면 단추가 꺼진다
  list->clearSelection();
  row_at(list, 2)->setSelected(true);
  EXPECT_FALSE(find<QPushButton>("recent_jump")->isEnabled());
}

TEST_F(UndoHistoryTest, MenuOpensEditTabAndFocusesList) {
  open_copy("simple.pdf");
  three_notes();
  ASSERT_EQ(window_.work_tab(), WorkTab::kView);
  QAction* action = find<QAction>("undo_history");
  ASSERT_TRUE(action->isEnabled());
  action->trigger();
  EXPECT_EQ(window_.work_tab(), WorkTab::kEdit);
  auto* list = find<QListWidget>("recent_edits");
  ASSERT_TRUE(spin_until([&] { return list->isVisible(); }));
  ASSERT_EQ(list->selectedItems().size(), 1);
  EXPECT_EQ(list->selectedItems().front()->data(Qt::UserRole + 1).toInt(), 3);
}

// 중간 실패: 성공한 단계까지 반영하고, 실행 취소 실패라 기록을 비운다
TEST_F(UndoHistoryTest, FailureMidJumpKeepsCompletedSteps) {
  open_copy("simple.pdf");
  window_.set_work_tab(WorkTab::kEdit);
  ASSERT_TRUE(window_.add_note(0, {100, 100}, QStringLiteral("하나")));
  ASSERT_TRUE(spin_until([&] { return idle(); }));
  ASSERT_TRUE(edit()->run(std::make_shared<UndoFailsCommand>()));
  ASSERT_TRUE(spin_until([&] { return idle(); }));
  ASSERT_TRUE(window_.add_note(1, {100, 100}, QStringLiteral("둘")));
  ASSERT_TRUE(spin_until([&] { return idle() && edit()->history().position == 3; }));
  int finished_done = -1;
  int failures = 0;
  QObject::connect(edit(), &EditController::failed, [&] { ++failures; });
  QObject::connect(edit(), &EditController::jump_finished,
                   [&](int done, int, bool) { finished_done = done; });
  ASSERT_TRUE(edit()->jump_to(0));
  ASSERT_TRUE(spin_until([&] { return idle() && finished_done >= 0; }));
  EXPECT_EQ(finished_done, 1);
  EXPECT_EQ(failures, 1);
  ASSERT_TRUE(wait_annotations(1, 0)) << "성공한 단계는 반영";
  ASSERT_TRUE(wait_annotations(0, 1)) << "실패 아래는 그대로";
  EXPECT_TRUE(edit()->history().entries.empty());
  EXPECT_TRUE(edit()->is_modified());
}

// 줄이 많아 스크롤되는 목록: 아래쪽 줄로 점프해도 그 줄이 보이는 채로 남는다 (리뷰 W1)
TEST_F(UndoHistoryTest, LongListKeepsChosenRowVisible) {
  open_copy("simple.pdf");
  window_.set_work_tab(WorkTab::kEdit);
  for (int i = 0; i < 12; ++i) {
    ASSERT_TRUE(window_.add_note(i % 2, {50.0 + 10 * i, 100}, QStringLiteral("메모")));
    ASSERT_TRUE(spin_until([&] { return idle(); }));
  }
  auto* list = find<QListWidget>("recent_edits");
  ASSERT_TRUE(spin_until([&] { return list->count() == 13; }));
  auto* bar = list->verticalScrollBar();
  ASSERT_GT(bar->maximum(), 0) << "8줄 넘으면 스크롤";
  bar->setValue(bar->maximum());
  const int bottom = bar->value();
  ASSERT_NO_FATAL_FAILURE(jump_by_button(list, 2));
  // 점프 시작(바쁨)·끝 모두 목록을 다시 만든다
  ASSERT_TRUE(spin_until([&] { return idle() && edit()->history().position == 2; }));
  EXPECT_GT(bar->value(), 0) << "맨 위로 튀지 않는다";
  EXPECT_EQ(bar->value(), bottom);
  QListWidgetItem* chosen = row_at(list, 2);
  ASSERT_NE(chosen, nullptr);
  EXPECT_TRUE(chosen->isSelected());
  EXPECT_TRUE(list->viewport()->rect().intersects(list->visualItemRect(chosen)));
}

// 점프 진행 문구는 편집이 끝나면 남지 않는다 — 문서가 바뀌어 결과가 버려져도 (리뷰 I2)
TEST_F(UndoHistoryTest, ProgressMessageClearedWhenJumpIsAbandoned) {
  open_copy("simple.pdf");
  three_notes();
  emit edit() -> jump_progress(1, 3, true);  // 진행 중인 점프의 문구
  ASSERT_TRUE(window_.statusBar()->currentMessage().contains(QStringLiteral("실행 취소 중")));
  edit()->clear();  // 세대가 바뀌어 finish_jump·jump_finished 가 오지 않는 경우
  EXPECT_FALSE(window_.statusBar()->currentMessage().contains(QStringLiteral("실행 취소 중")))
      << window_.statusBar()->currentMessage().toStdString();
}

}  // namespace
}  // namespace onpdf::app
