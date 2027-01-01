// 주석 답글·검토 상태 (#389): 카드(스레드·답글 행·상태 배지·작성칸), 왼쪽 트리 3단계, 속성 패널
// 콤보, 오른쪽 클릭 메뉴·선택 막대의 "답글…"·"검토 상태 ▸", 서명 문서 게이트

#include "onpdf/core/engine/pdfium_worker.h"
#include "onpdf/core/platform/path.h"
#include "onpdf/edit/font_catalog.h"

#include "../test_support.h"
#include "annotation_cards.h"
#include "annotation_index.h"
#include "annotation_panel.h"
#include "annotation_threads.h"
#include "dialog_helpers.h"
#include "document_view.h"
#include "main_window.h"
#include "properties_panel.h"
#include "selection_toolbar.h"
#include "ui_dispatcher.h"
#include <QAction>
#include <QApplication>
#include <QComboBox>
#include <QListView>
#include <QMenu>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QTreeWidget>
#include <filesystem>
#include <gtest/gtest.h>

namespace onpdf::app {
namespace {

using onpdf::test::ScopedTempDir;
using onpdf::test::spin_until;
using onpdf::test::testdata;

// 순수 함수: 스레드 묶기
TEST(AnnotationThreads, GroupsRepliesAndPicksLatestReviewState) {
  std::vector<engine::AnnotationInfo> list(6);
  list[0].id = "hl";
  list[0].kind = engine::AnnotationKind::kHighlight;
  list[1].id = "r1";
  list[1].kind = engine::AnnotationKind::kText;
  list[1].in_reply_to = "hl";
  list[2].id = "r2";
  list[2].kind = engine::AnnotationKind::kText;
  list[2].in_reply_to = "r1";
  list[3].id = "old";  // 옛 상태 (Rejected) — 더 최근 Accepted 가 이긴다
  list[3].kind = engine::AnnotationKind::kText;
  list[3].in_reply_to = "hl";
  list[3].state = "Rejected";
  list[3].state_model = "Review";
  list[3].modified = "D:20260101090000Z";
  list[4].id = "new";
  list[4].kind = engine::AnnotationKind::kText;
  list[4].in_reply_to = "hl";
  list[4].state = "Accepted";
  list[4].state_model = "Review";
  list[4].author = "검토자";
  list[4].modified = "D:20260102090000Z";
  list[5].id = "orphan";  // 부모가 이 쪽에 없다 → 최상위
  list[5].kind = engine::AnnotationKind::kText;
  list[5].in_reply_to = "missing";
  const auto threads = build_threads(list);
  ASSERT_EQ(threads.size(), 2u);
  EXPECT_EQ(threads[0].root->id, "hl");
  ASSERT_EQ(threads[0].replies.size(), 2u) << "상태 주석은 답글이 아니다";
  EXPECT_EQ(threads[0].replies[0].info->id, "r1");
  EXPECT_EQ(threads[0].replies[0].depth, 1);
  EXPECT_EQ(threads[0].replies[1].info->id, "r2");
  EXPECT_EQ(threads[0].replies[1].depth, 2);
  EXPECT_EQ(threads[0].state, engine::ReviewState::kAccepted);
  EXPECT_EQ(threads[0].state_author, "검토자");
  EXPECT_EQ(threads[1].root->id, "orphan");
  EXPECT_TRUE(threads[1].replies.empty());
  EXPECT_NE(thread_of(threads, "hl"), nullptr);
  EXPECT_EQ(thread_of(threads, "r1"), nullptr) << "답글 id 로는 찾지 않는다";
}

class AnnotationReplyTest : public ::testing::Test {
 protected:
  AnnotationReplyTest() : worker_(options()), window_(worker_, dispatcher_) {
    window_.resize(1200, 900);
    window_.show();
    window_.set_font_catalog(std::make_shared<const edit::FontCatalog>(
        edit::FontCatalog::from_entries({})));  // 시스템 글꼴 배제 (결정적)
  }
  static engine::PdfiumWorker::Options options() {
    engine::PdfiumWorker::Options o;
    o.use_system_fonts = false;
    return o;
  }
  DocumentView* view() { return window_.document_view(); }
  AnnotationCards* cards() { return window_.annotation_cards(); }
  bool idle() { return !window_.edit_controller()->busy() && !window_.saving(); }
  void open_copy(const char* name) {
    const auto copy = dir_ / name;
    std::filesystem::copy_file(testdata(name), copy);
    window_.open_file(QString::fromStdString(onpdf::path_to_utf8(copy)));
    ASSERT_TRUE(spin_until([&] {
      return window_.windowTitle().contains(QLatin1String(name)) && view()->has_document() &&
             idle();
    }));
  }
  // 주석 탭을 열고 카드 2장(스레드 2개)이 읽힐 때까지
  void open_fixture() {
    open_copy("annotation-replies.pdf");
    window_.set_work_tab(WorkTab::kAnnotate);
    ASSERT_TRUE(cards()->isVisible());
    ASSERT_TRUE(spin_until([&] { return idle() && cards()->shown_count() == 2; }));
  }
  // 첫 카드(하이라이트 hl)를 눌러 고른다
  void select_first_card() {
    emit cards() -> list()->clicked(cards()->list()->model()->index(0, 0));
    ASSERT_TRUE(spin_until([&] {
      const auto a = view()->selected_annotation();
      return a.has_value() && a->id == "hl";
    }));
  }
  template <typename T>
  T* find(const char* name) {
    auto* found = window_.findChild<T*>(QLatin1String(name));
    EXPECT_NE(found, nullptr) << name;
    return found;
  }
  QStringList menu_items(QMenu& menu) {
    QStringList out;
    for (QAction* a : menu.actions())
      if (!a->isSeparator() && !a->objectName().isEmpty()) out << a->objectName();
    return out;
  }

  ScopedTempDir dir_;
  UiDispatcher dispatcher_;
  engine::PdfiumWorker worker_;
  MainWindow window_;
};

TEST_F(AnnotationReplyTest, CardsShowThreadsRepliesAndState) {
  open_fixture();
  EXPECT_TRUE(cards()->title_text().contains(QStringLiteral("2"))) << "스레드 수";
  // 첫 스레드 = 하이라이트(답글 2: r1 → r2), 둘째 = 메모(답글 1 + 승인 상태)
  EXPECT_EQ(cards()->row_reply_count(0), 2);
  EXPECT_TRUE(cards()->row_state_text(0).isEmpty());
  EXPECT_EQ(cards()->row_reply_count(1), 1) << "상태 주석은 답글로 세지 않는다";
  EXPECT_EQ(cards()->row_state_text(1), review_state_text(engine::ReviewState::kAccepted));
  EXPECT_EQ(cards()->reply_row_count(), 0) << "고르기 전에는 답글 행이 없다";
  EXPECT_FALSE(cards()->composer()->isVisible());
  select_first_card();
  ASSERT_TRUE(spin_until([&] { return cards()->reply_row_count() == 2; }));
  EXPECT_EQ(cards()->row_kind(1), AnnotationCards::RowKind::kReply);
  EXPECT_EQ(cards()->row_kind(2), AnnotationCards::RowKind::kReply);
  EXPECT_EQ(cards()->row_kind(3), AnnotationCards::RowKind::kRoot);
  const QString reply_text = cards()->list()->model()->index(1, 0).data().toString();
  EXPECT_TRUE(reply_text.contains(QStringLiteral("확인했습니다"))) << reply_text.toStdString();
  EXPECT_TRUE(cards()->composer()->isVisible());
  EXPECT_TRUE(cards()->reply_edit()->isEnabled());
  EXPECT_FALSE(cards()->reply_button()->isEnabled()) << "글이 비면 보내기 꺼짐";
  // 답글 행을 누르면 그 스레드의 뿌리가 (다시) 고른 채로 남는다
  view()->clear_annotation_selection();
  ASSERT_TRUE(spin_until([&] { return !view()->selected_annotation().has_value(); }));
  select_first_card();
  ASSERT_TRUE(spin_until([&] { return cards()->reply_row_count() == 2; }));
  emit cards() -> list()->clicked(cards()->list()->model()->index(2, 0));
  ASSERT_TRUE(spin_until([&] {
    const auto a = view()->selected_annotation();
    return a.has_value() && a->id == "hl";
  }));
}

TEST_F(AnnotationReplyTest, ComposerAddsReplyAndChangesReviewState) {
  open_fixture();
  window_.settings().set_author(QStringLiteral("검토자"));
  select_first_card();
  ASSERT_TRUE(spin_until([&] { return cards()->composer()->isVisible(); }));
  cards()->reply_edit()->setPlainText(QStringLiteral("세 번째 답글"));
  ASSERT_TRUE(cards()->reply_button()->isEnabled());
  cards()->reply_button()->click();
  ASSERT_TRUE(spin_until([&] { return idle() && cards()->row_reply_count(0) == 3; }));
  EXPECT_TRUE(cards()->reply_edit()->toPlainText().isEmpty()) << "보낸 뒤 입력칸을 비운다";
  EXPECT_EQ(view()->selected_annotation()->id, "hl") << "선택이 유지된다";
  {  // 새 답글은 스레드 끝(전위 순서 — r1 → r2 → 새 답글)
    const QString last = cards()->list()->model()->index(3, 0).data().toString();
    EXPECT_TRUE(last.contains(QStringLiteral("세 번째 답글"))) << last.toStdString();
    EXPECT_TRUE(last.contains(QStringLiteral("검토자"))) << last.toStdString();
  }
  // 검토 상태: 콤보 → 상태 주석 → 배지. 실행 취소하면 배지가 사라진다
  QComboBox* combo = cards()->review_state_combo();
  const int completed = combo->findData(static_cast<int>(engine::ReviewState::kCompleted));
  ASSERT_GE(completed, 0);
  combo->setCurrentIndex(completed);
  emit combo->activated(completed);
  ASSERT_TRUE(spin_until([&] {
    return idle() &&
           cards()->row_state_text(0) == review_state_text(engine::ReviewState::kCompleted);
  }));
  EXPECT_EQ(cards()->row_reply_count(0), 3) << "상태 주석은 답글 수에 들지 않는다";
  // 속성 패널 콤보·메뉴 체크도 같은 상태
  EXPECT_EQ(window_.properties_panel()->review_state_combo()->currentData().toInt(),
            static_cast<int>(engine::ReviewState::kCompleted));
  EXPECT_TRUE(find<QAction>("review_state_completed")->isChecked());
  // 같은 상태를 다시 고르면 Command 가 없다
  EXPECT_FALSE(window_.set_review_state(0, "hl", engine::ReviewState::kCompleted));
  window_.edit_controller()->undo();
  ASSERT_TRUE(spin_until([&] { return idle() && cards()->row_state_text(0).isEmpty(); }));
  EXPECT_TRUE(find<QAction>("review_state_none")->isChecked());
  // 메뉴로 승인
  find<QAction>("review_state_accepted")->trigger();
  ASSERT_TRUE(spin_until([&] {
    return idle() &&
           cards()->row_state_text(0) == review_state_text(engine::ReviewState::kAccepted);
  }));
}

TEST_F(AnnotationReplyTest, ReplyToNoteWithoutNameReselectsIt) {
  open_fixture();
  // 둘째 카드 = NM 없는 메모("#3"): 답글을 달면 NM 을 받아 id 가 바뀐다 → 뷰가 다시 고른다
  emit cards() -> list()->clicked(cards()->list()->model()->index(1, 0));
  ASSERT_TRUE(spin_until([&] {
    const auto a = view()->selected_annotation();
    return a.has_value() && a->kind == engine::AnnotationKind::kText;
  }));
  const std::string before = view()->selected_annotation()->id;
  EXPECT_TRUE(before.starts_with("#"));
  ASSERT_TRUE(window_.add_reply(0, before, QStringLiteral("메모에 답글")));
  ASSERT_TRUE(spin_until([&] {
    const auto a = view()->selected_annotation();
    return idle() && a.has_value() && a->id.starts_with("onpdf-");
  }));
  ASSERT_TRUE(spin_until([&] { return cards()->row_reply_count(1) == 2; }));
  EXPECT_EQ(cards()->row_state_text(1), review_state_text(engine::ReviewState::kAccepted))
      << "기존 상태(r3 와 같은 부모)는 그대로";
  window_.edit_controller()->undo();
  ASSERT_TRUE(spin_until([&] { return idle() && cards()->row_reply_count(1) == 1; }));
}

TEST_F(AnnotationReplyTest, TreeShowsReplyChildrenAndStateSuffix) {
  open_fixture();
  QTreeWidget* tree = window_.annotation_panel()->tree();
  ASSERT_TRUE(spin_until(
      [&] { return tree->topLevelItemCount() == 1 && tree->topLevelItem(0)->childCount() == 2; }));
  QTreeWidgetItem* page = tree->topLevelItem(0);
  EXPECT_TRUE(page->text(0).contains(QStringLiteral("(2)"))) << "스레드 수";
  QTreeWidgetItem* hl = page->child(0);
  EXPECT_EQ(hl->childCount(), 2) << "답글 2개";
  EXPECT_TRUE(hl->child(0)->text(0).contains(QStringLiteral("확인했습니다")));
  QTreeWidgetItem* note = page->child(1);
  EXPECT_EQ(note->childCount(), 1) << "상태 주석은 항목이 아니다";
  EXPECT_TRUE(note->text(0).contains(review_state_text(engine::ReviewState::kAccepted)));
  // 답글 항목을 누르면 뿌리를 고른다
  emit tree->itemClicked(hl->child(1), 0);
  ASSERT_TRUE(spin_until([&] {
    const auto a = view()->selected_annotation();
    return a.has_value() && a->id == "hl";
  }));
}

TEST_F(AnnotationReplyTest, MenusOfferReplyAndReviewStateForAnnotations) {
  open_fixture();
  select_first_card();
  QMenu menu;
  window_.populate_view_menu(&menu);
  const QStringList items = menu_items(menu);
  EXPECT_TRUE(items.contains(QStringLiteral("reply_annotation"))) << items.join(", ").toStdString();
  EXPECT_TRUE(items.contains(QStringLiteral("review_state_menu")))
      << items.join(", ").toStdString();
  EXPECT_LE(items.size() - (items.contains(QStringLiteral("view_menu_more")) ? 1 : 0), 7);
  EXPECT_TRUE(window_.reply_annotation_action()->isEnabled());
  EXPECT_TRUE(window_.review_state_menu()->menuAction()->isEnabled());
  // "답글…" = 주석 탭 + 오른쪽 자리 + 작성칸
  window_.set_work_tab(WorkTab::kEdit);
  window_.reply_annotation_action()->trigger();
  EXPECT_EQ(window_.work_tab(), WorkTab::kAnnotate);
  ASSERT_TRUE(spin_until([&] { return cards()->composer()->isVisible(); }));
  // 선택이 없으면 꺼진다
  view()->clear_annotation_selection();
  ASSERT_TRUE(spin_until([&] { return !window_.reply_annotation_action()->isEnabled(); }));
}

// 선택 막대에도 검토 상태 (#475 — Figma 시안의 "완료 표시"): 오른쪽 클릭과 같은 하위 메뉴
TEST_F(AnnotationReplyTest, SelectionBarOffersReviewState) {
  open_fixture();
  select_first_card();
  SelectionToolbar* bar = window_.selection_toolbar();
  ASSERT_NE(bar, nullptr);
  ASSERT_TRUE(spin_until([&] { return bar->isVisible(); }));
  QAction* review = nullptr;
  for (const SelectionButton& b : bar->buttons())
    if (b.entry.item == SelectionItem::kReviewState) review = b.action;
  ASSERT_NE(review, nullptr);
  EXPECT_EQ(review, window_.review_state_menu()->menuAction());
  EXPECT_TRUE(review->isEnabled());
}

TEST_F(AnnotationReplyTest, SignedDocumentBlocksReplies) {
  open_copy("signed-dummy.pdf");
  window_.set_work_tab(WorkTab::kAnnotate);
  EXPECT_FALSE(window_.reply_allowed());
  EXPECT_FALSE(window_.properties_panel()->review_state_combo()->isEnabled());
  EXPECT_FALSE(window_.properties_panel()->review_state_combo()->toolTip().isEmpty())
      << "이유를 툴팁으로";
  EXPECT_FALSE(window_.add_reply(0, "#0", QStringLiteral("x")));
  EXPECT_FALSE(window_.set_review_state(0, "#0", engine::ReviewState::kAccepted));
}

}  // namespace
}  // namespace onpdf::app
