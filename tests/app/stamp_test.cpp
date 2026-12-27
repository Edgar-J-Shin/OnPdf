// 도장 주석 (#392): 주석 탭의 도장 ▾ 버튼(프리셋·이미지·최근), 끌어 찍기(클릭 = 기본 높이 40pt),
// 찍은 뒤 선택 도구 + 새 도장 선택, 회전 메뉴 → SetStampCommand(취소), 비율 고정 모서리 핸들,
// 이미지 도장(파일 → 쪽 폭 25%, 최근 목록), 다른 프로그램 도장(이동·삭제는 되고 회전은 꺼짐),
// 서명 문서에서 우리 텍스트 도장 만들기(증분 저장 — 게이트 없음)
#include "onpdf/core/engine/pdfium_worker.h"
#include "onpdf/core/platform/path.h"
#include "onpdf/edit/font_catalog.h"
#include "onpdf/edit/stamp_appearance.h"

#include "../test_support.h"
#include "dialog_helpers.h"
#include "document_view.h"
#include "edit_controller.h"
#include "main_window.h"
#include "properties_panel.h"
#include "settings.h"
#include "tool_strip.h"
#include "ui_dispatcher.h"
#include <QAbstractButton>
#include <QApplication>
#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QKeyEvent>
#include <QLabel>
#include <QMenu>
#include <QMessageBox>
#include <QMouseEvent>
#include <QPainter>
#include <cmath>
#include <filesystem>
#include <gtest/gtest.h>

namespace onpdf::app {
namespace {

using onpdf::test::pump_events;
using onpdf::test::ScopedTempDir;
using onpdf::test::spin_until;
using onpdf::test::testdata;
using onpdf::test::when_dialog;

class StampTest : public ::testing::Test {
 protected:
  StampTest() : worker_(options()), window_(worker_, dispatcher_) {
    window_.resize(1000, 900);
    window_.show();
    window_.set_font_catalog(std::make_shared<const edit::FontCatalog>(
        edit::FontCatalog::from_entries({})));  // 시스템 글꼴 배제 (결정적)
    // 텍스트 도장의 AP 글리프는 번들 글꼴에서 — 테스트는 저장소 서브셋(한국어 라벨 "승인" 은 없어
    // 규격 영어 라벨 "APPROVED" 로 내려간다)
    EXPECT_TRUE(window_.set_text_font(
        QString::fromStdString(onpdf::path_to_utf8(testdata("fonts") / "NotoSansKR-subset.ttf"))));
  }
  static engine::PdfiumWorker::Options options() {
    engine::PdfiumWorker::Options o;
    o.use_system_fonts = false;
    return o;
  }
  DocumentView* view() { return window_.document_view(); }
  void open_copy(const char* name) {
    const auto copy = dir_ / name;
    std::filesystem::copy_file(testdata(name), copy);
    const QString file = QString::fromStdString(onpdf::path_to_utf8(copy.filename()));
    window_.open_file(QString::fromStdString(onpdf::path_to_utf8(copy)));
    ASSERT_TRUE(
        spin_until([&] { return window_.windowTitle().contains(file) && view()->has_document(); }));
  }
  bool idle() { return !window_.edit_controller()->busy() && !window_.saving(); }
  bool wait_annotations(int page, std::size_t n) {
    return spin_until([&] {
      return idle() && view()->annotations(page) != nullptr &&
             view()->annotations(page)->size() == n;
    });
  }
  std::optional<engine::AnnotationInfo> annot_with_id(const std::string& id, int page = 0) {
    const auto* list = view()->annotations(page);
    if (list == nullptr) return std::nullopt;
    for (const auto& a : *list)
      if (a.id == id) return a;
    return std::nullopt;
  }
  std::optional<engine::AnnotationInfo> last_stamp(int page = 0) {
    const auto* list = view()->annotations(page);
    if (list == nullptr) return std::nullopt;
    std::optional<engine::AnnotationInfo> found;
    for (const auto& a : *list)
      if (a.stamp) found = a;
    return found;
  }
  void send_mouse(QEvent::Type type, QPointF pos, Qt::MouseButton button,
                  Qt::MouseButtons buttons, Qt::KeyboardModifiers modifiers = Qt::NoModifier) {
    QMouseEvent ev(type, pos, view()->viewport()->mapToGlobal(pos.toPoint()), button, buttons,
                   modifiers);
    QApplication::sendEvent(view()->viewport(), &ev);
  }
  void drag(QPointF from, QPointF to) {
    send_mouse(QEvent::MouseButtonPress, from, Qt::LeftButton, Qt::LeftButton);
    send_mouse(QEvent::MouseMove, (from + to) / 2, Qt::NoButton, Qt::LeftButton);
    send_mouse(QEvent::MouseMove, to, Qt::NoButton, Qt::LeftButton);
    send_mouse(QEvent::MouseButtonRelease, to, Qt::LeftButton, Qt::NoButton);
  }
  void click(QPointF at) {
    send_mouse(QEvent::MouseButtonPress, at, Qt::LeftButton, Qt::LeftButton);
    send_mouse(QEvent::MouseButtonRelease, at, Qt::LeftButton, Qt::NoButton);
  }
  QPointF vp(int page, onpdf::Point pt) { return view()->page_point_to_viewport(page, pt); }
  QPointF center_of(int page, const onpdf::Rect& r) {
    return vp(page, {r.x + r.w / 2, r.y + r.h / 2});
  }
  void use_tool(AnnotationTool tool) { window_.tool_action(tool)->trigger(); }
  QAction* menu_action(const char* name) {
    QAction* a = window_.findChild<QAction*>(QLatin1String(name));
    EXPECT_NE(a, nullptr) << name;
    return a;
  }
  // 프리셋을 고르고(도장 도구가 켜진다) 쪽 위를 끌어 텍스트 도장을 찍는다
  std::optional<engine::AnnotationInfo> make_text_stamp(const char* preset, onpdf::Point from,
                                                        onpdf::Point to, std::size_t expected) {
    window_.set_work_tab(WorkTab::kAnnotate);
    menu_action(preset)->trigger();
    if (view()->tool() != AnnotationTool::kStamp) return std::nullopt;
    drag(vp(0, from), vp(0, to));
    if (!wait_annotations(0, expected)) return std::nullopt;
    return last_stamp();
  }
  bool wait_selected(const std::string& id) {
    return spin_until([&] {
      const auto s = view()->selected_annotation();
      return idle() && s && s->id == id;
    });
  }
  std::filesystem::path write_png(const char* name, int w, int h) {
    QImage img(w, h, QImage::Format_ARGB32);
    img.fill(Qt::transparent);
    QPainter p(&img);
    p.fillRect(0, 0, w / 2, h, Qt::red);
    p.fillRect(w / 2, 0, w - w / 2, h, QColor(0, 0, 255, 128));
    p.end();
    const auto path = dir_ / name;
    EXPECT_TRUE(img.save(QString::fromStdString(onpdf::path_to_utf8(path))));
    return path;
  }
  QLabel* stamp_label() { return window_.findChild<QLabel*>(QStringLiteral("properties_stamp")); }

  ScopedTempDir dir_;
  UiDispatcher dispatcher_;
  engine::PdfiumWorker worker_;
  MainWindow window_;
};

constexpr onpdf::Point kFrom{100, 200};
constexpr onpdf::Point kTo{300, 260};

TEST_F(StampTest, StripButtonOpensTheStampMenuAndPresetsAreListed) {
  open_copy("simple.pdf");
  EXPECT_TRUE(window_.stamp_allowed());
  EXPECT_TRUE(window_.tool_action(AnnotationTool::kStamp)->isEnabled());
  window_.set_work_tab(WorkTab::kAnnotate);
  ToolStrip* strip = window_.tool_strip();
  ASSERT_NE(strip, nullptr);
  auto* button = strip->tool_button(AnnotationTool::kStamp);
  ASSERT_NE(button, nullptr);
  EXPECT_EQ(button->objectName(), QStringLiteral("stamp_button"));
  EXPECT_EQ(button->menu(), window_.stamp_menu()) << "버튼 ▾ 가 도장 메뉴를 연다";
  for (const char* name : {"stamp_preset_approved", "stamp_preset_draft",
                           "stamp_preset_confidential", "stamp_preset_reviewed",
                           "stamp_preset_final", "stamp_image_pick", "stamp_with_author"}) {
    SCOPED_TRACE(name);
    QAction* a = menu_action(name);
    ASSERT_NE(a, nullptr);
    EXPECT_TRUE(a->isEnabled());
  }
  EXPECT_TRUE(menu_action("stamp_preset_approved")->isChecked()) << "기본 프리셋";
  EXPECT_EQ(window_.stamp_preset_key(), "approved");
  EXPECT_FALSE(menu_action("stamp_rotate")->isEnabled()) << "고른 도장이 없으면 회전 ▸ 꺼짐";
  menu_action("stamp_preset_draft")->trigger();
  EXPECT_EQ(view()->tool(), AnnotationTool::kStamp) << "프리셋을 고르면 도장 도구";
  EXPECT_TRUE(button->isChecked());
  EXPECT_EQ(window_.stamp_preset_key(), "draft");
  EXPECT_TRUE(menu_action("stamp_preset_draft")->isChecked());
  EXPECT_FALSE(menu_action("stamp_preset_approved")->isChecked());
}

TEST_F(StampTest, DragPlacesATextStampAndSelectsIt) {
  open_copy("simple.pdf");
  ASSERT_TRUE(wait_annotations(0, 0));
  const auto stamp = make_text_stamp("stamp_preset_draft", kFrom, kTo, 1);
  ASSERT_TRUE(stamp.has_value());
  ASSERT_TRUE(stamp->stamp.has_value());
  EXPECT_EQ(stamp->kind, engine::AnnotationKind::kStamp);
  EXPECT_EQ(stamp->stamp->kind, engine::StampKind::kText);
  EXPECT_TRUE(stamp->stamp->ours);
  EXPECT_TRUE(stamp->stamp->has_appearance);
  EXPECT_EQ(stamp->stamp->name, "Draft") << "규격 /Name";
  EXPECT_DOUBLE_EQ(stamp->stamp->angle, 0.0);
  EXPECT_EQ(stamp->stamp->opacity, window_.stamp_alpha());
  EXPECT_NEAR(stamp->rect.h, kTo.y - kFrom.y, 0.5) << "높이 = 끈 사각형";
  EXPECT_NEAR(stamp->rect.x, kFrom.x, 0.5);
  EXPECT_NEAR(stamp->rect.y, kFrom.y, 0.5);
  ASSERT_TRUE(stamp->stamp->text.has_value());
  EXPECT_EQ(stamp->stamp->text->label, "DRAFT") << "서브셋 글꼴에 한글 라벨이 없어 영어 라벨";
  EXPECT_FALSE(stamp->stamp->text->subtitle.empty()) << "작성자·날짜 줄 (기본 켬)";
  EXPECT_GT(stamp->rect.w, stamp->rect.h) << "자연 폭";
  EXPECT_EQ(view()->tool(), AnnotationTool::kSelect) << "찍은 뒤 선택 도구";
  EXPECT_TRUE(wait_selected(stamp->id)) << "새 도장이 골라진다";
  EXPECT_TRUE(window_.undo_action()->text().contains(QStringLiteral("도장 추가")));
  EXPECT_TRUE(menu_action("stamp_rotate")->isEnabled());
  // 속성 패널(편집 탭 오른쪽 자리)의 도장 줄: 이름 · 각도 · 불투명도
  window_.set_work_tab(WorkTab::kEdit);
  ASSERT_TRUE(wait_selected(stamp->id));
  pump_events(300);  // 속성 패널은 120ms 뒤에 갱신된다
  QLabel* label = stamp_label();
  ASSERT_NE(label, nullptr);
  EXPECT_FALSE(label->isHidden());
  EXPECT_TRUE(label->text().contains(QStringLiteral("Draft"))) << label->text().toStdString();
  EXPECT_TRUE(label->text().contains(QStringLiteral("0°")));
  EXPECT_TRUE(label->text().contains(QStringLiteral("100%")));
  // 취소 = 도장 삭제
  ASSERT_TRUE(window_.edit_controller()->undo());
  ASSERT_TRUE(wait_annotations(0, 0));
}

TEST_F(StampTest, ClickUsesTheDefaultHeight) {
  open_copy("simple.pdf");
  ASSERT_TRUE(wait_annotations(0, 0));
  window_.set_work_tab(WorkTab::kAnnotate);
  menu_action("stamp_preset_approved")->trigger();
  ASSERT_EQ(view()->tool(), AnnotationTool::kStamp);
  click(vp(0, {120, 300}));
  ASSERT_TRUE(wait_annotations(0, 1));
  const auto stamp = last_stamp();
  ASSERT_TRUE(stamp.has_value() && stamp->stamp.has_value());
  EXPECT_NEAR(stamp->rect.h, edit::kStampDefaultHeightPt, 0.5);
  EXPECT_NEAR(stamp->stamp->base_height, edit::kStampDefaultHeightPt, 0.5);
  EXPECT_NEAR(stamp->rect.x, 120.0, 0.5) << "누른 자리가 왼쪽 위";
  EXPECT_NEAR(stamp->rect.y, 300.0, 0.5);
  EXPECT_EQ(stamp->stamp->name, "Approved");
}

TEST_F(StampTest, RotateMenuRewritesTheStampAndUndoRestoresIt) {
  open_copy("simple.pdf");
  ASSERT_TRUE(wait_annotations(0, 0));
  const auto stamp = make_text_stamp("stamp_preset_final", kFrom, kTo, 1);
  ASSERT_TRUE(stamp.has_value() && stamp->stamp.has_value());
  ASSERT_TRUE(wait_selected(stamp->id));
  ASSERT_TRUE(menu_action("stamp_rotate")->isEnabled());
  menu_action("stamp_rotate_left15")->trigger();
  ASSERT_TRUE(spin_until([&] {
    const auto s = annot_with_id(stamp->id);
    return idle() && s && s->stamp && std::abs(s->stamp->angle - 15.0) < 1e-6;
  }));
  const auto rotated = annot_with_id(stamp->id);
  ASSERT_TRUE(rotated.has_value());
  EXPECT_GT(rotated->rect.h, stamp->rect.h + 5.0) << "회전 경계가 커진다";
  EXPECT_NEAR(rotated->stamp->base_width, stamp->stamp->base_width, 0.01) << "회전 전 크기 불변";
  EXPECT_NEAR(rotated->stamp->base_height, stamp->stamp->base_height, 0.01);
  const double cx0 = stamp->rect.x + stamp->rect.w / 2, cy0 = stamp->rect.y + stamp->rect.h / 2;
  EXPECT_NEAR(rotated->rect.x + rotated->rect.w / 2, cx0, 0.5) << "가운데 기준 회전";
  EXPECT_NEAR(rotated->rect.y + rotated->rect.h / 2, cy0, 0.5);
  EXPECT_TRUE(window_.undo_action()->text().contains(QStringLiteral("도장 회전")));
  EXPECT_TRUE(wait_selected(stamp->id)) << "편집 뒤 같은 도장 유지";
  // 오른쪽 90° 는 합쳐진다 (merge_with) — 한 단계 더 취소하면 0°
  menu_action("stamp_rotate_right90")->trigger();
  ASSERT_TRUE(spin_until([&] {
    const auto s = annot_with_id(stamp->id);
    return idle() && s && s->stamp && std::abs(s->stamp->angle + 75.0) < 1e-6;
  }));
  ASSERT_TRUE(window_.edit_controller()->undo());
  ASSERT_TRUE(spin_until([&] {
    const auto s = annot_with_id(stamp->id);
    return idle() && s && s->stamp && std::abs(s->stamp->angle) < 1e-6;
  }));
  const auto back = annot_with_id(stamp->id);
  ASSERT_TRUE(back.has_value());
  EXPECT_NEAR(back->rect.w, stamp->rect.w, 0.5);
  EXPECT_NEAR(back->rect.h, stamp->rect.h, 0.5);
  // 리셋 메뉴는 이미 0° 면 아무것도 하지 않는다 (Command 없음)
  menu_action("stamp_rotate_reset")->trigger();
  pump_events(200);
  EXPECT_TRUE(idle());
  EXPECT_TRUE(window_.undo_action()->text().contains(QStringLiteral("도장 추가")));
}

TEST_F(StampTest, CornerHandleResizesKeepingTheAspectRatio) {
  open_copy("simple.pdf");
  ASSERT_TRUE(wait_annotations(0, 0));
  const auto stamp = make_text_stamp("stamp_preset_approved", kFrom, kTo, 1);
  ASSERT_TRUE(stamp.has_value() && stamp->stamp.has_value());
  ASSERT_TRUE(wait_selected(stamp->id));
  pump_events(600);  // 연속 클릭 판정을 피한다
  const QPointF corner = vp(0, {stamp->rect.right(), stamp->rect.bottom()});
  send_mouse(QEvent::MouseMove, corner, Qt::NoButton, Qt::NoButton);
  EXPECT_EQ(view()->viewport()->cursor().shape(), Qt::SizeFDiagCursor);
  drag(corner, corner + QPointF(80, 10));
  ASSERT_TRUE(spin_until([&] {
    const auto s = annot_with_id(stamp->id);
    return idle() && s && s->rect.w > stamp->rect.w + 20.0;
  }));
  const auto grown = annot_with_id(stamp->id);
  ASSERT_TRUE(grown.has_value() && grown->stamp.has_value());
  EXPECT_NEAR(grown->rect.x, stamp->rect.x, 1.0) << "반대 모서리 고정";
  EXPECT_NEAR(grown->rect.y, stamp->rect.y, 1.0);
  const double aspect0 = stamp->rect.h / stamp->rect.w;
  EXPECT_NEAR(grown->rect.h / grown->rect.w, aspect0, aspect0 * 0.02) << "비율 고정";
  EXPECT_NEAR(grown->stamp->base_width, grown->rect.w, 0.5) << "0° 면 경계 = 회전 전 크기";
  EXPECT_TRUE(window_.undo_action()->text().contains(QStringLiteral("주석 크기 변경")));
  ASSERT_TRUE(window_.edit_controller()->undo());
  ASSERT_TRUE(spin_until([&] {
    const auto s = annot_with_id(stamp->id);
    return idle() && s && std::abs(s->rect.w - stamp->rect.w) < 0.5;
  }));
}

TEST_F(StampTest, OpacityAndColorApplyToTheSelectedTextStamp) {
  open_copy("simple.pdf");
  ASSERT_TRUE(wait_annotations(0, 0));
  const auto stamp = make_text_stamp("stamp_preset_reviewed", kFrom, kTo, 1);
  ASSERT_TRUE(stamp.has_value() && stamp->stamp.has_value());
  ASSERT_TRUE(wait_selected(stamp->id));
  window_.set_annotation_opacity(128);
  ASSERT_TRUE(spin_until([&] {
    const auto s = annot_with_id(stamp->id);
    return idle() && s && s->stamp && s->stamp->opacity == 128;
  }));
  EXPECT_TRUE(window_.undo_action()->text().contains(QStringLiteral("도장 모양 변경")));
  window_.set_annotation_color({255, 0, 0, 255});
  ASSERT_TRUE(spin_until([&] {
    const auto s = annot_with_id(stamp->id);
    return idle() && s && s->stamp && s->stamp->text && s->stamp->text->color.r == 255 &&
           s->stamp->text->color.g == 0;
  }));
  const auto restyled = annot_with_id(stamp->id);
  ASSERT_TRUE(restyled.has_value());
  EXPECT_EQ(restyled->stamp->opacity, 128) << "색을 바꿔도 불투명도 유지";
  EXPECT_EQ(window_.stamp_alpha(), 255) << "선택이 있으면 기본값은 그대로";
  // 선택 없이 도장 도구에서 고른 불투명도는 새 도장의 기본값 (설정에 저장)
  view()->clear_selection();
  window_.set_work_tab(WorkTab::kAnnotate);
  menu_action("stamp_preset_approved")->trigger();
  ASSERT_EQ(view()->tool(), AnnotationTool::kStamp);
  window_.set_annotation_opacity(191);
  EXPECT_EQ(window_.stamp_alpha(), 191);
  EXPECT_EQ(Settings().stamp_opacity_percent(), 75);
  click(vp(0, {120, 400}));
  ASSERT_TRUE(wait_annotations(0, 2));
  const auto second = last_stamp();
  ASSERT_TRUE(second.has_value() && second->stamp.has_value());
  EXPECT_EQ(second->stamp->opacity, 191);
}

TEST_F(StampTest, ImageFileBecomesAStampAndJoinsTheRecentList) {
  open_copy("simple.pdf");
  ASSERT_TRUE(wait_annotations(0, 0));
  const auto png = write_png("logo.png", 80, 40);
  // Settings 가 QFileInfo::absoluteFilePath() 꼴('/' 구분자)로 저장하므로 비교 기준도 같은 꼴 (Windows)
  const QString path =
      QFileInfo(QString::fromStdString(onpdf::path_to_utf8(png))).absoluteFilePath();
  ASSERT_TRUE(window_.add_stamp_image_file(path, 0, {100, 100, 0, 0}));
  ASSERT_TRUE(wait_annotations(0, 1));
  const auto stamp = last_stamp();
  ASSERT_TRUE(stamp.has_value() && stamp->stamp.has_value());
  EXPECT_EQ(stamp->stamp->kind, engine::StampKind::kImage);
  EXPECT_TRUE(stamp->stamp->ours);
  EXPECT_TRUE(stamp->stamp->has_source);
  EXPECT_EQ(stamp->stamp->image_width_px, 80);
  EXPECT_EQ(stamp->stamp->image_height_px, 40);
  const double page_w = window_.session().handle().info().page_sizes[0].width;  // 612
  EXPECT_NEAR(stamp->rect.w, page_w * 0.25, 0.5) << "클릭 = 쪽 폭 25%";
  EXPECT_NEAR(stamp->rect.h, stamp->rect.w / 2.0, 0.5) << "이미지 비율";
  EXPECT_EQ(stamp->contents, "logo.png");
  EXPECT_TRUE(wait_selected(stamp->id));
  EXPECT_TRUE(menu_action("stamp_rotate")->isEnabled()) << "소스가 있으면 회전 가능";
  QAction* recent = menu_action("stamp_recent_0");
  ASSERT_NE(recent, nullptr);
  EXPECT_EQ(recent->text(), QStringLiteral("logo.png"));
  EXPECT_TRUE(recent->isChecked());
  EXPECT_EQ(Settings().stamp_recent_images(), QStringList{path});
  {  // 최근 목록은 8개까지이고 없어진 파일은 자리를 차지하지 않는다 (리뷰)
    Settings settings;
    const QString gone =
        QFileInfo(QString::fromStdString(onpdf::path_to_utf8(write_png("gone.png", 4, 4))))
            .absoluteFilePath();
    settings.add_stamp_recent_image(gone);
    ASSERT_TRUE(QFile::remove(gone));
    for (int i = 0; i < 7; ++i) {
      const auto extra = write_png(("extra" + std::to_string(i) + ".png").c_str(), 4, 4);
      settings.add_stamp_recent_image(QString::fromStdString(onpdf::path_to_utf8(extra)));
    }
    const QStringList list = settings.stamp_recent_images();
    EXPECT_EQ(list.size(), 8);
    EXPECT_FALSE(list.contains(gone));
    EXPECT_TRUE(list.contains(path)) << "없어진 파일이 자리를 차지했다면 밀려났을 것";
    settings.remove_stamp_recent_image(path);
    EXPECT_FALSE(settings.stamp_recent_images().contains(path));
    settings.add_stamp_recent_image(path);
  }
  // 끌어 찍기: 끈 사각형 안에 비율 맞춤
  window_.set_work_tab(WorkTab::kAnnotate);
  recent->trigger();
  ASSERT_EQ(view()->tool(), AnnotationTool::kStamp);
  drag(vp(0, {100, 400}), vp(0, {200, 500}));
  ASSERT_TRUE(wait_annotations(0, 2));
  const auto second = last_stamp();
  ASSERT_TRUE(second.has_value() && second->stamp.has_value());
  EXPECT_NEAR(second->rect.w, 100.0, 0.5);
  EXPECT_NEAR(second->rect.h, 50.0, 0.5);
  // 색 바꾸기는 이미지 도장에 뜻이 없다 — Command 없음
  ASSERT_TRUE(wait_selected(second->id));
  window_.set_annotation_color({255, 0, 0, 255});
  pump_events(200);
  EXPECT_TRUE(window_.undo_action()->text().contains(QStringLiteral("도장 추가")));
  // 회전은 소스로 다시 그린다
  menu_action("stamp_rotate_right90")->trigger();
  ASSERT_TRUE(spin_until([&] {
    const auto s = annot_with_id(second->id);
    return idle() && s && s->stamp && std::abs(s->stamp->angle + 90.0) < 1e-6;
  }));
  const auto turned = annot_with_id(second->id);
  ASSERT_TRUE(turned.has_value());
  EXPECT_NEAR(turned->rect.w, 50.0, 0.5) << "90° 면 경계의 가로·세로가 바뀐다";
  EXPECT_NEAR(turned->rect.h, 100.0, 0.5);
}

TEST_F(StampTest, ForeignStampsMoveAndDeleteButDoNotRotate) {
  open_copy("annotation-stamps.pdf");
  ASSERT_TRUE(wait_annotations(0, 3));
  const auto image = annot_with_id("st-image");
  ASSERT_TRUE(image.has_value() && image->stamp.has_value());
  EXPECT_FALSE(image->stamp->ours);
  EXPECT_TRUE(image->stamp->has_appearance);
  EXPECT_EQ(image->stamp->name, "Approved");
  EXPECT_TRUE(image->editable);
  EXPECT_TRUE(engine::annotation_movable(*image));
  const auto name_only = annot_with_id("st-name-only");
  ASSERT_TRUE(name_only.has_value() && name_only->stamp.has_value());
  EXPECT_FALSE(name_only->stamp->has_appearance);
  EXPECT_FALSE(name_only->editable) << "AP 없는 도장은 고를 수 없다";
  EXPECT_FALSE(engine::annotation_movable(*name_only));
  // 선택 → 회전 ▸ 꺼짐, 속성 줄에 이름
  use_tool(AnnotationTool::kSelect);
  click(center_of(0, image->rect));
  ASSERT_TRUE(wait_selected(image->id));
  EXPECT_FALSE(menu_action("stamp_rotate")->isEnabled());
  EXPECT_FALSE(menu_action("stamp_rotate")->statusTip().isEmpty()) << "이유";
  window_.set_work_tab(WorkTab::kEdit);
  ASSERT_TRUE(wait_selected(image->id));
  pump_events(300);  // 속성 패널은 120ms 뒤에 갱신된다
  QLabel* label = stamp_label();
  ASSERT_NE(label, nullptr);
  EXPECT_FALSE(label->isHidden());
  EXPECT_TRUE(label->text().contains(QStringLiteral("Approved"))) << label->text().toStdString();
  use_tool(AnnotationTool::kSelect);
  menu_action("stamp_rotate_left15")->trigger();  // 꺼진 메뉴의 항목은 아무것도 하지 않는다
  pump_events(200);
  EXPECT_TRUE(idle());
  EXPECT_FALSE(window_.undo_action()->isEnabled());
  // 끌어 옮기기 (/Rect 만)
  pump_events(600);
  const QPointF from = center_of(0, image->rect);
  drag(from, from + QPointF(60, 0));
  ASSERT_TRUE(spin_until([&] {
    const auto s = annot_with_id(image->id);
    return idle() && s && s->rect.x > image->rect.x + 20.0;
  }));
  const auto moved = annot_with_id(image->id);
  ASSERT_TRUE(moved.has_value() && moved->stamp.has_value());
  EXPECT_NEAR(moved->rect.w, image->rect.w, 0.01) << "크기 불변";
  EXPECT_NEAR(moved->rect.h, image->rect.h, 0.01);
  EXPECT_NEAR(moved->rect.y, image->rect.y, 0.5);
  EXPECT_EQ(moved->stamp->name, "Approved");
  EXPECT_FALSE(moved->stamp->ours);
  // 삭제 (취소 = 상태 토큰) → 되살아난다
  ASSERT_TRUE(wait_selected(image->id));
  ASSERT_TRUE(menu_action("delete_annotation")->isEnabled());
  menu_action("delete_annotation")->trigger();
  ASSERT_TRUE(wait_annotations(0, 2));
  EXPECT_FALSE(annot_with_id("st-image").has_value());
  ASSERT_TRUE(window_.edit_controller()->undo());
  ASSERT_TRUE(wait_annotations(0, 3));
  const auto restored = annot_with_id("st-image");
  ASSERT_TRUE(restored.has_value() && restored->stamp.has_value());
  EXPECT_NEAR(restored->rect.x, moved->rect.x, 0.5) << "옮긴 자리 그대로";
  EXPECT_EQ(restored->stamp->name, "Approved");
}

TEST_F(StampTest, SignedDocumentStillTakesOurTextStamp) {
  open_copy("signed-dummy.pdf");
  ASSERT_TRUE(spin_until([&] { return view()->annotations(0) != nullptr; }));
  const std::size_t before = view()->annotations(0)->size();
  EXPECT_TRUE(window_.stamp_allowed()) << "도장은 증분 저장에도 남는다 (/Name 은 최선 노력)";
  bool warned = false;
  when_dialog("signature_warning", [&](QWidget* w) {
    warned = true;
    auto* box = qobject_cast<QMessageBox*>(w);
    for (QAbstractButton* b : box->buttons())
      if (box->buttonRole(b) == QMessageBox::AcceptRole) b->click();
  });
  const auto stamp = make_text_stamp("stamp_preset_confidential", kFrom, kTo, before + 1);
  ASSERT_TRUE(stamp.has_value() && stamp->stamp.has_value());
  EXPECT_TRUE(warned);
  EXPECT_EQ(stamp->stamp->name, "Confidential");
  // 우리 텍스트 도장의 삭제 취소는 스냅샷이라 서명 문서에서도 지울 수 있다
  ASSERT_TRUE(wait_selected(stamp->id));
  EXPECT_TRUE(menu_action("delete_annotation")->isEnabled());
  menu_action("delete_annotation")->trigger();
  ASSERT_TRUE(wait_annotations(0, before));
  ASSERT_TRUE(window_.edit_controller()->undo());
  ASSERT_TRUE(wait_annotations(0, before + 1));
}

}  // namespace
}  // namespace onpdf::app
