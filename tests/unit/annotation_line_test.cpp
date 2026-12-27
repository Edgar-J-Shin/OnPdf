// 선·화살표 엔진 (#391, 실제 PDFium): /Square 운반체 + 우리 AP 로 만들기·조회 왕복·렌더 픽셀·끝점·이동·
// 삭제 복원·저장(/Subtype /Line 재작성·검증·다시 열기 같은 모양)·다른 프로그램 선 5종·서명 문서·암호 문서·
// AP 생성 건너뛰기·qpdf 재작성 거절
#include "onpdf/core/engine/pdfium_document.h"
#include "onpdf/core/engine/qpdf_tools.h"
#include "onpdf/core/engine/save.h"
#include "onpdf/edit/line_appearance.h"

#include "../test_support.h"
#include <cmath>
#include <gtest/gtest.h>
#include <string>
#include <vector>

namespace onpdf::engine {
namespace {

using onpdf::test::block_mean_diff;
using onpdf::test::ScopedTempDir;
using onpdf::test::testdata;

const AnnotationInfo* find_id(const std::vector<AnnotationInfo>& list, const std::string& id) {
  for (const auto& a : list)
    if (a.id == id) return &a;
  return nullptr;
}

Bitmap render(const PdfiumDocument& doc, int page = 0) {
  RenderOptions o;
  o.scale = 1.0f;
  auto bmp = doc.render_page(page, o);
  EXPECT_TRUE(bmp);
  return bmp ? std::move(*bmp) : Bitmap{};
}

bool reddish(const std::uint8_t* bgra) {
  return bgra[2] > 150 && bgra[1] < 100 && bgra[0] < 100;
}

// 쪽 포인트 (x, y) 둘레 ±r 안에 pred 픽셀이 있나
bool has_pixel_near(const Bitmap& bmp, Point p, int r, bool (*pred)(const std::uint8_t*)) {
  for (int y = static_cast<int>(p.y) - r; y <= static_cast<int>(p.y) + r; ++y)
    for (int x = static_cast<int>(p.x) - r; x <= static_cast<int>(p.x) + r; ++x) {
      if (x < 0 || y < 0 || x >= bmp.width || y >= bmp.height) continue;
      if (pred(bmp.row(y) + static_cast<std::size_t>(x) * 4)) return true;
    }
  return false;
}

LineStyle arrow_style() {
  LineStyle s;
  s.end = LineEnding::kOpenArrow;
  return s;
}

std::string body_for(const std::vector<Point>& points, const LineStyle& style, Color color,
                     double width, const Rect& rect) {
  return edit::build_line_appearance({points, rect, style, color, width});
}

Result<std::string> add_line(PdfiumDocument& doc, int page, std::vector<Point> points,
                             LineStyle style, Color color = {255, 0, 0, 255}, double width = 2.0,
                             bool polyline = false) {
  AnnotationSpec spec;
  spec.kind = polyline ? AnnotationKind::kPolyLine : AnnotationKind::kLine;
  spec.line_points = std::move(points);
  spec.line_style = style;
  spec.color = color;
  spec.border_width = width;
  spec.flags = kAnnotFlagPrint;
  spec.author = "나";
  spec.contents = "line";
  spec.rect = edit::line_rect(spec.line_points, width, style);
  spec.appearance = body_for(spec.line_points, style, color, width, spec.rect);
  return doc.add_annotation(page, spec);
}

LineUpdate update_for(const LineState& cur, std::optional<std::vector<Point>> points,
                      std::optional<LineStyle> style, std::optional<Color> color,
                      std::optional<double> width) {
  LineUpdate u;
  u.points = points;
  u.style = style;
  u.color = color;
  u.border_width = width;
  const std::vector<Point>& p = points ? *points : cur.info.points;
  const LineStyle s = style ? *style : static_cast<const LineStyle&>(cur.info);
  const Color c = color.value_or(cur.color);
  const double w = width.value_or(cur.border_width);
  u.rect = edit::line_rect(p, w, s);
  u.appearance = body_for(p, s, c, w, u.rect);
  return u;
}

TEST(LineAnnotation, CreateRoundTripsInfoAndRenders) {
  auto doc = PdfiumDocument::open(testdata("simple.pdf"));
  ASSERT_TRUE(doc);
  const std::vector<Point> pts{{100, 100}, {300, 180}};
  auto id = add_line(*doc, 0, pts, arrow_style());
  ASSERT_TRUE(id) << id.error().message;
  EXPECT_EQ(id->rfind("onpdf-", 0), 0u);
  auto list = doc->annotations(0);
  ASSERT_TRUE(list);
  const AnnotationInfo* a = find_id(*list, *id);
  ASSERT_NE(a, nullptr);
  EXPECT_EQ(a->kind, AnnotationKind::kLine) << "운반체는 /Square 지만 표가 먼저";
  EXPECT_TRUE(a->editable);
  EXPECT_TRUE(a->has_appearance);
  EXPECT_TRUE(a->has_color);
  EXPECT_EQ(a->color, (Color{255, 0, 0, 255}));
  EXPECT_FLOAT_EQ(a->border_width, 2.0f);
  EXPECT_TRUE(a->has_border);
  ASSERT_TRUE(a->line);
  EXPECT_FALSE(a->line->polyline);
  EXPECT_FALSE(a->line->has_leader);
  EXPECT_EQ(a->line->end, LineEnding::kOpenArrow);
  ASSERT_EQ(a->line->points.size(), 2u);
  EXPECT_NEAR(a->line->points[0].x, 100, 0.01);
  EXPECT_NEAR(a->line->points[1].y, 180, 0.01);
  EXPECT_TRUE(annotation_movable(*a));
  auto state = doc->line_info(0, *id);
  ASSERT_TRUE(state);
  EXPECT_EQ(static_cast<const LineStyle&>(state->info), arrow_style());
  EXPECT_DOUBLE_EQ(state->border_width, 2.0);
  // 픽셀: 선 위 세 점 둘레에 빨강, 선에서 먼 곳(상자 안 빈 구석)엔 없음
  const Bitmap bmp = render(*doc);
  EXPECT_TRUE(has_pixel_near(bmp, {100, 100}, 2, reddish));
  EXPECT_TRUE(has_pixel_near(bmp, {200, 140}, 2, reddish));
  EXPECT_TRUE(has_pixel_near(bmp, {295, 178}, 3, reddish)) << "화살표 머리 근처";
  EXPECT_FALSE(has_pixel_near(bmp, {110, 170}, 3, reddish)) << "상자 구석은 비어 있다";
  // 옛 setter 는 선에 쓰지 않는다
  EXPECT_EQ(doc->set_annotation_color(0, *id, {0, 0, 255, 255}).error().code,
            ErrorCode::kUnsupported);
  EXPECT_EQ(doc->set_annotation_border_width(0, *id, 3).error().code, ErrorCode::kUnsupported);
  EXPECT_EQ(doc->move_annotation(0, *id, {10, 10}, "x").error().code, ErrorCode::kUnsupported);
  // 점·AP 가 빠진 스펙은 거절
  AnnotationSpec bad;
  bad.kind = AnnotationKind::kLine;
  bad.line_points = pts;
  EXPECT_FALSE(doc->add_annotation(0, bad));
  bad.appearance = "0 0 m 1 1 l S";
  EXPECT_FALSE(doc->add_annotation(0, bad)) << "rect 없음";
  // 폴리라인
  auto poly = add_line(*doc, 0, {{350, 100}, {400, 150}, {450, 100}}, {}, {0, 128, 0, 255}, 1.0,
                       true);
  ASSERT_TRUE(poly) << poly.error().message;
  const auto now = *doc->annotations(0);
  const AnnotationInfo* p = find_id(now, *poly);
  ASSERT_NE(p, nullptr);
  EXPECT_EQ(p->kind, AnnotationKind::kPolyLine);
  ASSERT_TRUE(p->line);
  EXPECT_TRUE(p->line->polyline);
  EXPECT_EQ(p->line->points.size(), 3u);
}

TEST(LineAnnotation, SetLineMovesEndpointsRestylesAndKeepsNm) {
  auto doc = PdfiumDocument::open(testdata("simple.pdf"));
  ASSERT_TRUE(doc);
  auto id = add_line(*doc, 0, {{100, 100}, {300, 100}}, arrow_style());
  ASSERT_TRUE(id);
  auto cur = doc->line_info(0, *id);
  ASSERT_TRUE(cur);
  // 끝점만
  auto nm = doc->set_line(0, *id, update_for(*cur, std::vector<Point>{{100, 100}, {300, 200}},
                                             {}, {}, {}));
  ASSERT_TRUE(nm) << nm.error().message;
  EXPECT_EQ(*nm, *id);
  auto after = doc->line_info(0, *id);
  ASSERT_TRUE(after);
  EXPECT_NEAR(after->info.points[1].y, 200, 0.01);
  EXPECT_EQ(static_cast<const LineStyle&>(after->info), arrow_style()) << "스타일 그대로";
  {
    const auto list = *doc->annotations(0);
    const AnnotationInfo* a = find_id(list, *id);
    ASSERT_NE(a, nullptr);
    const Rect expect = edit::line_rect(after->info.points, 2.0, arrow_style());
    EXPECT_NEAR(a->rect.x, expect.x, 0.05);
    EXPECT_NEAR(a->rect.bottom(), expect.bottom(), 0.05) << "/Rect 는 새 상자";
  }
  const Bitmap moved = render(*doc);
  EXPECT_TRUE(has_pixel_near(moved, {200, 150}, 2, reddish));
  EXPECT_FALSE(has_pixel_near(moved, {200, 100}, 2, reddish)) << "옛 자리는 빈다";
  // 스타일·색·굵기: 점선·닫힌 화살표·파랑·4pt
  LineStyle thick;
  thick.start = LineEnding::kCircle;
  thick.end = LineEnding::kClosedArrow;
  thick.dash = {6, 3};
  ASSERT_TRUE(doc->set_line(0, *id, update_for(*after, {}, thick, Color{0, 0, 255, 128}, 4.0)));
  auto styled = doc->line_info(0, *id);
  ASSERT_TRUE(styled);
  EXPECT_EQ(static_cast<const LineStyle&>(styled->info), thick);
  EXPECT_EQ(styled->color, (Color{0, 0, 255, 128}));
  EXPECT_DOUBLE_EQ(styled->border_width, 4.0);
  const auto list = *doc->annotations(0);
  const AnnotationInfo* a = find_id(list, *id);
  ASSERT_NE(a, nullptr);
  EXPECT_NEAR(a->opacity, 128.0f / 255.0f, 0.01);
  EXPECT_FLOAT_EQ(a->border_width, 4.0f);
  // 반투명 파랑: 흰 종이 위 (127,127,255) 근처
  const Bitmap bmp = render(*doc);
  EXPECT_GT(onpdf::test::count_pixels_near(bmp, 127, 127, 255, 10), 50);
  // AP 없는 update 는 거절, 폭 0 거절
  LineUpdate empty;
  empty.rect = a->rect;
  EXPECT_FALSE(doc->set_line(0, *id, empty));
  auto zero = update_for(*styled, {}, {}, {}, 0.0);
  EXPECT_FALSE(doc->set_line(0, *id, zero));
  // 선이 아닌 주석에 set_line → 거절
  AnnotationSpec note;
  note.kind = AnnotationKind::kText;
  note.rect = {400, 400, 20, 20};
  auto note_id = doc->add_annotation(0, note);
  ASSERT_TRUE(note_id);
  EXPECT_FALSE(doc->line_info(0, *note_id));
  EXPECT_FALSE(doc->set_line(0, *note_id, update_for(*styled, {}, {}, {}, {})));
}

TEST(LineAnnotation, RemoveRestoreKeepsAppearance) {
  auto doc = PdfiumDocument::open(testdata("simple.pdf"));
  ASSERT_TRUE(doc);
  const std::vector<Point> pts{{100, 100}, {300, 160}};
  auto id = add_line(*doc, 0, pts, arrow_style(), {255, 0, 0, 255}, 3.0);
  ASSERT_TRUE(id);
  const Bitmap before = render(*doc);
  auto snap = doc->snapshot_annotation(0, *id);
  ASSERT_TRUE(snap);
  EXPECT_EQ(snap->kind, AnnotationKind::kLine);
  ASSERT_TRUE(snap->line);
  EXPECT_TRUE(snap->appearance.empty()) << "엔진은 비워 둔다 — Command 가 빌더로 채운다";
  EXPECT_EQ(snap->line->points.size(), 2u);
  EXPECT_EQ(snap->color, (Color{255, 0, 0, 255}));
  EXPECT_FLOAT_EQ(snap->border_width, 3.0f);
  EXPECT_TRUE(doc->annotations(0)->front().has_appearance) << "스냅샷이 AP 를 지우지 않는다";
  ASSERT_TRUE(doc->remove_annotation(0, *id));
  EXPECT_EQ(doc->annotations(0)->size(), 0u);
  EXPECT_FALSE(doc->line_plan().has_value()) << "지운 선은 계획에서 빠진다";
  // appearance 없이 복원 → 거절, 채우면 같은 NM·같은 그림
  EXPECT_FALSE(doc->restore_annotation(0, *snap));
  EXPECT_EQ(doc->annotations(0)->size(), 0u);
  AnnotationSnapshot filled = *snap;
  filled.line_rect = edit::line_rect(pts, 3.0, arrow_style());
  filled.appearance = body_for(pts, arrow_style(), snap->color, 3.0, filled.line_rect);
  ASSERT_TRUE(doc->restore_annotation(0, filled));
  const auto list = *doc->annotations(0);
  const AnnotationInfo* a = find_id(list, *id);
  ASSERT_NE(a, nullptr);
  EXPECT_EQ(a->kind, AnnotationKind::kLine);
  EXPECT_TRUE(a->has_appearance);
  ASSERT_TRUE(a->line);
  EXPECT_NEAR(a->line->points[1].x, 300, 0.01);
  const Bitmap restored = render(*doc);
  const auto d = block_mean_diff(before, restored);
  EXPECT_LT(d.max, 1.0) << "복원 뒤 같은 그림";
  ASSERT_TRUE(doc->line_plan().has_value());
}

TEST(LineAnnotation, SaveRewritesSubtypeAndVerifies) {
  auto doc = PdfiumDocument::open(testdata("simple.pdf"));
  ASSERT_TRUE(doc);
  LineStyle style;
  style.start = LineEnding::kCircle;
  style.end = LineEnding::kClosedArrow;
  style.dash = {4, 2};
  style.interior = Color{255, 255, 0, 255};
  auto id = add_line(*doc, 0, {{100, 100}, {300, 160}}, style, {255, 0, 0, 255}, 2.0);
  ASSERT_TRUE(id);
  auto poly = add_line(*doc, 1, {{50, 50}, {100, 100}, {150, 50}}, {}, {0, 0, 255, 255}, 1.5,
                       true);
  ASSERT_TRUE(poly);
  auto plan = doc->line_plan();
  ASSERT_TRUE(plan);
  EXPECT_EQ(plan->size(), 2u);
  const Bitmap before0 = render(*doc, 0);
  const Bitmap before1 = render(*doc, 1);
  ScopedTempDir dir;
  auto saved = save_document_safely(*doc, dir / "lines.pdf", {});
  ASSERT_TRUE(saved) << saved.error().message;
  EXPECT_TRUE(saved->lines_written);
  EXPECT_FALSE(saved->incremental);
  // 저장본 바이트: /Subtype /Line·/L·/LE·/BS·/IC, /PolyLine·/Vertices, 운반체 흔적(/Border) 없음
  const auto bytes = onpdf::test::read_bytes(dir / "lines.pdf");
  const std::string text(bytes.begin(), bytes.end());
  EXPECT_NE(text.find("/Subtype /Line"), std::string::npos);
  EXPECT_NE(text.find("/Subtype /PolyLine"), std::string::npos);
  EXPECT_NE(text.find("/LE [ /Circle /ClosedArrow ]"), std::string::npos) << text.substr(0, 0);
  EXPECT_NE(text.find("/Vertices"), std::string::npos);
  EXPECT_NE(text.find("/D [ 4 2 ]"), std::string::npos);
  EXPECT_NE(text.find("/IC"), std::string::npos);
  auto check = QpdfTools::check(dir / "lines.pdf");
  ASSERT_TRUE(check) << check.error().message;
  EXPECT_TRUE(check->warnings.empty());
  // 다시 열면 PDFium 도 LINE 으로 보고하고 점·끝 모양·색·굵기가 같다 (스캔 경로)
  auto reopened = PdfiumDocument::open(dir / "lines.pdf");
  ASSERT_TRUE(reopened);
  const auto list = *reopened->annotations(0);
  const AnnotationInfo* a = find_id(list, *id);
  ASSERT_NE(a, nullptr);
  EXPECT_EQ(a->kind, AnnotationKind::kLine);
  EXPECT_TRUE(a->has_appearance);
  ASSERT_TRUE(a->line);
  EXPECT_EQ(static_cast<const LineStyle&>(*a->line), style);
  EXPECT_TRUE(a->line->has_bs);
  EXPECT_NEAR(a->line->points[0].x, 100, 0.02);
  EXPECT_NEAR(a->line->points[1].y, 160, 0.02);
  EXPECT_EQ(a->color, (Color{255, 0, 0, 255}));
  EXPECT_FLOAT_EQ(a->border_width, 2.0f);
  const auto list1 = *reopened->annotations(1);
  const AnnotationInfo* p = find_id(list1, *poly);
  ASSERT_NE(p, nullptr);
  EXPECT_EQ(p->kind, AnnotationKind::kPolyLine);
  ASSERT_TRUE(p->line);
  EXPECT_EQ(p->line->points.size(), 3u);
  EXPECT_FLOAT_EQ(p->border_width, 1.5f);
  // 같은 그림
  const auto d0 = block_mean_diff(before0, render(*reopened, 0));
  EXPECT_LE(d0.mean, 0.5);
  EXPECT_LE(d0.max, 8.0);
  const auto d1 = block_mean_diff(before1, render(*reopened, 1));
  EXPECT_LE(d1.max, 8.0);
  // 편집 없는 재저장은 재작성하지 않는다 (다시 연 문서의 선은 ours 가 아니다)
  EXPECT_FALSE(reopened->line_plan().has_value());
  auto again = save_document_safely(*reopened, dir / "again.pdf", {});
  ASSERT_TRUE(again) << again.error().message;
  EXPECT_FALSE(again->lines_written);
  // 다시 연 선을 고치면 다시 ours → 저장 재작성
  auto cur = reopened->line_info(0, *id);
  ASSERT_TRUE(cur);
  ASSERT_TRUE(reopened->set_line(0, *id, update_for(*cur, {}, {}, Color{0, 128, 0, 255}, {})));
  auto third = save_document_safely(*reopened, dir / "third.pdf", {});
  ASSERT_TRUE(third) << third.error().message;
  EXPECT_TRUE(third->lines_written);
  auto final_doc = PdfiumDocument::open(dir / "third.pdf");
  ASSERT_TRUE(final_doc);
  const auto final_list = *final_doc->annotations(0);
  const AnnotationInfo* f = find_id(final_list, *id);
  ASSERT_NE(f, nullptr);
  EXPECT_EQ(f->color, (Color{0, 128, 0, 255}));
  EXPECT_EQ(f->line->end, LineEnding::kClosedArrow);
}

TEST(LineAnnotation, StaleEntriesArePrunedAndIncrementalIsRefused) {
  auto doc = PdfiumDocument::open(testdata("simple.pdf"));
  ASSERT_TRUE(doc);
  ASSERT_TRUE(add_line(*doc, 1, {{100, 100}, {200, 100}}, arrow_style()));
  ASSERT_TRUE(doc->line_plan().has_value());
  ASSERT_TRUE(doc->delete_pages({1}));
  EXPECT_FALSE(doc->line_plan().has_value()) << "지운 쪽의 선은 계획에서 빠진다";
  auto id = add_line(*doc, 0, {{100, 100}, {200, 100}}, arrow_style());
  ASSERT_TRUE(id);
  ScopedTempDir dir;
  SaveOptions incremental;
  incremental.incremental = true;
  auto refused = save_document_safely(*doc, dir / "inc.pdf", incremental);
  ASSERT_FALSE(refused);
  EXPECT_EQ(refused.error().code, ErrorCode::kUnsupported);
  EXPECT_FALSE(std::filesystem::exists(dir / "inc.pdf"));
}

TEST(LineAnnotation, SignedDocumentRefusesLines) {
  auto doc = PdfiumDocument::open(testdata("signed-dummy.pdf"));
  ASSERT_TRUE(doc);
  ASSERT_GT(doc->signature_count(), 0);
  EXPECT_FALSE(doc->reply_block().empty()) << "앱 게이트: 선도 같은 reply_block 을 본다";
  // 만들 수는 있지만(메모리) 증분 저장이 거절된다 — 앱은 도구를 미리 끈다
  auto id = add_line(*doc, 0, {{100, 100}, {200, 100}}, arrow_style());
  ASSERT_TRUE(id);
  ScopedTempDir dir;
  SaveOptions incremental;
  incremental.incremental = true;
  auto refused = save_document_safely(*doc, dir / "signed.pdf", incremental);
  ASSERT_FALSE(refused);
  EXPECT_EQ(refused.error().code, ErrorCode::kUnsupported);
}

TEST(LineAnnotation, FixtureForeignLines) {
  auto doc = PdfiumDocument::open(testdata("annotation-lines.pdf"));
  ASSERT_TRUE(doc);
  auto list = doc->annotations(0);
  ASSERT_TRUE(list);
  ASSERT_EQ(list->size(), 5u);
  const AnnotationInfo* plain = find_id(*list, "ln-plain");
  ASSERT_NE(plain, nullptr);
  EXPECT_EQ(plain->kind, AnnotationKind::kLine);
  EXPECT_TRUE(plain->editable);
  EXPECT_TRUE(plain->has_appearance);
  ASSERT_TRUE(plain->line);
  EXPECT_EQ(plain->line->start, LineEnding::kNone);
  EXPECT_EQ(plain->line->end, LineEnding::kClosedArrow);
  EXPECT_EQ(plain->line->interior, Color({255, 0, 0, 255}));
  EXPECT_TRUE(plain->line->has_bs);
  EXPECT_FALSE(plain->line->has_leader);
  EXPECT_EQ(plain->color, (Color{255, 0, 0, 255})) << "AP 가 있어도 /C 는 qpdf 스캔으로";
  EXPECT_FLOAT_EQ(plain->border_width, 3.0f) << "/BS /W";
  ASSERT_EQ(plain->line->points.size(), 2u);
  EXPECT_NEAR(plain->line->points[0].x, 72, 0.01);
  EXPECT_NEAR(plain->line->points[0].y, 792 - 650, 0.01) << "쪽 포인트(위 원점)";
  EXPECT_NEAR(plain->line->points[1].y, 792 - 700, 0.01);
  EXPECT_TRUE(annotation_movable(*plain));
  const AnnotationInfo* dash = find_id(*list, "ln-dash");
  ASSERT_NE(dash, nullptr);
  ASSERT_TRUE(dash->line);
  EXPECT_EQ(dash->line->dash, (std::vector<double>{6, 3}));
  EXPECT_EQ(dash->line->start, LineEnding::kCircle);
  EXPECT_EQ(dash->line->end, LineEnding::kSquare);
  EXPECT_EQ(dash->color, (Color{0, 0, 255, 255}));
  EXPECT_FLOAT_EQ(dash->border_width, 2.0f);
  EXPECT_FALSE(dash->line->interior.has_value());
  const AnnotationInfo* leader = find_id(*list, "ln-leader");
  ASSERT_NE(leader, nullptr);
  ASSERT_TRUE(leader->line);
  EXPECT_TRUE(leader->line->has_leader);
  EXPECT_FALSE(annotation_movable(*leader)) << "치수선은 옮기지 않는다";
  EXPECT_EQ(leader->contents, "12.3 cm");
  const AnnotationInfo* poly = find_id(*list, "pl-plain");
  ASSERT_NE(poly, nullptr);
  EXPECT_EQ(poly->kind, AnnotationKind::kPolyLine);
  ASSERT_TRUE(poly->line);
  EXPECT_TRUE(poly->line->polyline);
  ASSERT_EQ(poly->line->points.size(), 4u);
  EXPECT_NEAR(poly->line->points[3].x, 560, 0.01);
  EXPECT_NEAR(poly->color.g, 128, 1);
  const AnnotationInfo* noap = find_id(*list, "ln-noap");
  ASSERT_NE(noap, nullptr);
  EXPECT_FALSE(noap->has_appearance);
  EXPECT_EQ(noap->color, (Color{0, 0, 0, 255}));
  EXPECT_FLOAT_EQ(noap->border_width, 1.0f) << "/Border·/BS 없음 = 1";
  // 편집 없는 저장: AP 없는 선은 그대로(저장 전 AP 생성이 선을 건너뛴다), 재작성 없음
  EXPECT_FALSE(doc->line_plan().has_value());
  ScopedTempDir dir;
  {
    EXPECT_EQ(*doc->ensure_annotation_appearances(), 0);
    auto saved = save_document_safely(*doc, dir / "untouched.pdf", {});
    ASSERT_TRUE(saved) << saved.error().message;
    EXPECT_FALSE(saved->lines_written);
    auto reopened = PdfiumDocument::open(dir / "untouched.pdf");
    ASSERT_TRUE(reopened);
    const auto back = *reopened->annotations(0);
    EXPECT_FALSE(find_id(back, "ln-noap")->has_appearance);
    EXPECT_TRUE(find_id(back, "ln-plain")->has_appearance);
  }
  // 치수선: 끝점·스타일 수정 거절 (kUnsupported "leader"). 삭제·복원은 된다
  auto ld = doc->line_info(0, "ln-leader");
  ASSERT_TRUE(ld);
  auto refused = doc->set_line(0, "ln-leader", update_for(*ld, {}, {}, Color{255, 0, 0, 255}, {}));
  ASSERT_FALSE(refused);
  EXPECT_EQ(refused.error().code, ErrorCode::kUnsupported);
  // AP 없는 검정 선의 색을 바꾸면 우리 AP 가 생기고 저장 재작성 대상이 된다
  auto na = doc->line_info(0, "ln-noap");
  ASSERT_TRUE(na);
  ASSERT_EQ(na->info.points.size(), 2u);
  auto nm = doc->set_line(0, "ln-noap", update_for(*na, {}, {}, Color{255, 0, 0, 255}, 3.0));
  ASSERT_TRUE(nm) << nm.error().message;
  EXPECT_EQ(*nm, "ln-noap");
  {
    const auto now = *doc->annotations(0);
    const AnnotationInfo* a = find_id(now, "ln-noap");
    ASSERT_NE(a, nullptr);
    EXPECT_TRUE(a->has_appearance);
    EXPECT_EQ(a->kind, AnnotationKind::kLine);
    EXPECT_EQ(a->color, (Color{255, 0, 0, 255}));
    EXPECT_TRUE(has_pixel_near(render(*doc), {455, 192}, 3, reddish));
  }
  // 다른 프로그램 화살표의 끝점을 옮긴다 → 우리 AP, 저장하면 /L·/LE 가 다시 써진다
  auto pl = doc->line_info(0, "ln-plain");
  ASSERT_TRUE(pl);
  std::vector<Point> moved = pl->info.points;
  moved[1].y += 60;
  ASSERT_TRUE(doc->set_line(0, "ln-plain", update_for(*pl, moved, {}, {}, {})));
  auto plan = doc->line_plan();
  ASSERT_TRUE(plan);
  EXPECT_EQ(plan->size(), 2u);
  auto saved = save_document_safely(*doc, dir / "edited.pdf", {});
  ASSERT_TRUE(saved) << saved.error().message;
  EXPECT_TRUE(saved->lines_written);
  auto reopened = PdfiumDocument::open(dir / "edited.pdf");
  ASSERT_TRUE(reopened);
  const auto back = *reopened->annotations(0);
  const AnnotationInfo* p2 = find_id(back, "ln-plain");
  ASSERT_NE(p2, nullptr);
  EXPECT_EQ(p2->kind, AnnotationKind::kLine);
  ASSERT_TRUE(p2->line);
  EXPECT_NEAR(p2->line->points[1].y, 792 - 700 + 60, 0.02);
  EXPECT_EQ(p2->line->end, LineEnding::kClosedArrow);
  EXPECT_EQ(p2->line->interior, Color({255, 0, 0, 255}));
  EXPECT_FLOAT_EQ(p2->border_width, 3.0f);
  const AnnotationInfo* n2 = find_id(back, "ln-noap");
  ASSERT_NE(n2, nullptr);
  EXPECT_TRUE(n2->has_appearance);
  EXPECT_EQ(n2->color, (Color{255, 0, 0, 255}));
  EXPECT_FLOAT_EQ(n2->border_width, 3.0f);
  EXPECT_EQ(find_id(back, "ln-dash")->line->dash, (std::vector<double>{6, 3})) << "안 건드린 선";
  EXPECT_TRUE(find_id(back, "ln-leader")->line->has_leader);
  // 저장본 ↔ 메모리 같은 그림
  const auto d = block_mean_diff(render(*doc), render(*reopened));
  EXPECT_LE(d.mean, 0.5);
  EXPECT_LE(d.max, 8.0);
}

TEST(LineAnnotation, EncryptedDocumentKeepsLines) {
  auto doc = PdfiumDocument::open(testdata("encrypted-aes256.pdf"), "owner");
  if (!doc) doc = PdfiumDocument::open(testdata("encrypted-aes256.pdf"), "user");
  ASSERT_TRUE(doc);
  auto id = add_line(*doc, 0, {{100, 100}, {300, 100}}, arrow_style());
  ASSERT_TRUE(id);
  ScopedTempDir dir;
  auto saved = save_document_safely(*doc, dir / "enc.pdf", {});
  ASSERT_TRUE(saved) << saved.error().message;
  EXPECT_TRUE(saved->lines_written);
  auto reopened = PdfiumDocument::open(dir / "enc.pdf", doc->password());
  ASSERT_TRUE(reopened);
  const auto list = *reopened->annotations(0);
  const AnnotationInfo* a = find_id(list, *id);
  ASSERT_NE(a, nullptr);
  EXPECT_EQ(a->kind, AnnotationKind::kLine);
  ASSERT_TRUE(a->line);
  EXPECT_EQ(a->line->end, LineEnding::kOpenArrow);
  EXPECT_TRUE(a->has_appearance);
}

TEST(LineAnnotation, RewriteRejectsUnknownNames) {
  ScopedTempDir dir;
  RewriteOptions options;
  LinePlanEntry entry;
  entry.page = 0;
  entry.nm = "nope";
  entry.points = {72, 650, 300, 700};
  options.lines = std::vector<LinePlanEntry>{entry};
  auto missing = QpdfTools::rewrite(testdata("annotation-lines.pdf"), dir / "a.pdf", "", options);
  ASSERT_FALSE(missing);
  EXPECT_EQ(missing.error().code, ErrorCode::kJobFailed);
  entry.nm = "ln-plain";
  entry.page = 3;
  options.lines = std::vector<LinePlanEntry>{entry};
  EXPECT_FALSE(QpdfTools::rewrite(testdata("annotation-lines.pdf"), dir / "b.pdf", "", options))
      << "쪽 범위 밖";
  entry.page = 0;
  entry.points = {72, 650, 300};  // 홀수 개
  options.lines = std::vector<LinePlanEntry>{entry};
  EXPECT_FALSE(QpdfTools::rewrite(testdata("annotation-lines.pdf"), dir / "c.pdf", "", options));
  // 있는 이름이면 쓴다: ln-noap 를 점선·열린 화살표로
  entry.points = {350, 600, 560, 600};
  entry.nm = "ln-noap";
  entry.le_end = "OpenArrow";
  entry.width = 2.5;
  entry.dash = {3, 3};
  options.lines = std::vector<LinePlanEntry>{entry};
  auto ok = QpdfTools::rewrite(testdata("annotation-lines.pdf"), dir / "d.pdf", "", options);
  ASSERT_TRUE(ok) << ok.error().message;
  EXPECT_EQ(ok->line_annots, 1);
  auto reopened = PdfiumDocument::open(dir / "d.pdf");
  ASSERT_TRUE(reopened);
  const auto list = *reopened->annotations(0);
  const AnnotationInfo* a = find_id(list, "ln-noap");
  ASSERT_NE(a, nullptr);
  ASSERT_TRUE(a->line);
  EXPECT_EQ(a->line->end, LineEnding::kOpenArrow);
  EXPECT_EQ(a->line->dash, (std::vector<double>{3, 3}));
  EXPECT_FLOAT_EQ(a->border_width, 2.5f);
}

}  // namespace
}  // namespace onpdf::engine
