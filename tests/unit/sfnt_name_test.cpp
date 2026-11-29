// OpenType name 표 읽기·쓰기 (#175): 서브셋 글꼴 PostScript 이름에 태그를 넣는 보조
#include "sfnt_name.h"

#include <gtest/gtest.h>

namespace onpdf::edit::detail {
namespace {

std::vector<std::uint8_t> utf16(std::string_view ascii) {
  std::vector<std::uint8_t> out;
  for (char c : ascii) {
    out.push_back(0);
    out.push_back(static_cast<std::uint8_t>(c));
  }
  return out;
}

std::vector<std::uint8_t> bytes(std::string_view ascii) {
  return {ascii.begin(), ascii.end()};
}

const NameRecord* find(const std::vector<NameRecord>& records, std::uint16_t platform,
                       std::uint16_t name_id) {
  for (const auto& r : records)
    if (r.platform == platform && r.name_id == name_id) return &r;
  return nullptr;
}

TEST(SfntName, BuildAndParseRoundTrip) {
  const std::vector<NameRecord> in{{3, 1, 0x409, 6, utf16("Foo-Bold")},
                                   {1, 0, 0, 1, bytes("Foo")},
                                   {3, 1, 0x409, 1, utf16("Foo")}};
  const auto table = build_name_table(in);
  auto out = parse_name_table(table);
  ASSERT_TRUE(out);
  ASSERT_EQ(out->size(), 3u);
  // 플랫폼·인코딩·언어·ID 순 정렬
  EXPECT_EQ((*out)[0].platform, 1);
  EXPECT_EQ((*out)[1].name_id, 1);
  EXPECT_EQ((*out)[2].name_id, 6);
  EXPECT_EQ((*out)[2].ascii(), "Foo-Bold");
  EXPECT_EQ((*out)[0].ascii(), "Foo");
}

TEST(SfntName, RenameReplacesEveryPostScriptRecord) {
  const auto table = build_name_table({{3, 1, 0x409, 6, utf16("Foo-Bold")},
                                       {1, 0, 0, 6, bytes("Foo-Bold")},
                                       {3, 1, 0x409, 0, utf16("(c) Someone")}});
  auto out = parse_name_table(rename_postscript(table, "ABCDEF+Foo-Bold"));
  ASSERT_TRUE(out);
  ASSERT_EQ(out->size(), 3u) << "레코드를 더하지 않는다";
  EXPECT_EQ(find(*out, 3, 6)->ascii(), "ABCDEF+Foo-Bold");
  EXPECT_EQ(find(*out, 3, 6)->bytes.size(), 30u) << "UTF-16BE";
  EXPECT_EQ(find(*out, 1, 6)->ascii(), "ABCDEF+Foo-Bold");
  EXPECT_EQ(find(*out, 1, 6)->bytes.size(), 15u) << "Mac 은 1바이트";
  EXPECT_EQ(find(*out, 3, 0)->ascii(), "(c) Someone") << "다른 레코드는 그대로";
}

TEST(SfntName, RenameAddsWindowsRecordWhenMissing) {
  const auto table = build_name_table({{3, 1, 0x409, 1, utf16("Foo")}});
  auto out = parse_name_table(rename_postscript(table, "ABCDEF+Foo"));
  ASSERT_TRUE(out);
  ASSERT_EQ(out->size(), 2u);
  EXPECT_EQ(find(*out, 3, 6)->ascii(), "ABCDEF+Foo");
  // 표가 없거나 깨졌으면 ID 6 하나
  for (const auto& broken : {std::vector<std::uint8_t>{}, std::vector<std::uint8_t>{0, 0, 0, 9}}) {
    auto fresh = parse_name_table(rename_postscript(broken, "ABCDEF+Foo"));
    ASSERT_TRUE(fresh);
    ASSERT_EQ(fresh->size(), 1u);
    EXPECT_EQ(fresh->front().ascii(), "ABCDEF+Foo");
  }
}

TEST(SfntName, ParseRejectsTruncatedAndDropsLanguageTags) {
  auto table = build_name_table({{3, 1, 0x409, 6, utf16("Foo")}});
  EXPECT_FALSE(parse_name_table(std::span(table).first(table.size() - 1))) << "문자열이 잘림";
  EXPECT_FALSE(parse_name_table(std::span(table).first(10))) << "레코드가 잘림";
  // format 1: 언어 ≥ 0x8000 레코드는 버린다 (langTagCount 0 이어도 레코드 해석은 같다)
  table[1] = 1;
  table[6 + 5] = 0x00;
  table[6 + 4] = 0x80;  // 언어 0x8000
  auto out = parse_name_table(table);
  ASSERT_TRUE(out);
  EXPECT_TRUE(out->empty());
}

TEST(SfntName, SanitizesPostScriptNames) {
  EXPECT_EQ(sanitize_postscript_name("Noto Sans KR (Bold)/[x]"), "NotoSansKRBoldx");
  EXPECT_EQ(sanitize_postscript_name("한글Name"), "Name") << "ASCII 밖 제거";
  EXPECT_EQ(sanitize_postscript_name("Foo#20Bar+Baz"), "Foo20Bar+Baz")
      << "PDF 이름 이스케이프 문자 제외";
  EXPECT_EQ(sanitize_postscript_name(std::string(80, 'a'), 56).size(), 56u);
  EXPECT_EQ(sanitize_postscript_name("  "), "");
}

TEST(SfntName, InstanceNameJoinsPrefixAndSubfamily) {
  EXPECT_EQ(instance_postscript_name("NotoSansKR", "Regular"), "NotoSansKR-Regular");
  EXPECT_EQ(instance_postscript_name("Noto Sans KR", "Semi Bold"), "NotoSansKR-SemiBold");
  EXPECT_EQ(instance_postscript_name("Foo", ""), "Foo");
  EXPECT_EQ(instance_postscript_name("", "Regular"), "");
}

}  // namespace
}  // namespace onpdf::edit::detail
