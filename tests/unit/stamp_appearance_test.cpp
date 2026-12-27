// 텍스트 도장 외형 본문 빌더 (#392, PDFium 없음): 마크 사전·불투명도·회전 cm·테두리 경로·글리프·
// 자연 폭·프리셋·없는 글자·결정성, 마크 보조 함수(hex·색) 왕복
#include "onpdf/edit/stamp_appearance.h"

#include "../test_support.h"
#include <cmath>
#include <gtest/gtest.h>
#include <numbers>
#include <sstream>
#include <string>
#include <vector>

namespace onpdf::edit {
namespace {

using engine::Color;
using engine::StampTextStyle;
using onpdf::test::testdata;

std::shared_ptr<const FontFace> test_font() {
  static const auto face = [] {
    auto loaded = FontFace::load(testdata("fonts") / "NotoSansKR-subset.ttf");
    EXPECT_TRUE(loaded);
    return loaded ? *loaded : nullptr;
  }();
  return face;
}

StampTextStyle approved() {
  StampTextStyle s;
  s.label = "APPROVED";
  s.subtitle = "Edgar 2026-12-27";
  s.color = {0x2E, 0x7D, 0x32, 255};
  s.name = "Approved";
  return s;
}

int count(const std::string& body, const std::string& needle) {
  int n = 0;
  for (std::size_t pos = body.find(needle); pos != std::string::npos;
       pos = body.find(needle, pos + needle.size()))
    ++n;
  return n;
}

// 경로 연산자(m·l·c)의 좌표 전부
std::vector<std::pair<double, double>> path_points(const std::string& body) {
  std::vector<std::pair<double, double>> out;
  std::istringstream in(body);
  std::string line;
  while (std::getline(in, line)) {
    if (line.empty()) continue;
    const char op = line.back();
    if (op != 'm' && op != 'l' && op != 'c') continue;
    std::istringstream nums(line.substr(0, line.size() - 1));
    std::vector<double> v;
    double d = 0;
    while (nums >> d) v.push_back(d);
    for (std::size_t i = 0; i + 1 < v.size(); i += 2) out.emplace_back(v[i], v[i + 1]);
  }
  return out;
}

// "q a b c d e f cm" 의 여섯 수
std::vector<double> cm_of(const std::string& body) {
  const std::size_t q = body.find("\nq ");
  EXPECT_NE(q, std::string::npos);
  if (q == std::string::npos) return {};
  std::istringstream in(body.substr(q + 3, body.find(" cm", q) - (q + 3)));
  std::vector<double> v;
  double d = 0;
  while (in >> d) v.push_back(d);
  return v;
}

TEST(StampAppearance, PresetsAreCompleteAndLookedUpByKey) {
  const auto& presets = stamp_presets();
  ASSERT_EQ(presets.size(), 5u);
  EXPECT_EQ(presets[0].key, "approved");
  EXPECT_EQ(presets[0].name, "Approved");
  EXPECT_EQ(presets[0].label, "APPROVED");
  EXPECT_EQ(presets[2].key, "confidential");
  EXPECT_EQ(presets[2].color, (Color{0xC6, 0x28, 0x28, 255}));
  ASSERT_NE(stamp_preset("final"), nullptr);
  EXPECT_EQ(stamp_preset("final")->name, "Final");
  EXPECT_EQ(stamp_preset("nope"), nullptr);
  EXPECT_EQ(stamp_safe_name("Ap pro/ved-1"), "Approved1");
  EXPECT_EQ(stamp_safe_name("승인"), "") << "비ASCII 는 버린다";
}

TEST(StampAppearance, MarkHelpersRoundTrip) {
  const std::string hex = engine::stamp_hex_encode("승인 OK");
  for (const char c : hex) EXPECT_TRUE(std::isxdigit(static_cast<unsigned char>(c))) << hex;
  EXPECT_EQ(engine::stamp_hex_decode(hex), "승인 OK");
  EXPECT_EQ(engine::stamp_hex_decode("zz"), "") << "깨진 입력은 빈 글";
  EXPECT_EQ(engine::stamp_color_hex(Color{0x2E, 0x7D, 0x32, 10}), "2E7D32");
  const auto back = engine::stamp_color_from_hex("2E7D32");
  ASSERT_TRUE(back);
  EXPECT_EQ(*back, (Color{0x2E, 0x7D, 0x32, 255}));
  EXPECT_FALSE(engine::stamp_color_from_hex("2E7D3").has_value());
  EXPECT_FALSE(engine::stamp_color_from_hex("GGGGGG").has_value());
  // 회전 경계: 0° 그대로, 90° 는 뒤집힘, 45° 는 (w+h)/√2
  auto [w0, h0] = engine::stamp_rotated_size(100, 40, 0);
  EXPECT_DOUBLE_EQ(w0, 100);
  EXPECT_DOUBLE_EQ(h0, 40);
  auto [w90, h90] = engine::stamp_rotated_size(100, 40, 90);
  EXPECT_NEAR(w90, 40, 1e-9);
  EXPECT_NEAR(h90, 100, 1e-9);
  auto [w45, h45] = engine::stamp_rotated_size(100, 40, 45);
  EXPECT_NEAR(w45, 140 / std::sqrt(2.0), 1e-9);
  EXPECT_NEAR(h45, w45, 1e-9);
  EXPECT_EQ(stamp_bounds(100, 40, 45).first, w45);
}

TEST(StampAppearance, BodyHasMarkRotationBorderAndGlyphs) {
  auto face = test_font();
  ASSERT_NE(face, nullptr);
  auto body = build_text_stamp_appearance(approved(), 160, 40, 15, 128, *face);
  ASSERT_TRUE(body) << body.error().message;
  const std::string& b = *body;
  // 마크 사전이 맨 앞, EMC 가 맨 뒤
  EXPECT_EQ(b.rfind("/OnPdf << /Stamp (text) /Angle 1500 /W 16000 /H 4000 /Alpha 128 "
                    "/Color (2E7D32) /Name (Approved) /Label (",
                    0),
            0u)
      << b.substr(0, 160);
  EXPECT_NE(b.find("/Sub (" + engine::stamp_hex_encode("Edgar 2026-12-27") + ") >> BDC\n"),
            std::string::npos);
  EXPECT_EQ(b.substr(b.size() - 5), "Q\nEMC");
  EXPECT_EQ(count(b, "/GS gs"), 1) << "반투명이면 한 번";
  // 회전 cm: cos15·sin15, 상자 가운데 기준
  const std::vector<double> cm = cm_of(b);
  ASSERT_EQ(cm.size(), 6u);
  EXPECT_NEAR(cm[0], std::cos(15 * std::numbers::pi / 180), 1e-3);
  EXPECT_NEAR(cm[1], std::sin(15 * std::numbers::pi / 180), 1e-3);
  EXPECT_NEAR(cm[2], -cm[1], 1e-6);
  EXPECT_NEAR(cm[3], cm[0], 1e-6);
  const auto [bw, bh] = stamp_bounds(160, 40, 15);
  // 회전 전 상자의 가운데 (80, 20) 가 경계 상자 가운데로 간다
  EXPECT_NEAR(cm[0] * 80 - cm[1] * 20 + cm[4], bw / 2.0, 0.05);  // 수는 소수 몇 자리로 반올림
  EXPECT_NEAR(cm[1] * 80 + cm[0] * 20 + cm[5], bh / 2.0, 0.05);
  // 테두리: 획 색·굵기·둥근 사각(베지어 4개)·S, 글: 채움 색 + f
  EXPECT_NE(b.find(" RG 2.4 w 1 J 1 j\n"), std::string::npos) << "0.06h = 2.4pt";
  EXPECT_EQ(count(b, " c\n"), 4 + count(b, " c\n") - 4);  // 최소 모서리 4개
  EXPECT_GE(count(b, " c\n"), 4);
  EXPECT_EQ(count(b, "S\n"), 1);
  EXPECT_GE(count(b, "f\n"), 2) << "라벨·부제 글리프 채움";
  EXPECT_NE(b.find(" rg\n"), std::string::npos);
  // 모든 경로 좌표는 회전 전 상자 안 (여유 0.5pt)
  for (const auto& [x, y] : path_points(b)) {
    EXPECT_GE(x, -0.5) << b;
    EXPECT_LE(x, 160.5);
    EXPECT_GE(y, -0.5);
    EXPECT_LE(y, 40.5);
  }
  // 결정적, 불투명이면 /GS 없음
  EXPECT_EQ(*build_text_stamp_appearance(approved(), 160, 40, 15, 128, *face), b);
  auto opaque = build_text_stamp_appearance(approved(), 160, 40, 15, 255, *face);
  ASSERT_TRUE(opaque);
  EXPECT_EQ(count(*opaque, "/GS gs"), 0);
  EXPECT_NE(opaque->find("/Alpha 255 "), std::string::npos);
}

TEST(StampAppearance, LabelOnlyIsLargerAndCenteredThanWithSubtitle) {
  auto face = test_font();
  ASSERT_NE(face, nullptr);
  StampTextStyle only = approved();
  only.subtitle.clear();
  only.name.clear();
  auto body = build_text_stamp_appearance(only, 120, 40, 0, 255, *face);
  ASSERT_TRUE(body);
  EXPECT_EQ(body->find("/Name"), std::string::npos) << "이름이 없으면 키도 없다";
  EXPECT_NE(body->find("/Sub () >> BDC"), std::string::npos);
  // 글리프 좌표의 세로 범위가 상자 가운데에 걸친다
  double ymin = 1e9, ymax = -1e9;
  bool in_glyphs = false;
  std::istringstream in(*body);
  std::string line;
  while (std::getline(in, line)) {
    if (line == "S") in_glyphs = true;  // 테두리 뒤부터 글
    if (!in_glyphs || line.empty()) continue;
    const char op = line.back();
    if (op != 'm' && op != 'l' && op != 'c') continue;
    std::istringstream nums(line.substr(0, line.size() - 1));
    std::vector<double> v;
    double d = 0;
    while (nums >> d) v.push_back(d);
    for (std::size_t i = 1; i < v.size(); i += 2) {
      ymin = std::min(ymin, v[i]);
      ymax = std::max(ymax, v[i]);
    }
  }
  ASSERT_LT(ymin, ymax);
  EXPECT_NEAR((ymin + ymax) / 2.0, 20.0, 4.0) << "라벨 세로 가운데";
  EXPECT_GT(ymax - ymin, 40 * kStampLabelRatio * 0.5) << "대문자 높이는 글 크기의 절반 넘게";
  // 자연 폭: 글 + 여백 ≥ 최소 폭, 긴 글은 더 넓다
  auto narrow = text_stamp_natural_width(only, 40, *face);
  ASSERT_TRUE(narrow);
  EXPECT_GE(*narrow, 40 * kStampMinWidthRatio);
  StampTextStyle longer = only;
  longer.label = "APPROVED FOR RELEASE";
  auto wide = text_stamp_natural_width(longer, 40, *face);
  ASSERT_TRUE(wide);
  EXPECT_GT(*wide, *narrow);
  // 부제가 있으면 라벨이 작아지고(0.42h) 부제 글리프가 더 생긴다
  auto with_sub = build_text_stamp_appearance(approved(), 160, 40, 0, 255, *face);
  ASSERT_TRUE(with_sub);
  EXPECT_GT(count(*with_sub, "f\n"), count(*body, "f\n"));
}

TEST(StampAppearance, RejectsBadInputs) {
  auto face = test_font();
  ASSERT_NE(face, nullptr);
  StampTextStyle missing = approved();
  missing.label = "Ωmega";  // 서브셋 글꼴에 없는 글자
  auto refused = build_text_stamp_appearance(missing, 100, 40, 0, 255, *face);
  ASSERT_FALSE(refused);
  EXPECT_EQ(refused.error().code, ErrorCode::kInvalidArgument);
  EXPECT_NE(refused.error().message.find("missing"), std::string::npos);
  EXPECT_FALSE(text_stamp_natural_width(missing, 40, *face));
  EXPECT_FALSE(build_text_stamp_appearance(approved(), 0, 40, 0, 255, *face));
  EXPECT_FALSE(build_text_stamp_appearance(approved(), 100, 40, NAN, 255, *face));
  EXPECT_FALSE(text_stamp_natural_width(approved(), 0, *face));
  // 한글 라벨은 된다 (서브셋에 있는 글자)
  StampTextStyle korean = approved();
  korean.label = "한글 제목";
  korean.subtitle.clear();
  auto ok = build_text_stamp_appearance(korean, 100, 40, 0, 255, *face);
  ASSERT_TRUE(ok) << ok.error().message;
  EXPECT_NE(ok->find("/Label (" + engine::stamp_hex_encode("한글 제목") + ")"), std::string::npos);
}

TEST(StampAppearance, NormalizesAnglesIntoHalfOpenRange) {
  EXPECT_DOUBLE_EQ(normalize_stamp_angle(370.0), 10.0);
  EXPECT_DOUBLE_EQ(normalize_stamp_angle(-190.0), 170.0);
  EXPECT_DOUBLE_EQ(normalize_stamp_angle(180.0), 180.0);
  EXPECT_DOUBLE_EQ(normalize_stamp_angle(-180.0), 180.0);
  EXPECT_DOUBLE_EQ(normalize_stamp_angle(720.0), 0.0);
  EXPECT_DOUBLE_EQ(normalize_stamp_angle(-1e-12), 0.0);
  EXPECT_DOUBLE_EQ(normalize_stamp_angle(NAN), 0.0);
  EXPECT_DOUBLE_EQ(normalize_stamp_angle(INFINITY), 0.0);
  // 빌더도 같은 값을 마크에 쓴다 (370° 의 Angle 마크 = 10° 의 것)
  auto face = test_font();
  ASSERT_NE(face, nullptr);
  auto a = build_text_stamp_appearance(approved(), 100, 40, 370.0, 255, *face);
  auto b = build_text_stamp_appearance(approved(), 100, 40, 10.0, 255, *face);
  ASSERT_TRUE(a && b);
  EXPECT_EQ(*a, *b);
  // 테두리보다 작은 상자는 거절 (clamp 가 뒤집히지 않게)
  EXPECT_FALSE(build_text_stamp_appearance(approved(), 1.0, 1.0, 0, 255, *face));
}

}  // namespace
}  // namespace onpdf::edit
