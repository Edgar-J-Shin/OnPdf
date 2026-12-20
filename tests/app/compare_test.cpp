// 전후 비교 (#317, 다듬기 #344): 쪽 id 로 맞춘 쌍, 바뀐 곳 찾기·이동, 보기 세 가지, 편집 뒤
// 새로 고침 안내, 쪽 대응 불가 안내
#include "onpdf/core/engine/pdfium_worker.h"
#include "onpdf/core/platform/path.h"
#include "onpdf/edit/annotation_commands.h"

#include "../test_support.h"
#include "backup_store.h"
#include "compare_dialog.h"
#include "dialog_helpers.h"
#include "document_view.h"
#include "edit_controller.h"
#include "main_window.h"
#include "settings.h"
#include "ui_dispatcher.h"
#include <QAbstractButton>
#include <QAction>
#include <QFile>
#include <QLabel>
#include <QListWidget>
#include <QPointer>
#include <QScrollArea>
#include <QScrollBar>
#include <QSlider>
#include <filesystem>
#include <gtest/gtest.h>

namespace onpdf::app {
namespace {

using onpdf::test::ScopedTempDir;
using onpdf::test::spin_until;
using onpdf::test::testdata;

QString q(const std::filesystem::path& p) {
  return QString::fromStdString(onpdf::path_to_utf8(p));
}

class CompareTest : public ::testing::Test {
 protected:
  CompareTest() : worker_(options()), window_(worker_, dispatcher_) {
    window_.resize(900, 900);
    window_.show();
  }
  ~CompareTest() override {
    if (dialog_) dialog_->close();
    spin_until([&] { return dialog_.isNull(); });
  }
  static engine::PdfiumWorker::Options options() {
    engine::PdfiumWorker::Options o;
    o.use_system_fonts = false;
    return o;
  }
  bool open_path(const std::filesystem::path& path) {
    const QString file = q(path.filename());
    window_.open_file(q(path));
    return spin_until([&] {
      return window_.windowTitle().contains(file) && window_.document_view()->has_document();
    });
  }
  std::filesystem::path open_copy(const char* name) {
    const auto copy = dir_ / name;
    std::filesystem::copy_file(testdata(name), copy);
    EXPECT_TRUE(open_path(copy));
    return copy;
  }
  bool idle() { return !window_.edit_controller()->busy() && !window_.saving(); }
  bool add_square(int page, Rect rect) {
    engine::AnnotationSpec spec;
    spec.kind = engine::AnnotationKind::kSquare;
    spec.color = {220, 0, 0, 255};
    spec.rect = rect;
    spec.border_width = 3.0;
    std::vector<std::pair<int, engine::AnnotationSpec>> items{{page, spec}};
    if (!window_.edit_controller()->run(
            std::make_shared<edit::AddAnnotationsCommand>(std::move(items))))
      return false;
    return spin_until([&] { return idle(); });
  }
  CompareDialog* compare() {
    dialog_ = window_.compare_with_original();
    if (!dialog_) return nullptr;
    if (!spin_until([&] { return dialog_ && dialog_->ready() && dialog_->scan_finished(); }))
      return nullptr;
    return dialog_;
  }
  template <class T>
  T* child(const char* name) const {
    return dialog_ ? dialog_->findChild<T*>(QLatin1String(name)) : nullptr;
  }

  ScopedTempDir dir_;
  UiDispatcher dispatcher_;
  engine::PdfiumWorker worker_;
  MainWindow window_;
  QPointer<CompareDialog> dialog_;
};

// 첫 쪽을 지우면 원본 1쪽은 "지움" 쌍이 되고 나머지는 같은 쪽끼리 맞는다 — 바뀐 곳은 그 하나뿐
TEST_F(CompareTest, DeletedPageIsPairedByPageId) {
  open_copy("bookmarks.pdf");
  ASSERT_TRUE(spin_until([&] { return window_.compare_action()->isEnabled(); }));
  ASSERT_TRUE(window_.delete_pages({0}));
  ASSERT_TRUE(spin_until([&] { return window_.document_view()->page_count() == 9 && idle(); }));
  CompareDialog* dialog = compare();
  ASSERT_NE(dialog, nullptr);
  EXPECT_EQ(dialog->before_page_count(), 10);
  EXPECT_EQ(dialog->after_page_count(), 9);
  ASSERT_EQ(dialog->page_count(), 10);
  EXPECT_EQ(dialog->pairs()[0].change, view::PageChange::kRemoved);
  EXPECT_EQ(dialog->pairs()[0].after, -1);
  EXPECT_EQ(dialog->pairs()[1].before, 1);
  EXPECT_EQ(dialog->pairs()[1].after, 0);
  EXPECT_EQ(dialog->page(), 1) << "지금 쪽(현재 1쪽)의 쌍에서 시작한다";
  ASSERT_FALSE(dialog->before_image().isNull());
  ASSERT_FALSE(dialog->after_image().isNull());
  ASSERT_EQ(dialog->changes().size(), 1u) << "같은 쪽끼리는 바뀐 곳이 없다";
  EXPECT_EQ(dialog->changes()[0], (CompareDialog::ChangeRef{0, -1}));
  EXPECT_TRUE(child<QLabel>("compare_order_notice")->isHidden());
  EXPECT_TRUE(child<QLabel>("compare_revert_hint")->isHidden()) << "백업이 없다";

  dialog->go_to_change(0);
  ASSERT_TRUE(spin_until([&] { return dialog->ready(); }));
  EXPECT_EQ(dialog->page(), 0);
  EXPECT_FALSE(dialog->before_image().isNull());
  EXPECT_TRUE(dialog->after_image().isNull());
  EXPECT_FALSE(dialog->summary_text().isEmpty());
  EXPECT_TRUE(window_.isWindowModified()) << "비교는 문서를 저장하지 않는다";
}

// 주석 두 개 → 변경 두 곳, 이동이 쪽을 넘어가고 메인 창도 그 쪽으로 간다
TEST_F(CompareTest, FindsChangesAndNavigatesBetweenPages) {
  open_copy("bookmarks.pdf");
  ASSERT_TRUE(add_square(2, {100, 100, 200, 120}));
  ASSERT_TRUE(add_square(5, {80, 300, 150, 90}));
  CompareDialog* dialog = compare();
  ASSERT_NE(dialog, nullptr);
  ASSERT_EQ(dialog->changes().size(), 2u);
  EXPECT_EQ(dialog->changes()[0].pair, 2);
  EXPECT_EQ(dialog->changes()[1].pair, 5);
  const view::ChangeItem* first = dialog->change_item(dialog->changes()[0]);
  ASSERT_NE(first, nullptr);
  EXPECT_EQ(first->kind, view::ChangeKind::kAnnotationAdded);
  EXPECT_EQ(first->annotation, engine::AnnotationKind::kSquare);
  ASSERT_TRUE(first->after_rect.has_value());
  EXPECT_FALSE(first->before_rect.has_value());

  auto* next = child<QAbstractButton>("compare_next_change");
  ASSERT_NE(next, nullptr);
  next->click();
  ASSERT_TRUE(spin_until([&] { return dialog->ready(); }));
  EXPECT_EQ(dialog->current_change(), 0);
  EXPECT_EQ(dialog->page(), 2);
  EXPECT_EQ(window_.document_view()->current_page(), 2);
  ASSERT_EQ(dialog->pane_after()->boxes().size(), 1u);
  EXPECT_TRUE(dialog->pane_after()->boxes()[0].selected);
  EXPECT_EQ(dialog->pane_after()->boxes()[0].number, 1);
  EXPECT_TRUE(dialog->pane_before()->boxes().empty()) << "새 주석은 원본 쪽에 상자가 없다";
  next->click();
  ASSERT_TRUE(spin_until([&] { return dialog->ready(); }));
  EXPECT_EQ(dialog->current_change(), 1);
  EXPECT_EQ(dialog->page(), 5);
  EXPECT_FALSE(next->isEnabled());
  child<QAbstractButton>("compare_prev_change")->click();
  EXPECT_EQ(dialog->page(), 2);
}

// 보기 세 가지·설정 기억·겹쳐 보기·배율과 스크롤이 두 칸에 함께
TEST_F(CompareTest, ViewModesZoomAndScrollStayTogether) {
  open_copy("bookmarks.pdf");
  ASSERT_TRUE(add_square(0, {100, 600, 200, 120}));
  CompareDialog* dialog = compare();
  ASSERT_NE(dialog, nullptr);
  EXPECT_EQ(dialog->mode(), CompareView::kSide);

  const double zoom = dialog->zoom();
  dialog->zoom_by(2);
  ASSERT_TRUE(spin_until([&] { return dialog->ready() && dialog->pane_before()->zoom() != zoom; }));
  EXPECT_DOUBLE_EQ(dialog->pane_before()->zoom(), dialog->pane_after()->zoom());
  auto* before_area = qobject_cast<QScrollArea*>(
      dialog->pane_before()->parentWidget()->parentWidget());
  auto* after_area = qobject_cast<QScrollArea*>(
      dialog->pane_after()->parentWidget()->parentWidget());
  ASSERT_NE(before_area, nullptr);
  ASSERT_NE(after_area, nullptr);
  ASSERT_TRUE(spin_until([&] { return before_area->verticalScrollBar()->maximum() > 50; }));
  before_area->verticalScrollBar()->setValue(50);
  EXPECT_EQ(after_area->verticalScrollBar()->value(), 50);

  dialog->set_mode(CompareView::kOverlay);
  EXPECT_EQ(Settings().compare_view(), CompareView::kOverlay);
  EXPECT_FALSE(dialog->pane_overlay()->image().isNull());
  EXPECT_EQ(dialog->pane_overlay()->boxes().size(), 1u);
  dialog->set_overlay_opacity(80);
  EXPECT_EQ(child<QSlider>("compare_overlay_slider")->value(), 80);

  dialog->set_mode(CompareView::kChanges);
  auto* list = child<QListWidget>("compare_change_list");
  ASSERT_NE(list, nullptr);
  EXPECT_EQ(list->count(), 1);
  EXPECT_FALSE(list->item(0)->icon().isNull()) << "원본·현재 잘라낸 그림";
}

// 비교 뒤 문서를 고치면 새로 고침 안내, 새로 고침은 새 비교 창
TEST_F(CompareTest, EditingMarksStaleAndRefreshReopens) {
  open_copy("bookmarks.pdf");
  CompareDialog* dialog = compare();
  ASSERT_NE(dialog, nullptr);
  EXPECT_TRUE(dialog->changes().empty());
  EXPECT_TRUE(child<QWidget>("compare_stale")->isHidden());
  ASSERT_TRUE(add_square(1, {100, 100, 100, 100}));
  ASSERT_TRUE(dialog->stale());
  EXPECT_FALSE(child<QWidget>("compare_stale")->isHidden());
  QPointer<CompareDialog> old = dialog;
  child<QAbstractButton>("compare_refresh")->click();
  ASSERT_TRUE(spin_until([&] { return old.isNull(); }));
  ASSERT_TRUE(spin_until([&] {
    return window_.findChild<CompareDialog*>() != nullptr &&
           window_.findChild<CompareDialog*>()->scan_finished();
  }));
  dialog_ = window_.findChild<CompareDialog*>();
  EXPECT_FALSE(dialog_->stale());
  EXPECT_EQ(dialog_->changes().size(), 1u);
}

// 다른 세션의 백업이 원본이면 쪽 순서를 알 수 없다 — 같은 번호끼리 + 안내, 되돌리기 안내
TEST_F(CompareTest, OtherSessionBackupFallsBackToPageNumbers) {
  const auto copy = dir_ / "bookmarks.pdf";
  std::filesystem::copy_file(testdata("bookmarks.pdf"), copy);
  const QString backup_path = backup::path_for(q(copy));
  ASSERT_TRUE(backup::make(q(copy)));  // 앞 세션이 만든 백업
  ASSERT_TRUE(open_path(copy));
  ASSERT_TRUE(window_.delete_pages({0}));
  ASSERT_TRUE(spin_until([&] { return window_.document_view()->page_count() == 9 && idle(); }));
  CompareDialog* dialog = compare();
  ASSERT_NE(dialog, nullptr);
  EXPECT_FALSE(child<QLabel>("compare_order_notice")->isHidden());
  EXPECT_FALSE(child<QLabel>("compare_revert_hint")->isHidden());
  ASSERT_EQ(dialog->page_count(), 10);
  EXPECT_EQ(dialog->pairs()[0].before, 0);
  EXPECT_EQ(dialog->pairs()[0].after, 0);
  EXPECT_EQ(dialog->pairs()[9].change, view::PageChange::kRemoved);
  QFile::remove(backup_path);
}

// 이번 세션에 다른 이름으로 저장했으면 그 순간의 쪽 id 가 기준이다
TEST_F(CompareTest, SavedDiskFileUsesIdsFromTheSave) {
  open_copy("bookmarks.pdf");
  ASSERT_TRUE(window_.delete_pages({0}));
  ASSERT_TRUE(spin_until([&] { return window_.document_view()->page_count() == 9 && idle(); }));
  const auto saved = dir_ / "saved.pdf";
  ASSERT_TRUE(window_.save_to(q(saved)));
  ASSERT_TRUE(spin_until([&] { return !window_.isWindowModified() && idle(); }));
  ASSERT_TRUE(window_.delete_pages({3}));
  ASSERT_TRUE(spin_until([&] { return window_.document_view()->page_count() == 8 && idle(); }));
  CompareDialog* dialog = compare();
  ASSERT_NE(dialog, nullptr);
  EXPECT_EQ(dialog->before_page_count(), 9);
  EXPECT_TRUE(child<QLabel>("compare_order_notice")->isHidden());
  ASSERT_EQ(dialog->page_count(), 9);
  int removed = 0;
  for (const view::PagePair& pair : dialog->pairs()) {
    if (pair.change == view::PageChange::kRemoved) {
      ++removed;
      EXPECT_EQ(pair.before, 3);
    } else {
      EXPECT_EQ(pair.change, view::PageChange::kSame);
    }
  }
  EXPECT_EQ(removed, 1);
}

// 다른 이름으로 저장한 파일에 다시 저장하면 백업은 그 파일이다 — 쪽 순서도 그 파일 기준 (리뷰 W1)
TEST_F(CompareTest, BackupOfSavedAsFileUsesItsPageOrder) {
  open_copy("bookmarks.pdf");
  ASSERT_TRUE(window_.delete_pages({0}));
  ASSERT_TRUE(spin_until([&] { return window_.document_view()->page_count() == 9 && idle(); }));
  const auto saved = dir_ / "saved.pdf";
  ASSERT_TRUE(window_.save_to(q(saved)));  // 다른 이름 — 백업 없음
  ASSERT_TRUE(spin_until([&] { return !window_.isWindowModified() && idle(); }));
  ASSERT_TRUE(window_.delete_pages({3}));
  ASSERT_TRUE(spin_until([&] { return window_.document_view()->page_count() == 8 && idle(); }));
  ASSERT_TRUE(window_.save_to(q(saved)));  // 같은 파일에 처음 덮어쓰기 → 9쪽 판을 백업
  ASSERT_TRUE(spin_until([&] { return !window_.isWindowModified() && idle(); }));
  ASSERT_TRUE(backup::exists_for(q(saved)));
  ASSERT_TRUE(window_.delete_pages({0}));
  ASSERT_TRUE(spin_until([&] { return window_.document_view()->page_count() == 7 && idle(); }));
  CompareDialog* dialog = compare();
  ASSERT_NE(dialog, nullptr);
  EXPECT_EQ(dialog->before_page_count(), 9) << "원본 = 백업(다른 이름으로 저장한 9쪽 판)";
  EXPECT_TRUE(child<QLabel>("compare_order_notice")->isHidden());
  std::vector<int> removed;
  for (const view::PagePair& pair : dialog->pairs()) {
    if (pair.change == view::PageChange::kRemoved)
      removed.push_back(pair.before);
    else
      EXPECT_EQ(pair.change, view::PageChange::kSame) << pair.before << " → " << pair.after;
  }
  EXPECT_EQ(removed, (std::vector<int>{0, 3}));
  EXPECT_EQ(dialog->changes().size(), 2u) << "지운 두 쪽 말고는 같은 쪽끼리라 바뀐 곳이 없다";
  QFile::remove(backup::path_for(q(saved)));
}

// 찾는 중에 닫아도 늦은 결과가 닫힌 창에 닿지 않는다
TEST_F(CompareTest, ClosingWhileScanningIsSafe) {
  open_copy("bookmarks.pdf");
  ASSERT_TRUE(add_square(0, {100, 100, 100, 100}));
  dialog_ = window_.compare_with_original();
  ASSERT_NE(dialog_, nullptr);
  ASSERT_TRUE(spin_until([&] { return dialog_ && dialog_->page_count() > 0; }));
  dialog_->close();
  ASSERT_TRUE(spin_until([&] { return dialog_.isNull(); }));
  onpdf::test::pump_events(200);
  EXPECT_TRUE(window_.document_view()->has_document());
}

}  // namespace
}  // namespace onpdf::app
