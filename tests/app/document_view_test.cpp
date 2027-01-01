#include "document_view.h"

#include "onpdf/core/engine/pdfium_worker.h"
#include "onpdf/core/platform/path.h"

#include "../test_support.h"
#include "dialog_helpers.h"
#include "document_session.h"
#include "ui_dispatcher.h"
#include <QApplication>
#include <QEventLoop>
#include <QFocusEvent>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QNativeGestureEvent>
#include <QPaintEvent>
#include <QPointingDevice>
#include <QScrollBar>
#include <QTimer>
#include <cmath>
#include <gtest/gtest.h>
#include <latch>
#include <memory>

namespace onpdf::app {
namespace {

using onpdf::test::pump_events;
using onpdf::test::spin_until;
using onpdf::test::testdata;

class DocumentViewTest : public ::testing::Test {
 protected:
  DocumentViewTest() : worker_(options()), session_(worker_, dispatcher_) {
    view_.resize(800, 600);
    view_.show();  // offscreen 이지만 레이아웃·뷰포트 크기 확정에 필요
  }
  static engine::PdfiumWorker::Options options() {
    engine::PdfiumWorker::Options o;
    o.use_system_fonts = false;
    return o;
  }
  // 람다가 지역 변수를 참조로 잡으므로 반환 전에 반드시 연결을 끊는다 (두 번째 open 에서 죽은 스택
  // 접근 방지)
  bool open(const char* name) {
    bool opened = false, failed = false;
    const auto c1 = QObject::connect(&session_, &DocumentSession::opened, &view_,
                                     [&](const QString&, int) { opened = true; });
    const auto c2 = QObject::connect(&session_, &DocumentSession::open_failed, &view_,
                                     [&](const QString&, const QString&) { failed = true; });
    session_.open(QString::fromStdString(onpdf::path_to_utf8(testdata(name))));
    const bool ok = spin_until([&] { return opened || failed; }) && !failed;
    QObject::disconnect(c1);
    QObject::disconnect(c2);
    if (!ok) return false;
    view_.set_document(session_.handle(), dispatcher_);
    return true;
  }
  bool wait_first_view() {
    if (view_.pending_visible_tiles() == 0) return true;
    bool done = false;
    const auto c =
        QObject::connect(&view_, &DocumentView::first_view_rendered, &view_, [&] { done = true; });
    const bool ok = spin_until([&] { return done; });
    QObject::disconnect(c);
    return ok;
  }

  bool wait_text(int page) {
    if (view_.text_index(page) != nullptr) return true;
    return spin_until([&] { return view_.text_index(page) != nullptr; });
  }
  void send_mouse(QEvent::Type type, QPointF pos, Qt::MouseButton button = Qt::LeftButton,
                  Qt::MouseButtons buttons = Qt::LeftButton) {
    QMouseEvent ev(type, pos, view_.viewport()->mapToGlobal(pos.toPoint()), button, buttons,
                   Qt::NoModifier);
    QApplication::sendEvent(view_.viewport(), &ev);
  }
  void drag(QPointF from, QPointF to) {
    send_mouse(QEvent::MouseButtonPress, from);
    send_mouse(QEvent::MouseMove, (from + to) / 2);
    send_mouse(QEvent::MouseMove, to);
    send_mouse(QEvent::MouseButtonRelease, to, Qt::LeftButton, Qt::NoButton);
  }
  QPointF char_center(int page, int ch) {
    const auto* index = view_.text_index(page);
    const auto& box = index->chars[static_cast<std::size_t>(ch)].box;
    return view_.page_point_to_viewport(page, {box.x + box.w / 2, box.y + box.h / 2});
  }
  // 드래그 시작점은 글자 왼쪽 가장자리(그 글자부터 포함), 끝점은 오른쪽 가장자리 너머(그 글자까지
  // 포함)
  QPointF char_left(int page, int ch) {
    const auto* index = view_.text_index(page);
    const auto& box = index->chars[static_cast<std::size_t>(ch)].box;
    return view_.page_point_to_viewport(page, {box.x + 0.5, box.y + box.h / 2});
  }
  QPointF char_right(int page, int ch) {
    const auto* index = view_.text_index(page);
    const auto& box = index->chars[static_cast<std::size_t>(ch)].box;
    return view_.page_point_to_viewport(page, {box.right() + 0.5, box.y + box.h / 2});
  }

  UiDispatcher dispatcher_;
  engine::PdfiumWorker worker_;
  DocumentSession session_;
  DocumentView view_;
};

TEST_F(DocumentViewTest, DragSelectsKoreanText) {
  ASSERT_TRUE(open("korean-embedded.pdf"));
  ASSERT_TRUE(wait_text(0));
  const auto* index = view_.text_index(0);
  const view::TextRange line0 = index->lines[0].chars;
  bool changed = false;
  QObject::connect(&view_, &DocumentView::selection_changed, &view_,
                   [&](bool has) { changed = has; });
  drag(char_left(0, line0.start), char_right(0, line0.end - 1));
  EXPECT_TRUE(changed);
  EXPECT_TRUE(view_.has_selection());
  EXPECT_EQ(view_.selected_text(), QStringLiteral("안녕하세요, OnPdf 입니다."));
  // 배율이 바뀌어도 같은 글자가 선택된 채
  view_.set_zoom(2.0);
  EXPECT_EQ(view_.selected_text(), QStringLiteral("안녕하세요, OnPdf 입니다."));
}

TEST_F(DocumentViewTest, ReverseDragAndEscape) {
  ASSERT_TRUE(open("korean-embedded.pdf"));
  ASSERT_TRUE(wait_text(0));
  const auto* index = view_.text_index(0);
  const view::TextRange line1 = index->lines[1].chars;
  drag(char_right(0, line1.end - 1), char_left(0, line1.start));
  EXPECT_EQ(view_.selected_text(), QStringLiteral("한글 CID 폰트 임베딩 테스트 문서입니다."));
  QKeyEvent esc(QEvent::KeyPress, Qt::Key_Escape, Qt::NoModifier);
  QApplication::sendEvent(&view_, &esc);
  EXPECT_FALSE(view_.has_selection());
  EXPECT_TRUE(view_.selected_text().isEmpty());
}

TEST_F(DocumentViewTest, DoubleClickSelectsWord) {
  ASSERT_TRUE(open("simple.pdf"));
  ASSERT_TRUE(wait_text(0));
  const auto* index = view_.text_index(0);
  // 줄 0: "OnPdf M0 test page" → 'M0' 의 'M' 은 인덱스 6
  const QPointF at = char_center(0, 6);
  send_mouse(QEvent::MouseButtonPress, at);
  send_mouse(QEvent::MouseButtonRelease, at, Qt::LeftButton, Qt::NoButton);
  send_mouse(QEvent::MouseButtonDblClick, at);
  send_mouse(QEvent::MouseButtonRelease, at, Qt::LeftButton, Qt::NoButton);
  EXPECT_EQ(view_.selected_text(), QStringLiteral("M0"));
  (void)index;
}

TEST_F(DocumentViewTest, CrossPageDragJoinsWithBlankLine) {
  ASSERT_TRUE(open("simple.pdf"));
  ASSERT_TRUE(wait_text(0));
  view_.set_zoom(0.4);  // 두 쪽이 한 뷰포트에
  ASSERT_TRUE(wait_text(1));
  const auto* p0 = view_.text_index(0);
  const QPointF from = char_left(0, p0->lines.back().chars.start);
  const QPointF to = char_right(1, 5);
  drag(from, to);
  const QString text = view_.selected_text();
  EXPECT_TRUE(text.startsWith(QStringLiteral("Letter portrait"))) << text.toStdString();
  EXPECT_TRUE(text.contains(QStringLiteral("\n\n"))) << text.toStdString();
  EXPECT_TRUE(text.endsWith(QStringLiteral("Page 2"))) << text.toStdString();
}

TEST_F(DocumentViewTest, ClickOnLinksActivatesWithoutOpening) {
  ASSERT_TRUE(open("annotations.pdf"));
  ASSERT_TRUE(wait_text(0));
  std::vector<view::Link> activated;
  QObject::connect(&view_, &DocumentView::link_activated, &view_,
                   [&](const view::Link& l) { activated.push_back(l); });
  // 내부 링크 Rect [72 360 300 380] → 쪽 포인트 (100, 792-370)
  const QPointF internal = view_.page_point_to_viewport(0, {100, 792 - 370});
  send_mouse(QEvent::MouseButtonPress, internal);
  send_mouse(QEvent::MouseButtonRelease, internal, Qt::LeftButton, Qt::NoButton);
  ASSERT_EQ(activated.size(), 1u);
  EXPECT_EQ(activated[0].kind, view::LinkKind::kPage);
  EXPECT_EQ(activated[0].page, 1);
  // 외부(차단) 링크 Rect [72 320 300 340]
  const QPointF blocked = view_.page_point_to_viewport(0, {100, 792 - 330});
  send_mouse(QEvent::MouseButtonPress, blocked);
  send_mouse(QEvent::MouseButtonRelease, blocked, Qt::LeftButton, Qt::NoButton);
  ASSERT_EQ(activated.size(), 2u);
  EXPECT_EQ(activated[1].kind, view::LinkKind::kUri);
  EXPECT_FALSE(view::is_safe_uri(activated[1].uri));
  // 링크 위에서 끌면 텍스트 선택으로 바뀌고 활성화되지 않는다
  drag(internal, internal + QPointF(60, 0));
  EXPECT_EQ(activated.size(), 2u);
  // 내부 링크 이동 (링크 위치는 추출 때 쪽 포인트로 변환되어 있다)
  ASSERT_TRUE(activated[0].location.has_value());
  view_.scroll_to_page_point(activated[0].page, *activated[0].location);
  EXPECT_EQ(view_.current_page(), 1);
}

TEST_F(DocumentViewTest, HoverReportsLinkTarget) {
  ASSERT_TRUE(open("annotations.pdf"));
  ASSERT_TRUE(wait_text(0));
  QString hovered;
  QObject::connect(&view_, &DocumentView::link_hovered, &view_,
                   [&](const QString& t) { hovered = t; });
  send_mouse(QEvent::MouseMove, view_.page_point_to_viewport(0, {100, 792 - 410}), Qt::NoButton,
             Qt::NoButton);
  EXPECT_EQ(hovered, QStringLiteral("https://github.com/Edgar-J-Shin/OnPdf"));
  EXPECT_EQ(view_.viewport()->cursor().shape(), Qt::PointingHandCursor);
  send_mouse(QEvent::MouseMove, view_.page_point_to_viewport(0, {300, 600}), Qt::NoButton,
             Qt::NoButton);
  EXPECT_TRUE(hovered.isEmpty());
  EXPECT_EQ(view_.viewport()->cursor().shape(), Qt::ArrowCursor);
}

TEST_F(DocumentViewTest, StaleTextIndexIgnoredAfterReplace) {
  ASSERT_TRUE(open("large-1000.pdf"));
  view_.verticalScrollBar()->setValue(view_.verticalScrollBar()->maximum() / 2);
  // 새 문서가 설치된 뒤에는 이전 문서(1,000쪽)의 인덱스가 캐시에도, 시그널에도 나타나면 안 된다.
  // (이전 문서의 대기 작업은 핸들 close 로 kInvalidState 가 되며, 그 결과는 캐시하지 않는다)
  ASSERT_TRUE(open("scanned.pdf"));
  std::vector<int> ready_pages;
  QObject::connect(&view_, &DocumentView::text_index_ready, &view_,
                   [&](int p) { ready_pages.push_back(p); });
  ASSERT_TRUE(wait_text(0));
  pump_events(150);
  EXPECT_EQ(view_.text_index(0)->char_count(), 0);
  // scanned.pdf 는 3쪽: 0~2 는 가시 ±1 프리페치로 정당하게 인덱싱될 수 있다. 그 밖(이전 문서
  // 범위)은 절대 없어야 한다
  for (int p : ready_pages) EXPECT_LT(p, 3) << "stale index from previous document: page " << p;
  for (int p = 3; p < 1000; ++p) EXPECT_EQ(view_.text_index(p), nullptr) << p;
  EXPECT_FALSE(view_.has_selection());
  EXPECT_EQ(view_.text_index(0)->page, 0);
}

// 다른 쪽의 편집이 세대를 올려도 진행 중이던 쪽의 주석 요청은 다시 걸린다 (#432): 옛 세대
// 결과는 버려지므로, 요청 표시만 남으면 그 쪽은 스크롤해 멀어질 때까지 주석이 오지 않았다
TEST_F(DocumentViewTest, InvalidatingOtherPageKeepsInFlightPageLoading) {
  ASSERT_TRUE(open("simple.pdf"));
  ASSERT_TRUE(spin_until([&] { return view_.annotations(0) != nullptr; }));
  // 워커를 막아 두고 0쪽을 다시 요청시킨다 → 그 요청은 워커 큐에 머문다
  auto entered = std::make_shared<std::latch>(1);
  auto release = std::make_shared<std::latch>(1);
  worker_.post([entered, release](bool) {
    entered->count_down();
    release->wait();
  });
  entered->wait();
  view_.invalidate_pages({0}, false);
  EXPECT_EQ(view_.annotations(0), nullptr);
  view_.invalidate_pages({1}, false);  // 세대↑: 큐의 0쪽 결과는 옛 세대가 된다
  release->count_down();
  EXPECT_TRUE(spin_until([&] { return view_.annotations(0) != nullptr; }, 5000));
}

TEST_F(DocumentViewTest, SelectAllOnCurrentPage) {
  ASSERT_TRUE(open("korean-embedded.pdf"));
  ASSERT_TRUE(wait_text(0));
  view_.select_all_on_current_page();
  EXPECT_TRUE(view_.has_selection());
  EXPECT_EQ(view_.selected_text().split(QLatin1Char('\n')).size(), 4);
  view_.clear_selection();
  EXPECT_FALSE(view_.has_selection());
}

TEST_F(DocumentViewTest, OpensAndRendersFirstView) {
  ASSERT_TRUE(open("simple.pdf"));
  EXPECT_EQ(view_.page_count(), 2);
  EXPECT_EQ(view_.current_page(), 0);
  EXPECT_EQ(view_.zoom_mode(), ZoomMode::kFitWidth);
  ASSERT_TRUE(wait_first_view());
  EXPECT_EQ(view_.pending_visible_tiles(), 0);
  EXPECT_GT(view_.cache_stats().count, 0u);
  EXPECT_GT(view_.scheduler_stats().completed, 0);
}

TEST_F(DocumentViewTest, ScrollingLargeDocumentRequestsBoundedTiles) {
  ASSERT_TRUE(open("large-1000.pdf"));
  ASSERT_EQ(view_.page_count(), 1000);
  QScrollBar* v = view_.verticalScrollBar();
  const int max = v->maximum();
  ASSERT_GT(max, 0);
  // 10단계로 끝까지 이동. 각 단계에서 요청은 뷰포트 타일 + 미리보기 + 앞뒤 쪽 프리페치 정도여야
  // 한다
  for (int i = 1; i <= 10; ++i) v->setValue(max * i / 10);
  EXPECT_EQ(view_.current_page(), 999);
  const int requested = view_.scheduler_stats().requested;
  // 뷰포트당 타일 수는 화면 배율의 제곱에 비례한다 (Retina dpr 2 → 4배)
  const double dpr = view_.devicePixelRatioF();
  EXPECT_LT(requested, static_cast<int>(10 * 40 * dpr * dpr))
      << "requests should be bounded by viewport, not document size";
  EXPECT_GT(requested, 10);
  // 지나간 뷰포트의 요청은 취소된다
  EXPECT_GT(view_.scheduler_stats().cancelled, 0);
  ASSERT_TRUE(wait_first_view());
  EXPECT_GT(view_.cache_stats().count, 0u);
  EXPECT_LE(view_.cache_stats().bytes, std::size_t{256} << 20);
}

TEST_F(DocumentViewTest, ZoomKeepsAnchorAndClamps) {
  ASSERT_TRUE(open("mixed-sizes.pdf"));
  view_.set_zoom(1.0);
  EXPECT_EQ(view_.zoom_mode(), ZoomMode::kCustom);
  view_.go_to_page(2);
  const int page_before = view_.current_page();
  view_.set_zoom(2.0, QPointF(400, 300));
  EXPECT_DOUBLE_EQ(view_.zoom(), 2.0);
  EXPECT_EQ(view_.current_page(), page_before);  // 중앙 앵커 → 같은 쪽이 중앙에 남는다
  view_.set_zoom(100.0);
  EXPECT_DOUBLE_EQ(view_.zoom(), DocumentView::kMaxZoom);
  view_.set_zoom(0.0);
  EXPECT_DOUBLE_EQ(view_.zoom(), DocumentView::kMinZoom);
}

TEST_F(DocumentViewTest, HorizontalAnchorWhenDocumentNarrowerThanViewport) {
  // bookmarks.pdf 는 전 쪽 Letter(612pt) 라 100% 에서도 문서 폭(644px)이 뷰포트보다 좁다 → 가운데
  // 정렬 오프셋 존재
  ASSERT_TRUE(open("bookmarks.pdf"));
  view_.set_zoom(0.5);
  const double vw = view_.viewport()->width();
  ASSERT_GT(vw, 700);
  ASSERT_EQ(view_.horizontalScrollBar()->maximum(), 0);
  // 뷰 x = hoff + margin + page_x. 0.5 배율에서 쪽 안 x=150px(= 300pt) 지점을 앵커로 2배 확대
  const double hoff_before = std::floor((vw - (306 + 32)) / 2.0);
  const QPointF anchor(hoff_before + 16 + 150, 100);
  view_.set_zoom(1.0, anchor);
  ASSERT_EQ(view_.horizontalScrollBar()->maximum(), 0);  // 644 < vw → 여전히 스크롤 없음
  // 같은 문서 지점(300pt = 1.0 배율에서 300px) 의 새 뷰 x
  const double hoff_after = std::floor((vw - (612 + 32)) / 2.0);
  const double new_view_x = hoff_after + 16 + 300 - view_.horizontalScrollBar()->value();
  // 가로 스크롤이 불가능하므로 앵커를 정확히 고정할 수는 없지만, 오프셋을 무시한 구현은 수십 px 을
  // 튀게 한다. 올바른 구현은 "스크롤 0 + 새 오프셋" 이라는 유일한 해를 내므로 그 값과 일치해야 한다
  EXPECT_NEAR(new_view_x, hoff_after + 316, 1.0);
  EXPECT_EQ(view_.horizontalScrollBar()->value(), 0);
  EXPECT_EQ(view_.current_page(), 0);
}

TEST_F(DocumentViewTest, GoToPageAndPageSignal) {
  ASSERT_TRUE(open("bookmarks.pdf"));
  int last = -1;
  QObject::connect(&view_, &DocumentView::current_page_changed, &view_, [&](int p) { last = p; });
  view_.go_to_page(7);
  EXPECT_EQ(view_.current_page(), 7);
  EXPECT_EQ(last, 7);
  view_.go_to_page(999);
  EXPECT_EQ(view_.current_page(), 9);
}

TEST_F(DocumentViewTest, ReplacingDocumentDropsLateTiles) {
  ASSERT_TRUE(open("large-1000.pdf"));
  view_.verticalScrollBar()->setValue(view_.verticalScrollBar()->maximum() / 2);
  const int in_flight_before = view_.scheduler_stats().requested;
  EXPECT_GT(in_flight_before, 0);
  // 즉시 다른 문서로 교체: 이전 문서의 타일이 늦게 도착해도 새 캐시에는 들어가지 않는다
  ASSERT_TRUE(open("simple.pdf"));
  ASSERT_TRUE(wait_first_view());
  EXPECT_EQ(view_.page_count(), 2);
  // 캐시에는 새 문서(2쪽)의 타일만 있어야 한다. 이전 문서(500쪽 근처)의 늦은 타일이 섞이면 실패
  const auto keys = view_.cache_keys();
  EXPECT_FALSE(keys.empty());
  for (const auto& key : keys) {
    EXPECT_GE(key.page, 0);
    EXPECT_LT(key.page, 2) << "late tile from previous document leaked into cache";
  }
}

TEST_F(DocumentViewTest, ClearDocumentResetsState) {
  ASSERT_TRUE(open("simple.pdf"));
  ASSERT_TRUE(wait_first_view());
  view_.clear_document(QStringLiteral("empty"));
  EXPECT_FALSE(view_.has_document());
  EXPECT_EQ(view_.current_page(), -1);
  EXPECT_EQ(view_.cache_stats().count, 0u);
  EXPECT_EQ(view_.verticalScrollBar()->maximum(), 0);
}

// 짧은 쪽(명함)·마지막 쪽으로 이동해도 현재 쪽은 이동한 쪽이다. 사용자가 스크롤하면 다시 중앙 기준
TEST_F(DocumentViewTest, GoToPageKeepsShortAndLastPage) {
  ASSERT_TRUE(open("mixed-sizes.pdf"));
  const int last = view_.page_count() - 1;
  int signalled = -1;
  QObject::connect(&view_, &DocumentView::current_page_changed, &view_,
                   [&](int p) { signalled = p; });
  view_.go_to_page(4);  // 252×144pt 명함: 뷰포트 중앙은 다음 쪽에 걸린다
  EXPECT_EQ(view_.current_page(), 4);
  EXPECT_EQ(signalled, 4);
  view_.go_to_page(last);  // 문서 끝: 쪽 위를 뷰포트 위로 올릴 수 없다
  EXPECT_EQ(view_.current_page(), last);
  EXPECT_EQ(signalled, last);
  // 같은 쪽으로 다시 이동해도 유지
  view_.go_to_page(4);
  view_.go_to_page(4);
  EXPECT_EQ(view_.current_page(), 4);
  // 사용자가 스크롤하면 고정이 풀린다
  view_.verticalScrollBar()->setValue(0);
  EXPECT_EQ(view_.current_page(), 0);
  // scroll_to_page_point 도 같은 규칙
  view_.scroll_to_page_point(4, {0, 0});
  EXPECT_EQ(view_.current_page(), 4);
}

// 배율이 바뀌면 스크롤 값이 같아도 고정을 풀고 중앙 기준으로 다시 계산한다:
// 맨 위(값 0)에서 0쪽으로 이동해 고정한 뒤 크게 축소하면 값은 0 그대로지만 중앙에는 뒤쪽 쪽이 온다
TEST_F(DocumentViewTest, ZoomReleasesPageAnchor) {
  ASSERT_TRUE(open("bookmarks.pdf"));
  view_.go_to_page(0);
  ASSERT_EQ(view_.verticalScrollBar()->value(), 0);
  // 앵커를 0쪽 왼쪽 위 모서리에 두면 확대 후에도 그 모서리가 같은 자리에 남아 스크롤 값이 0
  // 그대로다
  view_.set_zoom(DocumentView::kMinZoom, view_.page_point_to_viewport(0, {0, 0}));
  ASSERT_EQ(view_.verticalScrollBar()->value(), 0);  // 전제: 값이 그대로
  const auto center = view_.page_point_at(
      QPointF(view_.viewport()->width() / 2.0, view_.viewport()->height() / 2.0));
  ASSERT_TRUE(center);
  ASSERT_GT(center->first, 0);  // 전제: 중앙이 0쪽이 아니다
  EXPECT_EQ(view_.current_page(), center->first);
}

// 텍스트 인덱스가 아직 없는 쪽에서 드래그해도, 인덱스가 오면 실제로 누른 글자부터 선택된다
TEST_F(DocumentViewTest, DragOnUnloadedPageResolvesWhenIndexArrives) {
  ASSERT_TRUE(open("bookmarks.pdf"));
  view_.go_to_page(5);  // 이벤트를 처리하지 않았으므로 5쪽 인덱스는 아직 없다
  ASSERT_EQ(view_.text_index(5), nullptr);
  // "Bookmarks test - page 6 of 10" 줄 (사용자 y=720, 20pt) 의 가운데쯤에서 오른쪽으로
  const QPointF from = view_.page_point_to_viewport(5, {170, 66});
  const QPointF to = view_.page_point_to_viewport(5, {260, 66});
  drag(from, to);
  ASSERT_TRUE(wait_text(5));
  QApplication::processEvents();
  const auto& sel = view_.selection();
  ASSERT_EQ(sel.anchor().page, 5);
  const auto* index = view_.text_index(5);
  EXPECT_EQ(sel.anchor().index, index->nearest_position({170, 66}));
  EXPECT_EQ(sel.focus().index, index->nearest_position({260, 66}));
  EXPECT_GT(sel.anchor().index, 0);  // 쪽 첫 글자가 아니다
  const QString text = view_.selected_text();
  EXPECT_FALSE(text.isEmpty());
  EXPECT_FALSE(text.startsWith(QStringLiteral("Bookmarks")));
}

// 선택이 바뀌면 바뀐 사각형만 다시 그린다
TEST_F(DocumentViewTest, SelectionChangeRepaintsOnlySelectionArea) {
  ASSERT_TRUE(open("korean-embedded.pdf"));
  ASSERT_TRUE(wait_text(0));
  const view::TextRange line0 = view_.text_index(0)->lines[0].chars;
  drag(char_left(0, line0.start), char_right(0, line0.start + 2));
  QApplication::processEvents();
  // 늦게 오는 타일·미리보기가 스파이 중에 전체를 다시 그리지 않게 렌더가 가라앉을 때까지 기다린다
  // (Windows CI 에서 간헐 실패)
  ASSERT_TRUE(spin_until([&] { return view_.pending_visible_tiles() == 0; }));
  pump_events(300);

  struct PaintSpy : QObject {
    QRect bounds;
    bool eventFilter(QObject*, QEvent* e) override {
      if (e->type() == QEvent::Paint)
        bounds |= static_cast<QPaintEvent*>(e)->region().boundingRect();
      return false;
    }
  } spy;
  view_.viewport()->installEventFilter(&spy);
  drag(char_left(0, line0.start), char_right(0, line0.start + 4));
  QApplication::processEvents();
  view_.viewport()->removeEventFilter(&spy);
  ASSERT_FALSE(spy.bounds.isEmpty());
  EXPECT_LT(spy.bounds.height(), view_.viewport()->height() / 4)
      << "selection change repainted the whole view";
  EXPECT_LT(spy.bounds.width(), view_.viewport()->width());
}

// −/+ 는 지금 배율에 곱하지 않고 5% 눈금으로 (#353)
TEST_F(DocumentViewTest, ZoomButtonsStepInFivePercent) {
  EXPECT_DOUBLE_EQ(DocumentView::next_zoom_step(1.0, +1), 1.05);
  EXPECT_DOUBLE_EQ(DocumentView::next_zoom_step(1.0, -1), 0.95);
  EXPECT_NEAR(DocumentView::next_zoom_step(1.03, +1), 1.05, 1e-9) << "맞춤 배율은 다음 눈금으로";
  EXPECT_NEAR(DocumentView::next_zoom_step(1.03, -1), 1.00, 1e-9);
  EXPECT_NEAR(DocumentView::next_zoom_step(1.1, +1), 1.15, 1e-9) << "부동소수 1.1 = 22 눈금";
  EXPECT_NEAR(DocumentView::next_zoom_step(1.15, -1), 1.10, 1e-9);
  EXPECT_DOUBLE_EQ(DocumentView::next_zoom_step(DocumentView::kMaxZoom, +1),
                   DocumentView::kMaxZoom);
  EXPECT_DOUBLE_EQ(DocumentView::next_zoom_step(DocumentView::kMinZoom, -1),
                   DocumentView::kMinZoom);
  ASSERT_TRUE(open("simple.pdf"));
  view_.set_zoom(1.0);
  view_.zoom_in();
  view_.zoom_in();
  EXPECT_NEAR(view_.zoom(), 1.10, 1e-9);
  view_.zoom_out();
  EXPECT_NEAR(view_.zoom(), 1.05, 1e-9);
}

// 트랙패드 핀치(NativeGesture) 는 viewport 로 와서 그 지점을 앵커로 확대한다
TEST_F(DocumentViewTest, PinchGestureZoomsAroundPoint) {
  ASSERT_TRUE(open("simple.pdf"));
  const double before = view_.zoom();
  const QPointF pos(view_.viewport()->width() / 2.0, view_.viewport()->height() / 3.0);
  const auto anchor_before = view_.page_point_at(pos);
  ASSERT_TRUE(anchor_before);
  QNativeGestureEvent pinch(Qt::ZoomNativeGesture, QPointingDevice::primaryPointingDevice(), 2, pos,
                            pos, view_.viewport()->mapToGlobal(pos), 0.25, QPointF());
  QApplication::sendEvent(view_.viewport(), &pinch);
  EXPECT_NEAR(view_.zoom() / before, 1.25, 0.03);
  const auto anchor_after = view_.page_point_at(pos);
  ASSERT_TRUE(anchor_after);
  EXPECT_EQ(anchor_after->first, anchor_before->first);
  EXPECT_NEAR(anchor_after->second.y, anchor_before->second.y, 2.0);  // 손가락 아래 지점이 고정
}

// 두 쪽 보기 (UX 계획 2단계): 0·1 쪽이 한 줄에, 끄면 다시 세로로
TEST_F(DocumentViewTest, TwoPageViewPlacesPagesSideBySide) {
  ASSERT_TRUE(open("simple.pdf"));
  const QPointF single1 = view_.page_point_to_viewport(1, {0, 0});
  view_.set_two_page(true);
  EXPECT_TRUE(view_.two_page());
  const QPointF p0 = view_.page_point_to_viewport(0, {0, 0});
  const QPointF p1 = view_.page_point_to_viewport(1, {0, 0});
  EXPECT_NEAR(p1.y(), p0.y(), 1.0);  // 같은 줄
  EXPECT_GT(p1.x(), p0.x() + 50.0);  // 오른쪽
  EXPECT_EQ(view_.zoom_mode(), ZoomMode::kFitWidth);  // 맞춤 방식은 그대로, 줄 폭 기준
  view_.set_two_page(false);
  const QPointF back1 = view_.page_point_to_viewport(1, {0, 0});
  EXPECT_GT(back1.y(), view_.page_point_to_viewport(0, {0, 0}).y() + 50.0);
  EXPECT_NEAR(back1.x(), single1.x(), 1.0);
}

// 어두운 종이: 쪽 바탕이 어둡게 보인다 (타일이 오기 전 흰 바탕도 뒤집힌다)
// 어두운 종이 (#479): 켜자마자 종이가 어둡고(옛 흰 타일을 섞지 않는다), 다시 그린 타일에서 그림은
// 원래 색이다. dark-paper.pdf 쪽 직속 그림의 녹색 칸 = 쪽 포인트 (105.75, 588.25)
TEST_F(DocumentViewTest, DarkPaperDarkensTextButKeepsPictures) {
  ASSERT_TRUE(open("dark-paper.pdf"));
  view_.set_zoom_mode(ZoomMode::kFitPage);  // 그림 칸까지 한 화면에
  ASSERT_TRUE(spin_until([&] { return view_.pending_visible_tiles() == 0; }));
  const QPoint margin = view_.page_point_to_viewport(0, {10, 10}).toPoint();
  const QPoint picture = view_.page_point_to_viewport(0, {105.75, 588.25}).toPoint();
  const auto color_at = [&](QPoint at) {
    view_.viewport()->repaint();
    return view_.viewport()->grab().toImage().pixelColor(at);
  };
  const QColor original = color_at(picture);
  ASSERT_GT(original.green(), original.red() + 60) << "그림의 녹색 칸";
  EXPECT_GT(color_at(margin).lightness(), 200);

  view_.set_dark_paper(true);
  EXPECT_TRUE(view_.dark_paper());
  EXPECT_LT(color_at(margin).lightness(), 60);  // 타일이 오기 전에도 어둡다
  const auto same = [](const QColor& a, const QColor& b) {
    return std::abs(a.red() - b.red()) <= 8 && std::abs(a.green() - b.green()) <= 8 &&
           std::abs(a.blue() - b.blue()) <= 8;
  };
  EXPECT_TRUE(spin_until([&] { return view_.pending_visible_tiles() == 0; }));
  EXPECT_TRUE(spin_until([&] { return same(color_at(picture), original); }))
      << "그림은 원래 색 " << color_at(picture).name().toStdString();
  EXPECT_LT(color_at(margin).lightness(), 60);

  view_.set_dark_paper(false);
  EXPECT_TRUE(spin_until([&] {
    return color_at(margin).lightness() > 200 && same(color_at(picture), original);
  }));
}

// 화면 끌기 (#384): 휠 단추로 끌면 가로·세로로 따라오고 고른 도구는 그대로다
TEST_F(DocumentViewTest, MiddleButtonDragPansWithAnyTool) {
  ASSERT_TRUE(open("simple.pdf"));
  ASSERT_TRUE(wait_first_view());
  view_.set_zoom(4.0);
  view_.set_tool(AnnotationTool::kPen);
  QScrollBar* h = view_.horizontalScrollBar();
  QScrollBar* v = view_.verticalScrollBar();
  h->setValue(100);
  v->setValue(200);
  int inks = 0;
  QObject::connect(&view_, &DocumentView::ink_requested, &view_, [&] { ++inks; });
  const QPointF from(200, 200);
  send_mouse(QEvent::MouseButtonPress, from, Qt::MiddleButton, Qt::MiddleButton);
  EXPECT_EQ(view_.viewport()->cursor().shape(), Qt::ClosedHandCursor);
  send_mouse(QEvent::MouseMove, from - QPointF(30, 50), Qt::NoButton, Qt::MiddleButton);
  EXPECT_EQ(h->value(), 130);
  EXPECT_EQ(v->value(), 250);
  // 끄는 동안 왼쪽 단추를 눌러도 그리지 않는다
  send_mouse(QEvent::MouseButtonPress, from, Qt::LeftButton, Qt::LeftButton | Qt::MiddleButton);
  send_mouse(QEvent::MouseButtonRelease, from, Qt::LeftButton, Qt::MiddleButton);
  send_mouse(QEvent::MouseMove, from, Qt::NoButton, Qt::MiddleButton);
  EXPECT_EQ(h->value(), 100);
  EXPECT_EQ(v->value(), 200);
  send_mouse(QEvent::MouseButtonRelease, from, Qt::MiddleButton, Qt::NoButton);
  EXPECT_NE(view_.viewport()->cursor().shape(), Qt::ClosedHandCursor);
  EXPECT_EQ(view_.tool(), AnnotationTool::kPen);
  send_mouse(QEvent::MouseMove, from + QPointF(40, 40), Qt::NoButton, Qt::NoButton);
  EXPECT_EQ(v->value(), 200);  // 놓은 뒤에는 따라오지 않는다
  EXPECT_EQ(inks, 0);
}

TEST_F(DocumentViewTest, SpaceDragPansInsteadOfSelecting) {
  ASSERT_TRUE(open("simple.pdf"));
  ASSERT_TRUE(wait_first_view());
  ASSERT_TRUE(wait_text(0));
  const auto space = [&](QEvent::Type type, bool repeat = false) {
    QKeyEvent ev(type, Qt::Key_Space, Qt::NoModifier, QStringLiteral(" "), repeat);
    QApplication::sendEvent(&view_, &ev);
  };
  view_.set_zoom(3.0);
  QScrollBar* v = view_.verticalScrollBar();
  v->setValue(100);
  const QPointF from(200, 200);
  space(QEvent::KeyPress);
  EXPECT_EQ(view_.viewport()->cursor().shape(), Qt::OpenHandCursor);
  send_mouse(QEvent::MouseButtonPress, from);
  // 누르고 있으면 반복 입력이 온다 — 끌기가 끊기지 않는다
  space(QEvent::KeyRelease, true);
  space(QEvent::KeyPress, true);
  send_mouse(QEvent::MouseMove, from - QPointF(0, 40), Qt::NoButton, Qt::LeftButton);
  EXPECT_EQ(v->value(), 140);
  space(QEvent::KeyRelease);  // 단추보다 먼저 놓아도 이어진다
  send_mouse(QEvent::MouseMove, from - QPointF(0, 60), Qt::NoButton, Qt::LeftButton);
  EXPECT_EQ(v->value(), 160);
  send_mouse(QEvent::MouseButtonRelease, from, Qt::LeftButton, Qt::NoButton);
  EXPECT_FALSE(view_.has_selection());
  EXPECT_NE(view_.viewport()->cursor().shape(), Qt::OpenHandCursor);
  // 포커스를 잃으면 누른 상태도 잊는다 (놓는 이벤트가 오지 않는다)
  space(QEvent::KeyPress);
  send_mouse(QEvent::MouseButtonPress, from);
  QFocusEvent out(QEvent::FocusOut, Qt::ActiveWindowFocusReason);
  QApplication::sendEvent(&view_, &out);
  send_mouse(QEvent::MouseMove, from - QPointF(0, 30), Qt::NoButton, Qt::LeftButton);
  EXPECT_EQ(v->value(), 160);
  send_mouse(QEvent::MouseButtonRelease, from, Qt::LeftButton, Qt::NoButton);
  drag(char_left(0, 0), char_right(0, 3));  // 왼쪽 끌기는 다시 글자 선택이다
  EXPECT_EQ(v->value(), 160);
}

}  // namespace
}  // namespace onpdf::app
