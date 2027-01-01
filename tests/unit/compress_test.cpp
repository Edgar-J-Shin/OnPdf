// 용량 줄인 사본 (#473): 단계별 그림 판정(픽스처 compress-images.pdf 의 /Name P1~P11), 내용 스트림
// 불변, 줄일 것 없음·취소·쪽 수 검증, 보안 규칙(#195)과 손실 단계 권한
#include "onpdf/core/engine/compress.h"

#include "../test_support.h"
#include "onpdf/core/engine/pdfium_document.h"
#include <filesystem>
#include <fstream>
#include <gtest/gtest.h>
#include <map>
#include <string>
#include <vector>

namespace onpdf::engine {
namespace {

using onpdf::test::block_mean_diff;
using onpdf::test::read_bytes;
using onpdf::test::ScopedTempDir;
using onpdf::test::testdata;

const std::filesystem::path kFixture = testdata("compress-images.pdf");

std::map<std::string, ImageCensusEntry> census(const std::filesystem::path& file,
                                               std::string_view password = {}) {
  std::map<std::string, ImageCensusEntry> out;
  auto entries = QpdfTools::image_census(file, password);
  EXPECT_TRUE(entries) << (entries ? "" : entries.error().message);
  if (!entries) return out;
  for (auto& e : *entries) out[e.name] = e;
  return out;
}

CompressOptions level(CompressLevel l) {
  CompressOptions o;
  o.level = l;
  return o;
}

DocumentSecurity protect(std::string user, std::string owner) {
  DocumentSecurity s;
  s.user_password = std::move(user);
  s.owner_password = std::move(owner);
  return s;
}

Bitmap render(const std::filesystem::path& file, int page, std::string_view password = {}) {
  auto doc = PdfiumDocument::open(file, std::string(password));
  EXPECT_TRUE(doc) << (doc ? "" : doc.error().message);
  if (!doc) return {};
  RenderOptions o;
  o.scale = 1.0f;
  auto b = doc->render_page(page, o);
  EXPECT_TRUE(b);
  return b ? *b : Bitmap{};
}

class CompressFixture : public ::testing::Test {
 protected:
  // 같은 단계는 한 번만 만든다 (테스트마다 11쪽을 다시 쓰지 않게)
  static const std::filesystem::path& copy_at(CompressLevel l) {
    static ScopedTempDir dir;  // 프로세스 끝에 지운다
    static std::map<CompressLevel, std::filesystem::path> made;
    static std::map<CompressLevel, CompressReport> reports;
    if (!made.contains(l)) {
      const auto out = dir / (std::string(compress_level_name(l)) + ".pdf").c_str();
      auto r = compress_file_safely({kFixture, ""}, out, level(l));
      EXPECT_TRUE(r) << (r ? "" : r.error().message);
      if (r) {
        EXPECT_TRUE(r->saved) << compress_level_name(l) << ": 작아져야 한다";
        reports[l] = r->report;
      }
      made[l] = out;
    }
    report_ = &reports[l];
    return made[l];
  }
  static inline const CompressReport* report_ = nullptr;
};

TEST_F(CompressFixture, BalancedDownsamplesByLargestPlace) {
  const auto& out = copy_at(CompressLevel::kBalanced);
  auto before = census(kFixture);
  auto after = census(out);
  ASSERT_FALSE(after.empty());
  // 줄이는 그림: 이름 → 균형 단계 크기 (docs.py make_compress_images 머리말)
  const std::map<std::string, int> expected{{"P1", 150}, {"P2", 150}, {"P3", 75}, {"P4", 75},
                                            {"P5", 75},  {"P6", 150}, {"P9", 150}};
  for (const auto& [name, px] : expected) {
    SCOPED_TRACE(name);
    ASSERT_TRUE(after.contains(name));
    EXPECT_EQ(after[name].width, px);
    EXPECT_EQ(after[name].height, px);
    EXPECT_EQ(after[name].filter, "DCTDecode");
    EXPECT_EQ(after[name].bits, 8);
    EXPECT_LT(after[name].raw_bytes, before[name].raw_bytes);
    EXPECT_FALSE(after[name].adobe_marker);
  }
  EXPECT_EQ(after["P4"].color_space, "DeviceCMYK") << "CMYK 는 CMYK 로";
  EXPECT_EQ(before["P5"].bits, 16);
  // SMask 는 같은 배율, Flate
  ASSERT_TRUE(after["P3"].has_smask);
  EXPECT_EQ(after["P3"].smask_width, 75);
  EXPECT_EQ(after["P3"].smask_height, 75);
  EXPECT_EQ(after["P3"].smask_bits, 8);
  EXPECT_EQ(after["P3"].smask_filter, "FlateDecode");
  // 그대로 두는 그림: 해독한 표본이 같다
  for (const char* name : {"P7", "P7m", "P8", "P10", "P11"}) {
    SCOPED_TRACE(name);
    ASSERT_TRUE(after.contains(name));
    EXPECT_EQ(after[name].width, before[name].width);
    EXPECT_EQ(after[name].decoded_hash, before[name].decoded_hash);
    EXPECT_FALSE(after[name].decoded_hash.empty());
  }
  ASSERT_NE(report_, nullptr);
  EXPECT_EQ(report_->recompressed, 7);
  EXPECT_EQ(report_->downsampled, 7);
  EXPECT_EQ(report_->skipped.at("unknown-place"), 1);  // P8 (패턴)
  EXPECT_EQ(report_->skipped.at("resolution-ok"), 2);  // P10 (UserUnit 2)·P11
  EXPECT_GE(report_->skipped.at("image-mask"), 1);
  EXPECT_GE(report_->skipped.at("color-space"), 1);  // P7 Indexed
  EXPECT_FALSE(report_->walk_over_budget);
  EXPECT_LT(report_->output_bytes, report_->input_bytes / 5);
  EXPECT_EQ(report_->output_bytes, std::filesystem::file_size(out));
}

TEST_F(CompressFixture, SmallLevelUsesLowerTarget) {
  auto after = census(copy_at(CompressLevel::kSmall));
  EXPECT_EQ(after["P1"].width, 96);
  EXPECT_EQ(after["P3"].width, 48);
  EXPECT_EQ(after["P3"].smask_width, 48);
  EXPECT_EQ(after["P6"].width, 96);
  EXPECT_EQ(after["P9"].width, 96);
  EXPECT_EQ(after["P10"].width, 240) << "120dpi ≤ 144";
}

TEST_F(CompressFixture, LosslessKeepsEveryImage) {
  const auto& out = copy_at(CompressLevel::kLossless);
  auto before = census(kFixture);
  auto after = census(out);
  ASSERT_EQ(after.size(), before.size());
  for (const auto& [name, e] : before) {
    SCOPED_TRACE(name);
    EXPECT_EQ(after[name].width, e.width);
    EXPECT_EQ(after[name].bits, e.bits);
    EXPECT_EQ(after[name].decoded_hash, e.decoded_hash);
  }
  EXPECT_EQ(report_->recompressed, 0);
}

// 내용 스트림은 바이트 그대로 (그림 객체만 바꾼다)
TEST_F(CompressFixture, ContentStreamsUnchanged) {
  const auto original = read_bytes(kFixture);
  const auto copy = read_bytes(copy_at(CompressLevel::kBalanced));
  for (int page = 0; page < 11; ++page) {
    auto a = QpdfTools::page_content(original, "", page);
    auto b = QpdfTools::page_content(copy, "", page);
    ASSERT_TRUE(a && b) << page;
    EXPECT_EQ(*a, *b) << "page " << page + 1;
  }
}

// 그린 모양은 거의 같다 (줄인 그림은 화면 배율 1 에서 원래보다 여전히 크다)
TEST_F(CompressFixture, RenderStaysClose) {
  const auto& out = copy_at(CompressLevel::kBalanced);
  for (int page : {0, 2, 3, 4, 5, 8}) {
    SCOPED_TRACE(page + 1);
    const auto a = render(kFixture, page);
    const auto b = render(out, page);
    ASSERT_EQ(a.width, b.width);
    ASSERT_EQ(a.height, b.height);
    const auto d = block_mean_diff(a, b);
    EXPECT_LT(d.mean, 1.0);
    EXPECT_LT(d.max, 40.0);
  }
}

TEST(Compress, OutputMustDifferFromInput) {
  ScopedTempDir dir;
  const auto in = dir / "in.pdf";
  std::filesystem::copy_file(kFixture, in);
  auto r = compress_file_safely({in, ""}, in, level(CompressLevel::kBalanced));
  ASSERT_FALSE(r);
  EXPECT_EQ(r.error().code, ErrorCode::kInvalidArgument);
}

// 더 줄일 것이 없으면 대상 파일을 쓰지 않는다 (있던 파일도 그대로)
TEST(Compress, NothingToReduceWritesNoFile) {
  ScopedTempDir dir;
  const auto once = dir / "once.pdf";
  auto first = compress_file_safely({kFixture, ""}, once, level(CompressLevel::kSmall));
  ASSERT_TRUE(first && first->saved);
  const auto twice = dir / "twice.pdf";
  auto second = compress_file_safely({once, ""}, twice, level(CompressLevel::kSmall));
  ASSERT_TRUE(second) << second.error().message;
  EXPECT_FALSE(second->saved);
  EXPECT_FALSE(std::filesystem::exists(twice));
  EXPECT_GE(second->report.output_bytes, second->report.input_bytes);
}

TEST(Compress, CancelLeavesNoFile) {
  ScopedTempDir dir;
  const auto out = dir / "out.pdf";
  auto o = level(CompressLevel::kBalanced);
  o.should_cancel = [] { return true; };
  auto r = compress_file_safely({kFixture, ""}, out, o);
  ASSERT_FALSE(r);
  EXPECT_EQ(r.error().code, ErrorCode::kCancelled);
  EXPECT_FALSE(std::filesystem::exists(out));
}

// 쪽 수가 기대와 다르면 검증 실패 — 대상 불변
TEST(Compress, PageCountMismatchIsRejected) {
  ScopedTempDir dir;
  const auto out = dir / "out.pdf";
  auto o = level(CompressLevel::kBalanced);
  o.expected_pages = 12;
  auto r = compress_file_safely({kFixture, ""}, out, o);
  ASSERT_FALSE(r);
  EXPECT_EQ(r.error().code, ErrorCode::kSaveVerifyFailed);
  EXPECT_FALSE(std::filesystem::exists(out));
}

TEST(Compress, UnreadableInputIsInvalidFormat) {
  ScopedTempDir dir;
  const auto out = dir / "out.pdf";
  auto r = compress_file_safely({testdata("truncated.pdf"), ""}, out,
                                level(CompressLevel::kLossless));
  ASSERT_FALSE(r);
  EXPECT_EQ(r.error().code, ErrorCode::kInvalidFormat);
  EXPECT_FALSE(std::filesystem::exists(out));
}

// 새 보안 → 암호 사본. 그 사본을 열기 암호로 열어 줄이면(kCopy) 암호화가 남는다
TEST(Compress, EncryptedCopyKeepsEncryption) {
  ScopedTempDir dir;
  const auto locked = dir / "locked.pdf";
  auto set = compress_file_safely({kFixture, ""}, locked, level(CompressLevel::kLossless),
                                  OutputSecurity::set(protect("u-pw", "o-pw")));
  ASSERT_TRUE(set && set->saved) << (set ? "not smaller" : set.error().message);
  EXPECT_FALSE(QpdfTools::page_count(locked));
  const auto small = dir / "small.pdf";
  const StructureInput in{locked, "u-pw"};
  auto r = compress_file_safely(in, small, level(CompressLevel::kBalanced),
                                OutputSecurity::copy(in.path, in.password));
  ASSERT_TRUE(r && r->saved) << (r ? "not smaller" : r.error().message);
  EXPECT_FALSE(QpdfTools::page_count(small)) << "암호 없이 열리면 안 된다";
  EXPECT_EQ(*QpdfTools::page_count(small, "u-pw"), 11);
  EXPECT_TRUE(QpdfTools::password_access(small, "o-pw")->owner);
  EXPECT_EQ(census(small, "u-pw")["P1"].width, 150);
}

// 열기 암호로 연 입력을 평문·새 보안으로 — 제한 우회라 거절 (#185 규칙)
TEST(Compress, PlainOrNewSecurityRequiresOwner) {
  ScopedTempDir dir;
  const auto out = dir / "out.pdf";
  const StructureInput in{testdata("encrypted-aes256.pdf"), "user"};
  for (const OutputSecurity& security :
       {OutputSecurity::plain(), OutputSecurity::set(protect("a", "b"))}) {
    auto r = compress_file_safely(in, out, level(CompressLevel::kLossless), security);
    ASSERT_FALSE(r);
    EXPECT_EQ(r.error().code, ErrorCode::kSecurityError);
    EXPECT_FALSE(std::filesystem::exists(out));
  }
}

// 수정 금지 문서(권한 암호 없이 연)는 손실 단계 거절, 무손실은 된다
TEST(Compress, LossyRequiresModifyPermission) {
  ScopedTempDir dir;
  const StructureInput in{testdata("perm-assemble-only.pdf"), ""};
  const auto lossy = dir / "lossy.pdf";
  auto r = compress_file_safely(in, lossy, level(CompressLevel::kBalanced),
                                OutputSecurity::copy(in.path, ""));
  ASSERT_FALSE(r);
  EXPECT_EQ(r.error().code, ErrorCode::kPermissionDenied);
  EXPECT_FALSE(std::filesystem::exists(lossy));
  const auto lossless = dir / "lossless.pdf";
  auto ok = compress_file_safely(in, lossless, level(CompressLevel::kLossless),
                                 OutputSecurity::copy(in.path, ""));
  ASSERT_TRUE(ok) << ok.error().message;
}

// 비ASCII 열기 암호(RC4 R3, PDFDocEncoding 재시도 #264)로도 사본을 만든다
TEST(Compress, NonAsciiPasswordInput) {
  ScopedTempDir dir;
  const auto out = dir / "사본.pdf";
  const StructureInput in{testdata("encrypted-rc4-latin.pdf"), "hôtel"};
  auto r = compress_file_safely(in, out, level(CompressLevel::kLossless),
                                OutputSecurity::copy(in.path, in.password));
  ASSERT_TRUE(r) << r.error().message;
  if (r->saved) EXPECT_EQ(*QpdfTools::page_count(out, "hôtel"), 2);
}

TEST(Compress, ProgressReachesTheEnd) {
  ScopedTempDir dir;
  const auto out = dir / "out.pdf";
  int last = -1;
  bool monotonic = true;
  auto r = compress_file_safely({kFixture, ""}, out, level(CompressLevel::kBalanced), {},
                                [&](int p) {
                                  monotonic = monotonic && p >= last;
                                  last = p;
                                });
  ASSERT_TRUE(r && r->saved);
  EXPECT_TRUE(monotonic);
  EXPECT_EQ(last, 100);
}

// 압축 폭탄 (리뷰 W2): 선언은 512×512 회색(256KiB)인데 RunLength 본문이 8MiB 로 풀린다. 해독은 선언
// 크기 언저리에서 멈추고 그 그림만 too-large 로 건너뛴다 — 사본 만들기는 실패하지 않는다
TEST(Compress, DecompressionBombIsSkipped) {
  std::string body;
  for (int i = 0; i < 8 * 1024 * 1024 / 128; ++i) body += "\x81\x7f";  // 128바이트씩 0x7f
  body += '\x80';                                                      // EOD
  std::vector<std::string> objects = {
      "<< /Type /Catalog /Pages 2 0 R >>",
      "<< /Type /Pages /Kids [3 0 R] /Count 1 >>",
      "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 200 200] /Contents 4 0 R "
      "/Resources << /XObject << /Im0 5 0 R >> >> >>",
  };
  const std::string content = "q 50 0 0 50 10 10 cm /Im0 Do Q";
  objects.push_back("<< /Length " + std::to_string(content.size()) + " >>\nstream\n" + content +
                    "\nendstream");
  objects.push_back("<< /Type /XObject /Subtype /Image /Width 512 /Height 512 /ColorSpace "
                    "/DeviceGray /BitsPerComponent 8 /Filter /RunLengthDecode /Length " +
                    std::to_string(body.size()) + " >>\nstream\n" + body + "\nendstream");
  std::string pdf = "%PDF-1.7\n";
  std::vector<std::size_t> offsets;
  for (std::size_t i = 0; i < objects.size(); ++i) {
    offsets.push_back(pdf.size());
    pdf += std::to_string(i + 1) + " 0 obj\n" + objects[i] + "\nendobj\n";
  }
  const std::size_t xref = pdf.size();
  pdf += "xref\n0 " + std::to_string(objects.size() + 1) + "\n0000000000 65535 f \n";
  for (std::size_t off : offsets) {
    char line[24];
    std::snprintf(line, sizeof line, "%010zu 00000 n \n", off);
    pdf += line;
  }
  pdf += "trailer\n<< /Size " + std::to_string(objects.size() + 1) +
         " /Root 1 0 R >>\nstartxref\n" + std::to_string(xref) + "\n%%EOF\n";
  ScopedTempDir dir;
  const auto input = dir / "bomb.pdf";
  std::ofstream(input, std::ios::binary) << pdf;

  auto r = compress_file_safely({input, ""}, dir / "out.pdf", level(CompressLevel::kSmall));
  ASSERT_TRUE(r) << r.error().message;
  EXPECT_EQ(r->report.images, 1);
  EXPECT_EQ(r->report.recompressed, 0);
  EXPECT_EQ(r->report.skipped["too-large"], 1);
}

}  // namespace
}  // namespace onpdf::engine
