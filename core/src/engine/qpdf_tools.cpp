#include "onpdf/core/engine/qpdf_tools.h"

#include "onpdf/core/fnv.h"
#include "onpdf/core/platform/path.h"

#include "cff_charset.h"
#include <qpdf/Constants.h>
#include <qpdf/qpdf-c.h>
#include <qpdf/qpdfjob-c.h>
#include <qpdf/qpdflogger-c.h>

// qpdf C++ API (수술, #65). 헤더가 -Wshadow 경고를 낸다
#if defined(__clang__) || defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wshadow"
#endif
#include <qpdf/Buffer.hh>
#include <qpdf/QPDF.hh>
#include <qpdf/QPDFAcroFormDocumentHelper.hh>
#include <qpdf/QPDFAnnotationObjectHelper.hh>
#include <qpdf/QPDFFormFieldObjectHelper.hh>
#include <qpdf/QPDFObjectHandle.hh>
#include <qpdf/QPDFPageDocumentHelper.hh>
#include <qpdf/QPDFPageObjectHelper.hh>
#include <qpdf/QPDFWriter.hh>
#if defined(__clang__) || defined(__GNUC__)
#pragma GCC diagnostic pop
#endif

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <exception>
#include <locale>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <span>
#include <sstream>
#include <string>
#include <unordered_map>
#include <utility>

namespace onpdf::engine {
namespace {

// ---- RAII ----
struct JobDeleter {
  void operator()(qpdfjob_handle h) const noexcept {
    if (h != nullptr) qpdfjob_cleanup(&h);
  }
};
using JobHandle = std::unique_ptr<std::remove_pointer_t<qpdfjob_handle>, JobDeleter>;

struct LoggerDeleter {
  void operator()(qpdflogger_handle h) const noexcept {
    if (h != nullptr) qpdflogger_cleanup(&h);
  }
};
using LoggerHandle = std::unique_ptr<std::remove_pointer_t<qpdflogger_handle>, LoggerDeleter>;

struct QpdfDeleter {
  void operator()(qpdf_data q) const noexcept {
    if (q != nullptr) qpdf_cleanup(&q);
  }
};
using QpdfHandle = std::unique_ptr<std::remove_pointer_t<qpdf_data>, QpdfDeleter>;

// JSON 문자열 리터럴 (UTF-8 그대로, 따옴표·역슬래시·제어 문자만 이스케이프)
std::string json_string(std::string_view s) {
  std::string out = "\"";
  for (const char ch : s) {
    const auto c = static_cast<unsigned char>(ch);
    switch (c) {
      case '"':
        out += "\\\"";
        break;
      case '\\':
        out += "\\\\";
        break;
      case '\n':
        out += "\\n";
        break;
      case '\r':
        out += "\\r";
        break;
      case '\t':
        out += "\\t";
        break;
      default:
        if (c < 0x20) {
          char buf[8];
          std::snprintf(buf, sizeof buf, "\\u%04x", c);
          out += buf;
        } else {
          out += static_cast<char>(c);
        }
    }
  }
  out += "\"";
  return out;
}

std::string json_path(const std::filesystem::path& p) {
  return json_string(path_to_utf8(p));
}

// 로거 콜백이 모으는 텍스트
struct LogSink {
  std::string warnings;  // 줄바꿈으로 구분
  std::string errors;
};

int append_warning(char const* data, size_t len, void* udata) {
  static_cast<LogSink*>(udata)->warnings.append(data, len);
  return 0;
}
int append_error(char const* data, size_t len, void* udata) {
  static_cast<LogSink*>(udata)->errors.append(data, len);
  return 0;
}

void report_progress(int percent, void* data) {
  const auto* fn = static_cast<const ProgressFn*>(data);
  if (fn != nullptr && *fn) (*fn)(percent);
}

std::vector<std::string> split_lines(const std::string& text) {
  std::vector<std::string> lines;
  std::size_t start = 0;
  while (start < text.size()) {
    std::size_t end = text.find('\n', start);
    if (end == std::string::npos) end = text.size();
    if (end > start) lines.emplace_back(text.substr(start, end - start));
    start = end + 1;
  }
  return lines;
}

// qpdf 가 암호 오류를 낼 때의 정확한 문구("<파일>: invalid password")만 본다 — 파일 경로에
// "password" 가 들어간 손상 파일을 암호 오류로 오판하지 않게 (리뷰 W1)
bool is_password_error(const std::string& text) {
  for (const std::string& line : split_lines(text)) {
    const std::string needle = ": invalid password";
    if (line.size() >= needle.size() &&
        line.compare(line.size() - needle.size(), needle.size(), needle) == 0)
      return true;
  }
  return false;
}

// 오류 텍스트 정리: qpdf 접두("qpdfjob json: ")와 끝 개행 제거 (대화상자에 그대로 보인다)
std::string tidy_error(std::string text) {
  while (!text.empty() && (text.back() == '\n' || text.back() == '\r' || text.back() == ' '))
    text.pop_back();
  const std::string prefix = "qpdfjob json: ";
  if (text.rfind(prefix, 0) == 0) text.erase(0, prefix.size());
  return text;
}

// JSON 작업 실행. 종료 코드 0·3 → 성공(+경고), 그 외 → 오류
Result<JobReport> run_job(const std::string& json, const ProgressFn& progress) {
  JobHandle job(qpdfjob_init());
  if (!job) return make_error(ErrorCode::kJobFailed, "qpdfjob_init failed");
  LoggerHandle logger(qpdflogger_create());
  if (!logger) return make_error(ErrorCode::kJobFailed, "qpdflogger_create failed");
  LogSink sink;
  qpdflogger_set_info(logger.get(), qpdf_log_dest_discard, nullptr, nullptr);
  qpdflogger_set_warn(logger.get(), qpdf_log_dest_custom, &append_warning, &sink);
  qpdflogger_set_error(logger.get(), qpdf_log_dest_custom, &append_error, &sink);
  qpdfjob_set_logger(job.get(), logger.get());
  if (progress)
    qpdfjob_register_progress_reporter(job.get(), &report_progress,
                                       const_cast<ProgressFn*>(&progress));
  if (qpdfjob_initialize_from_json(job.get(), json.c_str()) != 0) {
    return make_error(ErrorCode::kJobFailed,
                      sink.errors.empty() ? "invalid qpdf job" : tidy_error(sink.errors));
  }
  const int status = qpdfjob_run(job.get());
  if (status != qpdf_exit_success && status != qpdf_exit_warning) {
    const std::string text = tidy_error(sink.errors.empty() ? sink.warnings : sink.errors);
    if (is_password_error(text)) return make_error(ErrorCode::kPasswordRequired, text);
    return make_error(ErrorCode::kJobFailed, text.empty() ? "qpdf job failed" : text);
  }
  JobReport report;
  report.warnings = split_lines(sink.warnings);
  return report;
}

// 읽기 전용 열기 (쪽 수·권한 조회)
Result<QpdfHandle> open_for_query(const std::filesystem::path& file, std::string_view password) {
  QpdfHandle q(qpdf_init());
  if (!q) return make_error(ErrorCode::kJobFailed, "qpdf_init failed");
  qpdf_set_suppress_warnings(q.get(), QPDF_TRUE);
  const std::string path = path_to_utf8(file);
  const std::string pw(password);
  qpdf_read(q.get(), path.c_str(), pw.c_str());
  if (qpdf_has_error(q.get())) {
    qpdf_error err = qpdf_get_error(q.get());
    const char* text = qpdf_get_error_full_text(q.get(), err);
    const std::string message = tidy_error(text != nullptr ? text : "cannot read");
    if (qpdf_get_error_code(q.get(), err) == qpdf_e_password)
      return make_error(ErrorCode::kPasswordRequired, message);
    std::error_code ec;
    if (!std::filesystem::exists(file, ec)) return make_error(ErrorCode::kFileNotFound, message);
    return make_error(ErrorCode::kInvalidFormat, message);
  }
  return q;
}

std::string page_entry(const StructureInput& input, const std::string& range) {
  std::string entry = "{\"file\": " + json_path(input.path);
  if (!input.password.empty()) entry += ", \"password\": " + json_string(input.password);
  entry += ", \"range\": " + json_string(range) + "}";
  return entry;
}

}  // namespace

namespace {

// 작업 JSON 의 결과 보안 부분 (#195): 평문은 decrypt, 원본 복사는 copyEncryption, 새 보안은
// encrypt(256bit). 앞에 ", " 를 붙여 돌려준다
std::string security_json(const OutputSecurity& security) {
  if (security.kind == OutputSecurity::Kind::kCopy) {
    std::string json = ", \"copyEncryption\": " + json_path(security.copy_from);
    if (!security.copy_password.empty())
      json += ", \"encryptionFilePassword\": " + json_string(security.copy_password);
    return json;
  }
  if (security.kind == OutputSecurity::Kind::kSet && security.security.encrypted()) {
    const DocumentSecurity& s = security.security;
    const SecurityPermissions& p = s.permissions;
    const auto yn = [](bool on) { return on ? std::string("\"y\"") : std::string("\"n\""); };
    const char* print = p.print == PrintPermission::kFull            ? "full"
                        : p.print == PrintPermission::kLowResolution ? "low"
                                                                     : "none";
    return ", \"encrypt\": {\"userPassword\": " + json_string(s.user_password) +
           ", \"ownerPassword\": " + json_string(s.effective_owner()) +
           ", \"256bit\": {\"print\": \"" + print + "\", \"extract\": " + yn(p.copy) +
           ", \"assemble\": " + yn(p.assemble) + ", \"annotate\": " + yn(p.annotate) +
           ", \"form\": " + yn(p.fill_forms) + ", \"modifyOther\": " + yn(p.modify) +
           ", \"accessibility\": \"y\"}}";
  }
  return ", \"decrypt\": \"\"";  // 평문 (검증이 암호 없이 연다)
}

}  // namespace

Result<JobReport> QpdfTools::merge(const std::vector<StructureInput>& inputs,
                                   const std::filesystem::path& output, const ProgressFn& progress,
                                   const OutputSecurity& security) {
  if (inputs.empty()) return make_error(ErrorCode::kInvalidArgument, "no input files");
  if (output.empty()) return make_error(ErrorCode::kInvalidArgument, "no output path");
  for (const auto& input : inputs) {
    auto allowed = allows_extraction(input.path, input.password);
    if (!allowed) {
      Error e = allowed.error();
      e.message = path_to_utf8(input.path) + ": " + e.message;
      return std::unexpected(e);
    }
    if (!*allowed) {
      return make_error(ErrorCode::kPermissionDenied,
                        path_to_utf8(input.path) + ": document forbids page extraction");
    }
    std::error_code ec;
    if (std::filesystem::exists(output, ec) &&
        std::filesystem::equivalent(output, input.path, ec)) {
      return make_error(ErrorCode::kInvalidArgument,
                        "output path is one of the inputs: " + path_to_utf8(output));
    }
  }
  std::string json = "{\"inputFile\": " + json_path(inputs.front().path);
  if (!inputs.front().password.empty())
    json += ", \"password\": " + json_string(inputs.front().password);
  json += ", \"outputFile\": " + json_path(output) + ", \"pages\": [";
  for (std::size_t i = 0; i < inputs.size(); ++i) {
    if (i > 0) json += ", ";
    json += page_entry(inputs[i], "1-z");
  }
  json += "]" + security_json(security);  // 결과 보안 (#195) — 검증은 reopen_password 로 연다
  if (progress) json += ", \"progress\": \"\"";
  json += "}";
  return run_job(json, progress);
}

Result<JobReport> QpdfTools::extract(const StructureInput& input, PageRange range,
                                     const std::filesystem::path& output,
                                     const ProgressFn& progress, const OutputSecurity& security) {
  if (range.first < 1 || range.last < range.first)
    return make_error(ErrorCode::kInvalidArgument, "bad page range");
  std::error_code ec;
  if (std::filesystem::exists(output, ec) && std::filesystem::equivalent(output, input.path, ec)) {
    return make_error(ErrorCode::kInvalidArgument,
                      "output path is the input: " + path_to_utf8(output));
  }
  std::string json = "{\"inputFile\": " + json_path(input.path);
  if (!input.password.empty()) json += ", \"password\": " + json_string(input.password);
  json += ", \"outputFile\": " + json_path(output) + ", \"pages\": [" +
          page_entry(input, range_text(range)) + "]" + security_json(security);
  if (progress) json += ", \"progress\": \"\"";
  json += "}";
  return run_job(json, progress);
}

Result<JobReport> QpdfTools::check(const std::filesystem::path& file, std::string_view password) {
  std::error_code ec;
  if (!std::filesystem::exists(file, ec))
    return make_error(ErrorCode::kFileNotFound, "file not found: " + path_to_utf8(file));
  std::string json = "{\"inputFile\": " + json_path(file);
  if (!password.empty()) json += ", \"password\": " + json_string(password);
  json += ", \"check\": \"\"}";
  return run_job(json, {});
}

namespace {

// OnPdf 가 넣은 CFF 서브셋 글꼴을 규격대로 (#73). 바꾼 글꼴 수를 돌려준다
int convert_cff_fonts(QPDF& q, const std::vector<std::string>& keys) {
  int converted = 0;
  for (auto& font : q.getAllObjects()) {
    if (!font.isDictionaryOfType("/Font") ||
        !font.getKey("/Subtype").isNameAndEquals("/CIDFontType2"))
      continue;
    QPDFObjectHandle desc = font.getKey("/FontDescriptor");
    if (!desc.isDictionary()) continue;
    QPDFObjectHandle file = desc.getKey("/FontFile2");
    if (!file.isStream()) continue;
    // PDFium 이 넣은 글꼴만 후보: /CIDToGIDMap(스트림)이 있고 FontFile2 사전에 /Subtype 이 없다.
    // 다른 글꼴은 풀지도 않는다 (리뷰 W5)
    if (!font.hasKey("/CIDToGIDMap") || file.getDict().hasKey("/Subtype")) continue;
    try {
      std::shared_ptr<Buffer> data = file.getStreamData(qpdf_dl_all);
      if (data == nullptr || data->getSize() < 4 || std::memcmp(data->getBuffer(), "OTTO", 4) != 0)
        continue;
      std::vector<std::uint8_t> otf(data->getBuffer(), data->getBuffer() + data->getSize());
      if (std::find(keys.begin(), keys.end(), onpdf::fnv1a_hex(otf)) == keys.end())
        continue;  // 우리 글꼴만
      const auto info = detail::inspect_cff_charset(otf);
      if (!info) continue;
      // CID-keyed 면 charset 을 항등으로 (자리가 모자라면 그대로 둔다 — FreeType 뷰어는 여전히
      // 그린다). 비CID CFF 는 규격상 CID = GID 라 charset 을 손대지 않는다 (리뷰 W4)
      if (info->cid_keyed && !detail::write_identity_charset(otf)) continue;
      file.replaceStreamData(std::string(otf.begin(), otf.end()), QPDFObjectHandle::newNull(),
                             QPDFObjectHandle::newNull());
      file.getDict().replaceKey("/Subtype", QPDFObjectHandle::newName("/OpenType"));
      file.getDict().removeKey("/Length1");
      desc.removeKey("/FontFile2");
      desc.replaceKey("/FontFile3", file);
      font.replaceKey("/Subtype", QPDFObjectHandle::newName("/CIDFontType0"));
      font.removeKey("/CIDToGIDMap");
      ++converted;
    } catch (const std::exception&) {
      continue;  // 풀 수 없는 스트림(손상 필터)은 건너뛴다 — 다른 글꼴 변환·미참조 정리는 계속
    }
  }
  return converted;
}

// ---- 폼 AP 임베딩 (#163) ----

struct FormTarget {
  FormAppearanceRequest request;
  QPDFObjectHandle stream;  // 위젯의 /AP /N
};

double parse_number(const std::string& token, double fallback) {
  std::istringstream in(token);
  in.imbue(std::locale::classic());  // 로캘 무관 (소수점)
  double value = fallback;
  if (!(in >> value)) return fallback;
  return value;
}

// /DA: `<글꼴> <크기> Tf` 의 크기와 마지막 색 연산자(피연산자 포함)
void parse_default_appearance(const std::string& da, double& size, std::string& color) {
  std::vector<std::string> tokens;
  std::istringstream in(da);
  for (std::string t; in >> t;) tokens.push_back(t);
  for (std::size_t i = 0; i < tokens.size(); ++i) {
    const std::string& op = tokens[i];
    if (op == "Tf" && i >= 1) size = parse_number(tokens[i - 1], size);
    const std::size_t operands = op == "g" ? 1 : op == "rg" ? 3 : op == "k" ? 4 : 0;
    if (operands > 0 && i >= operands) {
      std::string joined;
      for (std::size_t k = i - operands; k <= i; ++k)
        joined += (joined.empty() ? "" : " ") + tokens[k];
      color = joined;
    }
  }
}

// PDFium GetClientRect 의 테두리 폭: /Border[2] → /BS /W → 1 (정수), /BS /S 가 B·I 면 ×2
double border_inset(QPDFObjectHandle annot) {
  int width = 1;
  QPDFObjectHandle border = annot.getKey("/Border");
  QPDFObjectHandle bs = annot.getKey("/BS");
  if (border.isArray()) {
    QPDFObjectHandle w = border.getArrayNItems() > 2 ? border.getArrayItem(2) : QPDFObjectHandle();
    width = w.isNumber() ? static_cast<int>(w.getNumericValue()) : 0;
  } else if (bs.isDictionary() && bs.getKey("/W").isNumber()) {
    width = static_cast<int>(bs.getKey("/W").getNumericValue());
  }
  if (bs.isDictionary() && bs.getKey("/S").isName()) {
    const std::string style = bs.getKey("/S").getName();
    if (style == "/B" || style == "/I") width *= 2;
  }
  return std::max(width, 0);
}

bool font_is_embedded(QPDFObjectHandle descriptor) {
  return descriptor.isDictionary() &&
         (descriptor.hasKey("/FontFile") || descriptor.hasKey("/FontFile2") ||
          descriptor.hasKey("/FontFile3"));
}

// 비임베딩 Type0(복합) 글꼴 — PDFium 이 /DA 글꼴로 표현 못 하는 글자에 쓰는 CJK 대체
bool is_unembedded_type0(QPDFObjectHandle font) {
  if (!font.isDictionary() || !font.getKey("/Subtype").isNameAndEquals("/Type0")) return false;
  QPDFObjectHandle kids = font.getKey("/DescendantFonts");
  if (!kids.isArray() || kids.getArrayNItems() < 1) return false;
  QPDFObjectHandle cid = kids.getArrayItem(0);
  return cid.isDictionary() && !font_is_embedded(cid.getKey("/FontDescriptor"));
}

// AP 스트림 글꼴 자원 요약: 비임베딩 Type0(PDFium 의 CJK 대체)·Type0 아무거나
struct ApFonts {
  bool unembedded_type0 = false;
  bool any_type0 = false;
};

ApFonts ap_fonts(QPDFObjectHandle stream) {
  ApFonts out;
  QPDFObjectHandle resources = stream.getDict().getKey("/Resources");
  if (!resources.isDictionary()) return out;
  QPDFObjectHandle fonts = resources.getKey("/Font");
  if (!fonts.isDictionary()) return out;
  for (const auto& [name, font] : fonts.ditems()) {
    if (!font.isDictionary() || !font.getKey("/Subtype").isNameAndEquals("/Type0")) continue;
    out.any_type0 = true;
    if (is_unembedded_type0(font)) out.unembedded_type0 = true;
  }
  return out;
}

// 단순 글꼴(/Helv 등 WinAnsi)로 그릴 수 없는 글자가 있는가 — 라틴-1 밖이면서 WinAnsi 0x80~0x9F
// 자리(€ ‚ ƒ … ™ 등)에 없는 코드 포인트
bool needs_composite_font(const std::string& utf8) {
  static constexpr char32_t kWinAnsiExtras[] = {
      0x20AC, 0x201A, 0x0192, 0x201E, 0x2026, 0x2020, 0x2021, 0x02C6, 0x2030,
      0x0160, 0x2039, 0x0152, 0x017D, 0x2018, 0x2019, 0x201C, 0x201D, 0x2022,
      0x2013, 0x2014, 0x02DC, 0x2122, 0x0161, 0x203A, 0x0153, 0x017E, 0x0178};
  for (std::size_t i = 0; i < utf8.size();) {
    const auto c = static_cast<unsigned char>(utf8[i]);
    char32_t cp = c;
    std::size_t n = 1;
    if (c >= 0xF0) {
      n = 4;
      cp = c & 0x07;
    } else if (c >= 0xE0) {
      n = 3;
      cp = c & 0x0F;
    } else if (c >= 0xC0) {
      n = 2;
      cp = c & 0x1F;
    }
    for (std::size_t k = 1; k < n && i + k < utf8.size(); ++k)
      cp = (cp << 6) | (static_cast<unsigned char>(utf8[i + k]) & 0x3F);
    i += n;
    if (cp <= 0xFF) continue;
    if (std::find(std::begin(kWinAnsiExtras), std::end(kWinAnsiExtras), cp) ==
        std::end(kWinAnsiExtras))
      return true;
  }
  return false;
}

// 첫 `/Tx BMC` 부터 그 뒤 첫 `EMC`(토큰) 까지 (뒤 줄바꿈 하나 포함). 없으면 nullopt
std::optional<std::pair<std::size_t, std::size_t>> tx_body_range(const std::string& data) {
  const std::size_t begin = data.find("/Tx BMC");
  if (begin == std::string::npos) return std::nullopt;
  auto is_space = [](char c) { return c == ' ' || c == '\n' || c == '\r' || c == '\t'; };
  for (std::size_t at = data.find("EMC", begin + 7); at != std::string::npos;
       at = data.find("EMC", at + 3)) {
    const bool before = is_space(data[at - 1]);
    const bool after = at + 3 == data.size() || is_space(data[at + 3]);
    if (!before || !after) continue;
    std::size_t end = at + 3;
    if (end < data.size() && data[end] == '\r') ++end;
    if (end < data.size() && data[end] == '\n') ++end;
    return std::make_pair(begin, end);
  }
  return std::nullopt;
}

std::string utf8_of(QPDFObjectHandle value) {
  if (!value.isString()) return {};
  std::string text = value.getUTF8Value();
  std::string out;  // CRLF·CR → LF (엔진 widget_info 와 같다)
  for (std::size_t i = 0; i < text.size(); ++i) {
    if (text[i] == '\r') {
      out += '\n';
      if (i + 1 < text.size() && text[i + 1] == '\n') ++i;
    } else {
      out += text[i];
    }
  }
  return out;
}

std::vector<FormTarget> collect_form_targets(QPDF& q, const std::vector<std::string>& fields) {
  const std::set<std::string> wanted(fields.begin(), fields.end());
  std::vector<FormTarget> targets;
  QPDFAcroFormDocumentHelper forms(q);
  if (!forms.hasAcroForm()) return targets;
  std::map<QPDFObjGen, std::size_t> seen;  // AP 스트림 → targets index (공유 스트림 감지)
  std::set<QPDFObjGen> shared;
  for (QPDFPageObjectHelper& page : QPDFPageDocumentHelper(q).getAllPages()) {
    for (QPDFAnnotationObjectHelper& annot : forms.getWidgetAnnotationsForPage(page)) {
      QPDFFormFieldObjectHelper field = forms.getFieldForAnnotation(annot);
      if (field.isNull()) continue;
      const std::string name = field.getFullyQualifiedName();
      if (!wanted.contains(name)) continue;
      const std::string type = field.getFieldType();
      const int flags = field.getFlags();
      const bool text = type == "/Tx";
      const bool combo = type == "/Ch" && (flags & ff_ch_combo) != 0;
      if (!text && !combo) continue;
      if (text && (flags & (ff_tx_password | ff_tx_rich_text)) != 0) continue;  // `*` · 리치 텍스트
      QPDFObjectHandle stream = annot.getAppearanceStream("/N");
      if (!stream.isStream()) continue;
      QPDFObjectHandle bbox = stream.getDict().getKey("/BBox");
      if (!bbox.isRectangle()) continue;
      const QPDFObjectHandle::Rectangle box = bbox.getArrayAsRectangle();
      FormTarget target;
      FormAppearanceRequest& r = target.request;
      r.field = name;
      r.value = utf8_of(field.getValue());
      if (combo) {  // /Opt [(내보내기) (표시)] 쌍이면 표시 문자열을 그린다
        QPDFObjectHandle opt = field.getInheritableFieldValue("/Opt");
        if (opt.isArray()) {
          for (QPDFObjectHandle item : opt.aitems()) {
            if (item.isArray() && item.getArrayNItems() >= 2 &&
                utf8_of(item.getArrayItem(0)) == r.value) {
              r.value = utf8_of(item.getArrayItem(1));
              break;
            }
          }
        }
      }
      if (r.value.empty()) continue;
      // 대상: PDFium 이 비임베딩 CJK 대체로 그린 AP, 또는 단순 글꼴로 못 그리는 값인데 AP 에 복합
      // 글꼴이 없는 것(같은 이름의 다른 쪽 위젯은 PDFium 이 AP 를 다시 만들지 않아 옛 값이 남는다).
      // 문서가 넣어 둔 임베딩 복합 글꼴 AP 는 건드리지 않는다
      const ApFonts fonts = ap_fonts(stream);
      if (!fonts.unembedded_type0 && (fonts.any_type0 || !needs_composite_font(r.value))) continue;
      r.origin_x = std::min(box.llx, box.urx);
      r.origin_y = std::min(box.lly, box.ury);
      r.width = std::abs(box.urx - box.llx);
      r.height = std::abs(box.ury - box.lly);
      // /DA·/Q 는 위젯 사전이 먼저, 없으면 필드 상속 → /AcroForm (PDFium CPDF_FormControl 과 같다).
      // /MaxLen 은 필드 상속이 먼저, 없으면 위젯 (CPDF_FormField::GetMaxLen)
      QPDFObjectHandle widget = annot.getObjectHandle();
      r.inset = border_inset(widget);
      r.color_ops = "0 g";
      const QPDFObjectHandle widget_da = widget.getKey("/DA");
      parse_default_appearance(
          widget_da.isString() ? widget_da.getUTF8Value() : field.getDefaultAppearance(),
          r.font_size, r.color_ops);
      const QPDFObjectHandle widget_q = widget.getKey("/Q");
      r.quadding = std::clamp(
          widget_q.isInteger() ? static_cast<int>(widget_q.getIntValue()) : field.getQuadding(), 0,
          2);
      r.multiline = text && (flags & ff_tx_multiline) != 0;
      QPDFObjectHandle max_len = field.getInheritableFieldValue("/MaxLen");
      if (!max_len.isInteger()) max_len = widget.getKey("/MaxLen");
      r.max_len = max_len.isInteger() ? static_cast<int>(max_len.getIntValue()) : 0;
      r.comb = text && !r.multiline && (flags & ff_tx_comb) != 0 && r.max_len > 0;
      target.stream = stream;
      const QPDFObjGen og = stream.getObjGen();
      if (og.isIndirect()) {
        if (seen.contains(og)) {
          shared.insert(og);
          continue;
        }
        seen.emplace(og, targets.size());
      }
      targets.push_back(std::move(target));
    }
  }
  // 두 위젯이 같은 AP 스트림을 쓰면 하나의 본문으로 둘을 그릴 수 없다 — 둘 다 PDFium 것으로 둔다
  std::erase_if(targets,
                [&](const FormTarget& t) { return shared.contains(t.stream.getObjGen()); });
  return targets;
}

QPDFObjectHandle make_embedded_font(QPDF& q, const FormAppearanceFont& font) {
  using H = QPDFObjectHandle;
  H file = q.newStream(std::string(font.font_file.begin(), font.font_file.end()));
  file.getDict().replaceKey("/Length1",
                            H::newInteger(static_cast<long long>(font.font_file.size())));
  H bbox = H::newArray();
  for (int v : font.bbox) bbox.appendItem(H::newInteger(v));
  H descriptor = H::newDictionary();
  descriptor.replaceKey("/Type", H::newName("/FontDescriptor"));
  descriptor.replaceKey("/FontName", H::newName("/" + font.base_font));
  descriptor.replaceKey("/Flags", H::newInteger(4));  // Symbolic (Identity 인코딩)
  descriptor.replaceKey("/FontBBox", bbox);
  descriptor.replaceKey("/ItalicAngle", H::newInteger(0));
  descriptor.replaceKey("/Ascent", H::newInteger(font.ascent));
  descriptor.replaceKey("/Descent", H::newInteger(font.descent));
  descriptor.replaceKey("/CapHeight", H::newInteger(font.cap_height));
  descriptor.replaceKey("/StemV", H::newInteger(80));
  descriptor.replaceKey("/FontFile2", file);
  H widths = H::newArray();
  for (const auto& [cid, w] : font.widths) {
    widths.appendItem(H::newInteger(cid));
    widths.appendItem(H::newArray({H::newInteger(w)}));
  }
  H info = H::newDictionary();
  info.replaceKey("/Registry", H::newString("Adobe"));
  info.replaceKey("/Ordering", H::newString("Identity"));
  info.replaceKey("/Supplement", H::newInteger(0));
  H cid = H::newDictionary();
  cid.replaceKey("/Type", H::newName("/Font"));
  cid.replaceKey("/Subtype", H::newName("/CIDFontType2"));
  cid.replaceKey("/BaseFont", H::newName("/" + font.base_font));
  cid.replaceKey("/CIDSystemInfo", info);
  cid.replaceKey("/FontDescriptor", q.makeIndirectObject(descriptor));
  cid.replaceKey("/DW", H::newInteger(1000));
  cid.replaceKey("/W", widths);
  cid.replaceKey("/CIDToGIDMap", H::newName("/Identity"));
  H type0 = H::newDictionary();
  type0.replaceKey("/Type", H::newName("/Font"));
  type0.replaceKey("/Subtype", H::newName("/Type0"));
  type0.replaceKey("/BaseFont", H::newName("/" + font.base_font));
  type0.replaceKey("/Encoding", H::newName("/Identity-H"));
  type0.replaceKey("/DescendantFonts", H::newArray({q.makeIndirectObject(cid)}));
  type0.replaceKey("/ToUnicode", q.newStream(font.to_unicode));
  return q.makeIndirectObject(type0);
}

// 빌더로 본문을 만들어 AP 를 고친다. 고친 위젯 수
int embed_form_appearances(QPDF& q, const std::vector<std::string>& fields,
                           const FormAppearanceBuilder& builder) {
  std::vector<FormTarget> targets = collect_form_targets(q, fields);
  if (targets.empty()) return 0;
  std::vector<FormAppearanceRequest> requests;
  requests.reserve(targets.size());
  for (const FormTarget& t : targets) requests.push_back(t.request);
  Result<FormAppearancePlan> plan = builder.build(requests);
  if (!plan || plan->bodies.empty()) return 0;
  const std::string resource = "/" + std::string(kFormAppearanceFont);
  std::optional<QPDFObjectHandle> font;  // 하나라도 바꿀 때만 만든다
  int replaced = 0;
  for (const FormAppearanceBody& body : plan->bodies) {
    if (body.request >= targets.size()) continue;
    QPDFObjectHandle stream = targets[body.request].stream;
    std::string data;
    try {
      std::shared_ptr<Buffer> buffer = stream.getStreamData(qpdf_dl_all);
      if (buffer == nullptr) continue;
      data.assign(reinterpret_cast<const char*>(buffer->getBuffer()), buffer->getSize());
    } catch (const std::exception&) {
      continue;  // 풀 수 없는 스트림은 PDFium AP 그대로
    }
    const auto range = tx_body_range(data);
    if (!range) continue;
    data.replace(range->first, range->second - range->first, body.content);
    if (!font) font = make_embedded_font(q, plan->font);
    QPDFObjectHandle dict = stream.getDict();
    QPDFObjectHandle resources = dict.getKey("/Resources");
    resources =
        resources.isDictionary() ? resources.shallowCopy() : QPDFObjectHandle::newDictionary();
    QPDFObjectHandle fonts = QPDFObjectHandle::newDictionary();
    if (QPDFObjectHandle old = resources.getKey("/Font"); old.isDictionary()) {
      for (const auto& [name, f] : old.ditems())  // 비임베딩 대체와 옛 서브셋은 뺀다
        if (name != resource && !is_unembedded_type0(f)) fonts.replaceKey(name, f);
    }
    fonts.replaceKey(resource, *font);
    resources.replaceKey("/Font", fonts);
    dict.replaceKey("/Resources", resources);
    stream.replaceStreamData(data, QPDFObjectHandle::newNull(), QPDFObjectHandle::newNull());
    ++replaced;
  }
  return replaced;
}

}  // namespace

Result<JobReport> QpdfTools::rewrite(const std::filesystem::path& input,
                                     const std::filesystem::path& output, std::string_view password,
                                     const RewriteOptions& options) {
  std::error_code ec;
  if (!std::filesystem::exists(input, ec))
    return make_error(ErrorCode::kFileNotFound, "file not found: " + path_to_utf8(input));
  if (std::filesystem::exists(output, ec) && std::filesystem::equivalent(input, output, ec)) {
    return make_error(ErrorCode::kInvalidArgument, "output must differ from input");
  }
  const bool embed_forms = options.form_builder != nullptr && !options.form_fields.empty();
  if (!options.convert_cff_keys.empty() || embed_forms || options.security) {
    // 객체 모델 경로: 글꼴 사전을 고친 뒤 쓴다. QPDFWriter 는 트레일러에서 닿는 객체만 쓰므로
    // 미참조 폐기는 같다
    try {
      QPDF q;
      q.setSuppressWarnings(true);
      const std::string pw(password);
      q.processFile(path_to_utf8(input).c_str(), pw.empty() ? nullptr : pw.c_str());
      JobReport report;
      report.converted_fonts = convert_cff_fonts(q, options.convert_cff_keys);
      // 폼 구조 예외는 아래 catch 로 — 일부만 바꾼 재작성본을 쓰지 않고 PDFium 산출물로 저장한다
      if (embed_forms)
        report.form_appearances =
            embed_form_appearances(q, options.form_fields, *options.form_builder);
      QPDFWriter w(q, path_to_utf8(output).c_str());
      w.setObjectStreamMode(qpdf_o_preserve);
      w.setPreserveEncryption(!options.security);
      if (options.security && options.security->encrypted()) {  // (#181) 평문이면 매개변수 없음
        const DocumentSecurity& s = *options.security;
        const SecurityPermissions& p = s.permissions;
        const qpdf_r3_print_e print = p.print == PrintPermission::kFull            ? qpdf_r3p_full
                                      : p.print == PrintPermission::kLowResolution ? qpdf_r3p_low
                                                                                   : qpdf_r3p_none;
        w.setR6EncryptionParameters(s.user_password.c_str(), s.effective_owner().c_str(),
                                    /*allow_accessibility=*/true, p.copy, p.assemble, p.annotate,
                                    p.fill_forms, p.modify, print, /*encrypt_metadata_aes=*/true);
      }
      w.write();
      report.security_applied = options.security.has_value();
      for (const auto& warning : q.getWarnings()) report.warnings.push_back(warning.what());
      return report;
    } catch (const std::exception& e) {
      const std::string text = e.what();
      if (is_password_error(text)) return make_error(ErrorCode::kPasswordRequired, text);
      return make_error(ErrorCode::kJobFailed, text);
    }
  }
  std::string json = "{\"inputFile\": " + json_path(input);
  if (!password.empty()) json += ", \"password\": " + json_string(password);
  // decrypt 를 넣지 않으면 입력의 암호화가 그대로 유지된다 (병합·분할과 다르다 — 저장 검증은 같은
  // 암호로 다시 연다)
  json += ", \"outputFile\": " + json_path(output) + ", \"objectStreams\": \"preserve\"}";
  return run_job(json, {});
}

Result<FontCensus> QpdfTools::font_census(const std::filesystem::path& file,
                                          std::string_view password) {
  try {
    QPDF q;
    q.setSuppressWarnings(true);
    const std::string pw(password);
    q.processFile(path_to_utf8(file).c_str(), pw.empty() ? nullptr : pw.c_str());
    FontCensus census;
    for (auto& oh : q.getAllObjects()) {
      if (!oh.isDictionaryOfType("/Font")) continue;
      try {
        if (oh.getKey("/Subtype").isNameAndEquals("/CIDFontType2")) ++census.cid_type2;
        if (oh.getKey("/Subtype").isNameAndEquals("/CIDFontType0")) ++census.cid_type0;
        if (oh.hasKey("/CIDToGIDMap")) ++census.cid_to_gid_maps;
        const QPDFObjectHandle subtype = oh.getKey("/Subtype");
        const bool cid_font =
            subtype.isNameAndEquals("/CIDFontType0") || subtype.isNameAndEquals("/CIDFontType2");
        if (cid_font || subtype.isNameAndEquals("/Type0")) {
          if (QPDFObjectHandle base = oh.getKey("/BaseFont"); base.isName())
            census.names.push_back(base.getName().substr(1));
        }
        QPDFObjectHandle desc = oh.getKey("/FontDescriptor");
        if (!desc.isDictionary()) continue;
        if (QPDFObjectHandle name = desc.getKey("/FontName"); cid_font && name.isName())
          census.names.push_back(name.getName().substr(1));
        if (QPDFObjectHandle f2 = desc.getKey("/FontFile2"); f2.isStream()) {
          auto data = f2.getStreamData(qpdf_dl_all);
          if (data != nullptr && data->getSize() >= 4 &&
              std::memcmp(data->getBuffer(), "OTTO", 4) == 0)
            ++census.fontfile2_otto;
        }
        if (QPDFObjectHandle f3 = desc.getKey("/FontFile3");
            f3.isStream() && f3.getDict().getKey("/Subtype").isNameAndEquals("/OpenType")) {
          ++census.fontfile3_opentype;
          auto data = f3.getStreamData(qpdf_dl_all);
          if (data != nullptr) {
            const auto info = detail::inspect_cff_charset(
                std::span<const std::uint8_t>(data->getBuffer(), data->getSize()));
            if (info && info->cid_keyed && !info->identity) census.charsets_identity = false;
          }
        }
      } catch (const std::exception&) {
        continue;  // 풀 수 없는 글꼴 스트림은 세지 않는다
      }
    }
    return census;
  } catch (const std::exception& e) {
    const std::string text = e.what();
    if (is_password_error(text)) return make_error(ErrorCode::kPasswordRequired, text);
    return make_error(ErrorCode::kJobFailed, text);
  }
}

Result<int> QpdfTools::page_count(const std::filesystem::path& file, std::string_view password) {
  auto q = open_for_query(file, password);
  if (!q) return std::unexpected(q.error());
  const int n = qpdf_get_num_pages(q->get());
  if (n < 0 || qpdf_has_error(q->get()))
    return make_error(ErrorCode::kInvalidFormat, "cannot count pages");
  return n;
}

Result<int> QpdfTools::direct_annotation_count(const std::filesystem::path& file,
                                               std::string_view password) {
  auto q = open_for_query(file, password);
  if (!q) return std::unexpected(q.error());
  qpdf_data data = q->get();
  const int pages = qpdf_get_num_pages(data);
  if (pages < 0) return make_error(ErrorCode::kJobFailed, "cannot read pages");
  int direct = 0;
  for (int i = 0; i < pages; ++i) {
    const qpdf_oh page = qpdf_get_page_n(data, static_cast<std::size_t>(i));
    if (!qpdf_oh_has_key(data, page, "/Annots")) continue;
    const qpdf_oh annots = qpdf_oh_get_key(data, page, "/Annots");
    if (!qpdf_oh_is_array(data, annots)) continue;
    const int count = qpdf_oh_get_array_n_items(data, annots);
    for (int k = 0; k < count; ++k) {
      const qpdf_oh item = qpdf_oh_get_array_item(data, annots, k);
      if (qpdf_oh_is_dictionary(data, item) && !qpdf_oh_is_indirect(data, item)) ++direct;
    }
  }
  if (qpdf_has_error(data)) return make_error(ErrorCode::kJobFailed, "cannot read annotations");
  return direct;
}

Result<bool> QpdfTools::allows_extraction(const std::filesystem::path& file,
                                          std::string_view password) {
  auto q = open_for_query(file, password);
  if (!q) return std::unexpected(q.error());
  return qpdf_allow_extract_all(q->get()) != 0;
}

Result<PasswordAccess> QpdfTools::password_access(const std::filesystem::path& file,
                                                  std::string_view password) {
  std::error_code ec;
  if (!std::filesystem::exists(file, ec))
    return make_error(ErrorCode::kFileNotFound, "file not found: " + path_to_utf8(file));
  try {
    QPDF q;
    q.setSuppressWarnings(true);
    const std::string pw(password);
    q.processFile(path_to_utf8(file).c_str(), pw.empty() ? nullptr : pw.c_str());
    PasswordAccess access;
    access.encrypted = q.isEncrypted();
    access.owner = !access.encrypted || q.ownerPasswordMatched();
    return access;
  } catch (const std::exception& e) {
    const std::string what = e.what();
    return make_error(
        is_password_error(what) ? ErrorCode::kPasswordRequired : ErrorCode::kJobFailed,
        "qpdf: " + what);
  }
}

// ---- 콘텐츠 스트림 수술 (#65) ----
namespace {

bool non_empty_show(const std::string& op, const std::vector<QPDFObjectHandle>& operands) {
  if (operands.empty()) return false;
  const QPDFObjectHandle& last = operands.back();
  if (op == "TJ") {
    if (!last.isArray()) return false;
    for (auto& item : last.getArrayAsVector()) {
      if (item.isString() && !item.getStringValue().empty()) return true;
    }
    return false;
  }
  return last.isString() && !last.getStringValue().empty();
}

struct ContentOp {
  std::string name;
  std::size_t start = 0;  // 첫 피연산자(없으면 연산자) 바이트 위치
  std::size_t end = 0;
  std::vector<QPDFObjectHandle> operands;
};

// parseContentStream 콜백: 연산자마다 바이트 범위와 피연산자를 모은다
struct CollectOps : QPDFObjectHandle::ParserCallbacks {
  std::vector<ContentOp> ops;
  std::vector<QPDFObjectHandle> pending;
  std::size_t pending_start = 0;
  bool has_pending = false;
  void handleObject(QPDFObjectHandle obj, size_t offset, size_t length) override {
    if (obj.isOperator()) {
      ContentOp op;
      op.name = obj.getOperatorValue();
      op.start = has_pending ? pending_start : offset;
      op.end = offset + length;
      op.operands = std::move(pending);
      ops.push_back(std::move(op));
      pending.clear();
      has_pending = false;
    } else {
      if (!has_pending) pending_start = offset;
      has_pending = true;
      pending.push_back(obj);
    }
  }
  bool dangling =
      false;  // 스트림이 피연산자만 남긴 채 끝났다 (연산자가 다음 스트림에) — 순번을 믿을 수 없다
  void handleEOF() override { dangling = has_pending; }
};

bool is_show_op(const std::string& n) {
  return n == "Tj" || n == "TJ" || n == "'" || n == "\"";
}
bool sets_text_line(const std::string& n) {
  return n == "Td" || n == "TD" || n == "Tm" || n == "T*" || n == "'" || n == "\"" || n == "BT";
}

// data 에서 ordinals(비어 있지 않은 표시 연산자 순번)의 연산자만 지운 바이트. 지운 자리는 공백,
// '→T*, "→Tw Tc T*. 쪽 콘텐츠가 여러 스트림이면 이어 붙인 바이트에서 한 번에 센다 (#81)
// 바이트 범위 치환 목록. 쪽 콘텐츠가 여러 스트림이면 이어 붙인 바이트에서 연산자를 세고(PDFium 과
// 같은 규칙 — Word·LiveCycle 은 피연산자와 연산자 사이에서 스트림을 나눈다, #81) 치환은 스트림마다
// 그 범위 조각에 적용한다
struct ContentEdit {
  std::size_t start = 0;
  std::size_t end = 0;
  std::string text;  // 범위를 지운 자리에 넣을 글 (범위가 끝나는 스트림에)
};
struct RewriteResult {
  std::vector<ContentEdit> edits;
  int show_ops = 0;
  bool dangling = false;
};

// data[from, to) 에 치환을 적용한 결과. 범위가 조각을 넘어가면 조각 안 부분만 지우고 text 는 끝나는
// 조각에만 넣는다
std::string apply_edits(const std::string& data, const std::vector<ContentEdit>& edits,
                        std::size_t from, std::size_t to, bool* changed) {
  std::string out;
  std::size_t pos = from;
  for (const ContentEdit& e : edits) {
    if (e.end <= from || e.start >= to) continue;
    const std::size_t cut_start = std::max(e.start, from), cut_end = std::min(e.end, to);
    if (cut_start > pos) out.append(data, pos, cut_start - pos);
    if (e.end <= to) out += e.text;
    pos = cut_end;
    if (changed != nullptr) *changed = true;
  }
  if (pos < to) out.append(data, pos, to - pos);
  return out;
}
// fit 대상 연산자를 `[<c1> k <c2> … <cn>] TJ` 로 (PDFium 생성기 형태 `[<hex>] TJ` 만). 형태가
// 다르면 nullopt
// fit 대상 표시 연산자(Tj/TJ)를 `<cs> Tc <원래 피연산자와 연산자> 0 Tc` 로. 피연산자 바이트는
// 그대로 둔다
std::optional<std::string> fitted_operands(const ContentOp& op, std::string_view op_bytes,
                                           const ShowOpFit& fit) {
  if ((op.name != "TJ" && op.name != "Tj") || op.operands.empty()) return std::nullopt;
  // 숫자는 로캘과 무관하게 (snprintf 는 LC_NUMERIC 을 따라 "1,50" 이 될 수 있다 — 리뷰 W1)
  const std::string number = QPDFObjectHandle::newReal(fit.char_space, 3).unparse();
  return number + " Tc " + std::string(op_bytes) + " 0 Tc";
}

RewriteResult rewrite_content(QPDF& owner, const std::string& data, const std::set<int>& ordinals,
                              int ordinal_base, int& needs_displacement,
                              std::vector<std::string>* do_names,
                              const std::vector<ShowOpFit>& fits = {}, int* fitted = nullptr,
                              int* already = nullptr) {
  CollectOps c;
  auto stream = QPDFObjectHandle::newStream(
      &owner, data);  // 파서용 임시 객체 (트레일러에서 닿지 않아 쓰이진 않는다)
  QPDFObjectHandle::parseContentStream(stream, &c);
  RewriteResult r;
  r.dangling = c.dangling;
  std::vector<int> ordinal_of(c.ops.size(), -1);
  int n = ordinal_base;  // 쪽 콘텐츠가 여러 스트림이면 순번은 스트림을 이어서 센다
  for (std::size_t i = 0; i < c.ops.size(); ++i) {
    if (is_show_op(c.ops[i].name) && non_empty_show(c.ops[i].name, c.ops[i].operands))
      ordinal_of[i] = n++;
    if (do_names != nullptr && c.ops[i].name == "Do" && !c.ops[i].operands.empty() &&
        c.ops[i].operands.back().isName()) {
      do_names->push_back(c.ops[i].operands.back().getName());
    }
  }
  r.show_ops = n - ordinal_base;
  // 연산자 시점의 유효 Tc (텍스트 상태는 BT/ET 를 넘어 유지되고 q/Q 로 저장·복원된다) — fit 의 멱등
  // 판정용 (#87)
  std::vector<double> tc_at(c.ops.size(), 0.0);
  if (!fits.empty()) {
    double tc = 0.0;
    std::vector<double> saved;
    const auto number = [](const QPDFObjectHandle& h, double fallback) {
      return h.isNumber() ? h.getNumericValue() : fallback;
    };
    for (std::size_t i = 0; i < c.ops.size(); ++i) {
      tc_at[i] = tc;  // 표시 연산자 자신이 바꾸는 값(")은 그 글자에 적용되지만 fit 대상이 아니다
      const ContentOp& op = c.ops[i];
      if (op.name == "q") {
        saved.push_back(tc);
      } else if (op.name == "Q") {
        tc = saved.empty() ? 0.0 : saved.back();
        if (!saved.empty()) saved.pop_back();
      } else if (op.name == "Tc" && !op.operands.empty()) {
        tc = number(op.operands.back(), tc);
      } else if (op.name == "\"" && op.operands.size() >= 3) {
        tc = number(op.operands[op.operands.size() - 2], tc);
      }
    }
  }
  // 앞 스트림에서 넘어온 밀림 검사: 이 스트림 첫머리에서 ET·위치 연산자 전에 남는 표시 연산자가
  // 오면 밀린다
  auto follower_shifts = [&](std::size_t from) {
    for (std::size_t k = from; k < c.ops.size(); ++k) {
      const std::string& nm = c.ops[k].name;
      if (nm == "ET" || sets_text_line(nm)) return false;  // 끝남
      if ((nm == "Tj" || nm == "TJ") && ordinal_of[k] >= 0 && !ordinals.count(ordinal_of[k]))
        return true;  // 밀림
    }
    return false;  // 콘텐츠 끝 (ET 없이 끝난 BT 는 그릴 글자가 없다)
  };
  for (std::size_t i = 0; i < c.ops.size(); ++i) {
    if (ordinal_of[i] < 0) continue;
    if (!ordinals.count(ordinal_of[i])) {
      const auto fit = std::find_if(fits.begin(), fits.end(),
                                    [&](const ShowOpFit& f) { return f.ordinal == ordinal_of[i]; });
      if (fit == fits.end()) continue;
      if (std::abs(tc_at[i] - fit->char_space) < 1e-3) {
        if (already != nullptr) ++*already;
        continue;
      }
      const auto replaced = fitted_operands(
          c.ops[i], std::string_view(data).substr(c.ops[i].start, c.ops[i].end - c.ops[i].start),
          *fit);
      if (!replaced) continue;  // 예상 형태가 아니면 자간만 건너뛴다 (수정은 성공)
      r.edits.push_back({c.ops[i].start, c.ops[i].end, *replaced});
      if (fitted != nullptr) ++*fitted;
      continue;
    }
    const ContentOp& op = c.ops[i];
    std::string text = " ";
    if (op.name == "'") {
      text = " T* ";
    } else if (op.name == "\"") {
      // aw ac string " : 마지막 세 피연산자 (PDFium 도 끝에서 센다). 줄 이동은 피연산자가 모자라도
      // 일어난다
      const std::size_t m = op.operands.size();
      text.clear();
      if (m >= 3)
        text += " " + op.operands[m - 3].unparse() + " Tw " + op.operands[m - 2].unparse() + " Tc";
      text += " T* ";
    }
    r.edits.push_back({op.start, op.end, text});
    // 같은 BT 안에서 다음 표시 연산자가 줄 위치 연산자 없이 이어지면 그 글자가 밀린다 (Tj/TJ 는 줄
    // 행렬을 바꾸지 않는다)
    if (follower_shifts(i + 1)) ++needs_displacement;
  }
  return r;
}

std::string stream_bytes(QPDFObjectHandle h) {
  auto buf = h.getStreamData(qpdf_dl_all);
  return {reinterpret_cast<const char*>(buf->getBuffer()), buf->getSize()};
}

}  // namespace

Result<SurgeryReport> QpdfTools::remove_text_show_ops(const std::vector<std::uint8_t>& in,
                                                      std::string_view password, int page_index,
                                                      const ShowOpSurgery& ops) {
  SurgeryReport report;
  try {
    QPDF q;
    q.setSuppressWarnings(true);
    const std::string pw(password);
    q.processMemoryFile("document", reinterpret_cast<const char*>(in.data()), in.size(),
                        pw.empty() ? nullptr : pw.c_str());
    auto pages = QPDFPageDocumentHelper(q).getAllPages();
    if (page_index < 0 || page_index >= static_cast<int>(pages.size())) {
      return make_error(ErrorCode::kInvalidArgument, "page index out of range");
    }
    QPDFPageObjectHelper& page = pages[static_cast<std::size_t>(page_index)];
    // /Contents 가 배열이면 스트림마다 따로 다룬다 — 하나로 합치면 PDFium 이 뒤의 편집에서 원본
    // 스트림까지 다시 쓴다(손실)
    std::vector<QPDFObjectHandle> streams;
    QPDFObjectHandle contents = page.getObjectHandle().getKey("/Contents");
    if (contents.isArray()) {
      for (auto& item : contents.getArrayAsVector()) {
        if (item.isStream()) streams.push_back(item);
      }
    } else if (contents.isStream()) {
      streams.push_back(contents);
    }
    std::vector<std::string> do_names;
    std::vector<ShowOpFit> page_fits;
    for (const auto& f : ops.fits) {
      if (f.container < 0) page_fits.push_back(f);
    }
    // 스트림을 개행으로 이어 붙여 한 번에 파싱한다(규격: 배열 스트림은 사이에 공백이 있는 것처럼
    // 읽는다). 치환은 스트림마다 자기 범위 조각에만 적용해 파일에는 스트림이 그대로 남는다 — 합쳐
    // 쓰면 PDFium 이 뒤 편집에서 원본까지 다시 쓴다
    std::string joined;
    std::vector<std::pair<std::size_t, std::size_t>> segments;  // 스트림 k 의 [from, to)
    for (QPDFObjectHandle& stream : streams) {
      if (!joined.empty()) joined += '\n';
      const std::string data = stream_bytes(stream);
      segments.emplace_back(joined.size(), joined.size() + data.size());
      joined += data;
    }
    RewriteResult r = rewrite_content(q, joined, ops.page_ordinals, 0, report.needs_displacement,
                                      &do_names, page_fits, &report.fitted, &report.already_fitted);
    if (r.dangling)
      return make_error(ErrorCode::kUnsupported, "content stream ends inside an operator");
    for (std::size_t k = 0; k < streams.size(); ++k) {
      bool changed = false;
      const std::string out =
          apply_edits(joined, r.edits, segments[k].first, segments[k].second, &changed);
      if (changed)
        streams[k].replaceStreamData(out, QPDFObjectHandle::newNull(), QPDFObjectHandle::newNull());
    }
    report.page_show_ops = r.show_ops;
    if (!ops.form_ordinals.empty()) {
      // /Resources 는 /Pages 트리에서 상속될 수 있다
      QPDFObjectHandle resources = page.getAttribute("/Resources", false);
      QPDFObjectHandle xobjects =
          resources.isDictionary() ? resources.getKey("/XObject") : QPDFObjectHandle::newNull();
      std::vector<QPDFObjectHandle> forms;  // 쪽의 Form Do 순서 (이미지 Do 제외)
      for (const std::string& name : do_names) {
        QPDFObjectHandle x =
            xobjects.isDictionary() ? xobjects.getKey(name) : QPDFObjectHandle::newNull();
        if (x.isStream() && x.getDict().getKey("/Subtype").isNameAndEquals("/Form"))
          forms.push_back(x);
      }
      for (const auto& [form_index, ordinals] : ops.form_ordinals) {
        if (form_index < 0 || form_index >= static_cast<int>(forms.size())) {
          return make_error(ErrorCode::kInvalidArgument, "form index out of range");
        }
        QPDFObjectHandle form = forms[static_cast<std::size_t>(form_index)];
        // 같은 Form 을 쓰는 "사용자"(쪽, 또는 자원을 가진 스트림 — 다른 Form·주석 외형·패턴)가 둘
        // 이상이거나 이 쪽이 두 번 그리면 수술이 그쪽까지 바꾼다 → 거절 (호출자). 쪽의 /Resources
        // 는 대개 직접 사전이라 객체 순회로는 안 보인다 → 쪽은 따로 센다
        const auto uses_form = [&](QPDFObjectHandle resources) {
          if (!resources.isDictionary()) return false;
          QPDFObjectHandle xo = resources.getKey("/XObject");
          if (!xo.isDictionary()) return false;
          for (const auto& [key, value] : xo.ditems()) {
            if (value.isIndirect() && form.isIndirect() && value.getObjGen() == form.getObjGen())
              return true;
          }
          return false;
        };
        int users = 0;
        for (QPDFPageObjectHelper& other : pages) {
          if (uses_form(other.getAttribute("/Resources", false))) ++users;
        }
        for (QPDFObjectHandle& object : q.getAllObjects()) {
          if (!object.isStream()) continue;  // Form·외형·패턴 스트림의 자원 (쪽은 위에서 셌다)
          if (uses_form(object.getDict().getKey("/Resources"))) ++users;
        }
        int drawn_here = 0;
        for (const QPDFObjectHandle& f : forms) {
          if (f.isIndirect() && form.isIndirect() && f.getObjGen() == form.getObjGen())
            ++drawn_here;
        }
        if (users > 1 || drawn_here > 1) ++report.shared_forms;
        const std::string form_data = stream_bytes(form);
        RewriteResult fr =
            rewrite_content(q, form_data, ordinals, 0, report.needs_displacement, nullptr);
        if (fr.dangling)
          return make_error(ErrorCode::kUnsupported, "content stream ends inside an operator");
        report.form_show_ops[form_index] = fr.show_ops;
        bool changed = false;
        const std::string out = apply_edits(form_data, fr.edits, 0, form_data.size(), &changed);
        if (changed)
          form.replaceStreamData(out, QPDFObjectHandle::newNull(), QPDFObjectHandle::newNull());
      }
    }
    QPDFWriter w(q);
    w.setOutputMemory();
    w.setPreserveEncryption(true);
    w.setObjectStreamMode(qpdf_o_preserve);
    w.write();
    auto result = w.getBufferSharedPointer();
    report.bytes.assign(result->getBuffer(), result->getBuffer() + result->getSize());
  } catch (const std::exception& e) {
    return make_error(ErrorCode::kJobFailed, std::string("qpdf: ") + e.what());
  }
  return report;
}

// ---- 렌더 위험 검사 (#121) ----
namespace {

constexpr int kHazardMaxDepth = 8;

struct HazardScan {
  std::unordered_map<int, RenderHazard> best;  // 쪽 → 가장 큰 위험
  std::set<QPDFObjGen> visited;                // 간접 객체 방문 집합 (순환·중복 방지)
};

double number_or(QPDFObjectHandle h, double fallback) {
  return h.isNumber() ? h.getNumericValue() : fallback;
}

// 타일링 패턴 사전 → 쪽당 추정 타일 수. XStep/YStep 이 0·없음이면 BBox 크기(규격 8.7.3.1)
std::optional<RenderHazard> judge_pattern(QPDFObjectHandle dict, int page, double page_area) {
  double xstep = number_or(dict.getKey("/XStep"), 0.0);
  double ystep = number_or(dict.getKey("/YStep"), 0.0);
  QPDFObjectHandle bbox = dict.getKey("/BBox");
  if (bbox.isArray() && bbox.getArrayNItems() == 4) {
    const double bw =
        std::abs(number_or(bbox.getArrayItem(2), 0.0) - number_or(bbox.getArrayItem(0), 0.0));
    const double bh =
        std::abs(number_or(bbox.getArrayItem(3), 0.0) - number_or(bbox.getArrayItem(1), 0.0));
    if (xstep == 0.0) xstep = bw;
    if (ystep == 0.0) ystep = bh;
  }
  double det = 1.0;
  QPDFObjectHandle m = dict.getKey("/Matrix");
  if (m.isArray() && m.getArrayNItems() == 6) {
    const double a = number_or(m.getArrayItem(0), 1.0), b = number_or(m.getArrayItem(1), 0.0);
    const double c = number_or(m.getArrayItem(2), 0.0), d = number_or(m.getArrayItem(3), 1.0);
    det = std::abs(a * d - b * c);
  }
  const double cell = std::abs(xstep * ystep) * det;
  RenderHazard hazard;
  hazard.page = page;
  if (!(cell > 0.0) || !std::isfinite(cell)) {
    hazard.kind = RenderHazardKind::kTilingPatternDegenerate;
    hazard.estimate = 0.0;
    hazard.detail = "page " + std::to_string(page + 1) + ": degenerate tiling pattern (XStep " +
                    std::to_string(xstep) + ", YStep " + std::to_string(ystep) + ")";
    return hazard;
  }
  const double tiles = page_area / cell;
  if (!std::isfinite(tiles) || tiles > kMaxPatternTilesPerPage) {
    char buf[160];
    std::snprintf(buf, sizeof buf,
                  "page %d: tiling pattern needs about %.3g tiles per page (XStep %g, YStep %g)",
                  page + 1, tiles, xstep, ystep);
    hazard.kind = RenderHazardKind::kTilingPatternTooDense;
    hazard.estimate = tiles;
    hazard.detail = buf;
    return hazard;
  }
  return std::nullopt;
}

void note_hazard(HazardScan& scan, const RenderHazard& h) {
  auto it = scan.best.find(h.page);
  if (it == scan.best.end()) {
    scan.best.emplace(h.page, h);
    return;
  }
  // degenerate 는 estimate 0 이지만 더 심각하므로 우선
  const bool worse = h.kind == RenderHazardKind::kTilingPatternDegenerate ||
                     (it->second.kind != RenderHazardKind::kTilingPatternDegenerate &&
                      h.estimate > it->second.estimate);
  if (worse) it->second = h;
}

// 간접 객체면 한 번만 들어간다. 직접 객체는 순환할 수 없으므로 항상 들어간다
bool enter_once(HazardScan& scan, QPDFObjectHandle h) {
  if (!h.isIndirect()) return true;
  return scan.visited.insert(h.getObjGen()).second;
}

void walk_resources(QPDFObjectHandle resources, int page, double page_area, int depth,
                    HazardScan& scan);

void walk_stream_resources(QPDFObjectHandle stream, int page, double page_area, int depth,
                           HazardScan& scan) {
  if (!stream.isStream() || !enter_once(scan, stream)) return;
  walk_resources(stream.getDict().getKey("/Resources"), page, page_area, depth + 1, scan);
}

void walk_resources(QPDFObjectHandle resources, int page, double page_area, int depth,
                    HazardScan& scan) {
  if (depth > kHazardMaxDepth || !resources.isDictionary() || !enter_once(scan, resources)) return;
  QPDFObjectHandle patterns = resources.getKey("/Pattern");
  if (patterns.isDictionary()) {
    for (const auto& [name, pattern] : patterns.ditems()) {
      QPDFObjectHandle dict = pattern.isStream() ? pattern.getDict() : pattern;
      if (!dict.isDictionary()) continue;
      if (number_or(dict.getKey("/PatternType"), 0.0) == 1.0) {
        if (auto h = judge_pattern(dict, page, page_area)) note_hazard(scan, *h);
      }
      // 패턴 셀 콘텐츠도 자원을 가진다 (패턴 안의 패턴·Form)
      walk_stream_resources(pattern, page, page_area, depth, scan);
    }
  }
  QPDFObjectHandle xobjects = resources.getKey("/XObject");
  if (xobjects.isDictionary()) {
    for (const auto& [name, x] : xobjects.ditems()) {
      if (x.isStream() && x.getDict().getKey("/Subtype").isNameAndEquals("/Form"))
        walk_stream_resources(x, page, page_area, depth, scan);
    }
  }
}

// 주석 외형(/AP /N: 스트림 또는 상태 사전)의 자원
void walk_annotations(QPDFObjectHandle page_dict, int page, double page_area, HazardScan& scan) {
  QPDFObjectHandle annots = page_dict.getKey("/Annots");
  if (!annots.isArray()) return;
  for (auto& annot : annots.getArrayAsVector()) {
    if (!annot.isDictionary()) continue;
    QPDFObjectHandle ap = annot.getKey("/AP");
    if (!ap.isDictionary()) continue;
    QPDFObjectHandle normal = ap.getKey("/N");
    if (normal.isStream()) {
      walk_stream_resources(normal, page, page_area, 0, scan);
    } else if (normal.isDictionary()) {
      for (const auto& [state, stream] : normal.ditems())
        walk_stream_resources(stream, page, page_area, 0, scan);
    }
  }
}

double media_box_area(QPDFPageObjectHelper& page) {
  QPDFObjectHandle box = page.getAttribute("/MediaBox", false);
  if (box.isArray() && box.getArrayNItems() == 4) {
    const double w =
        std::abs(number_or(box.getArrayItem(2), 0.0) - number_or(box.getArrayItem(0), 0.0));
    const double h =
        std::abs(number_or(box.getArrayItem(3), 0.0) - number_or(box.getArrayItem(1), 0.0));
    if (w > 0.0 && h > 0.0 && std::isfinite(w * h)) return w * h;
  }
  return 612.0 * 792.0;  // Letter
}

}  // namespace

namespace {

std::vector<RenderHazard> hazards_of(QPDF& q) {
  HazardScan scan;
  auto pages = QPDFPageDocumentHelper(q).getAllPages();
  for (std::size_t i = 0; i < pages.size(); ++i) {
    QPDFPageObjectHelper& page = pages[i];
    const int index = static_cast<int>(i);
    const double area = media_box_area(page);
    // 쪽마다 방문 집합을 새로 — 같은 Form 을 여러 쪽이 쓰면 쪽마다 판정해야 한다
    scan.visited.clear();
    walk_resources(page.getAttribute("/Resources", false), index, area, 0, scan);
    walk_annotations(page.getObjectHandle(), index, area, scan);
  }
  std::vector<RenderHazard> out;
  out.reserve(scan.best.size());
  for (auto& [page, hazard] : scan.best) out.push_back(hazard);
  std::sort(out.begin(), out.end(),
            [](const RenderHazard& a, const RenderHazard& b) { return a.page < b.page; });
  return out;
}

SignatureScan signatures_of(QPDF& q) {
  SignatureScan scan;
  QPDFObjectHandle root = q.getRoot();
  // AcroForm 이 없으면 도우미를 만들지 않는다 — 분석이 모든 쪽의 주석을 훑는다
  QPDFObjectHandle acro_form = root.getKey("/AcroForm");
  if (acro_form.isDictionary() && acro_form.getKey("/Fields").isArray()) {
    // getFormFields 는 /Fields 를 따라 말단 필드를 모은다(순환은 qpdf 가 막는다). getFieldType·
    // getValue 는 /FT·/V 상속을 본다
    QPDFAcroFormDocumentHelper acro(q);
    for (QPDFFormFieldObjectHelper& field : acro.getFormFields()) {
      if (field.getFieldType() != "/Sig") continue;
      if (field.getValue().isDictionary()) {
        ++scan.signed_fields;
      } else {
        ++scan.empty_fields;
      }
    }
  }
  QPDFObjectHandle perms = root.getKey("/Perms");
  if (perms.isDictionary()) {
    scan.doc_mdp = perms.hasKey("/DocMDP");
    scan.usage_rights = perms.hasKey("/UR3") || perms.hasKey("/UR");
  }
  return scan;
}

// 메모리의 문서를 qpdf 로 열어 fn(q) — 예외는 kPasswordRequired/kInvalidFormat
template <class Fn>
auto with_memory_document(const std::vector<std::uint8_t>& bytes, std::string_view password,
                          Fn&& fn) -> Result<decltype(fn(std::declval<QPDF&>()))> {
  try {
    QPDF q;
    q.setSuppressWarnings(true);
    const std::string pw(password);
    q.processMemoryFile("document", reinterpret_cast<const char*>(bytes.data()), bytes.size(),
                        pw.empty() ? nullptr : pw.c_str());
    return fn(q);
  } catch (const std::exception& e) {
    const std::string what = e.what();
    return make_error(
        is_password_error(what) ? ErrorCode::kPasswordRequired : ErrorCode::kInvalidFormat,
        "qpdf: " + tidy_error(what));
  }
}

}  // namespace

Result<std::vector<RenderHazard>> QpdfTools::scan_render_hazards(
    const std::vector<std::uint8_t>& bytes, std::string_view password) {
  return with_memory_document(bytes, password, hazards_of);
}

// ---------------------------------------------------------------- 서명 판정 (#165)

Result<SignatureScan> QpdfTools::scan_signatures(const std::vector<std::uint8_t>& bytes,
                                                 std::string_view password) {
  return with_memory_document(bytes, password, signatures_of);
}

Result<DocumentScan> QpdfTools::scan_document(const std::vector<std::uint8_t>& bytes,
                                              std::string_view password) {
  return with_memory_document(bytes, password, [](QPDF& q) {
    DocumentScan out;
    try {
      out.hazards = hazards_of(q);
    } catch (const std::exception&) {  // 위험 없음으로 둔다 — scan_render_hazards 실패와 같다
    }
    try {
      out.signatures = signatures_of(q);
    } catch (const std::exception&) {  // 호출자가 보수적으로(PDFium 원시 개수)
    }
    out.owner_password_matched = q.ownerPasswordMatched();  // (#185) 같은 파싱
    return out;
  });
}

Result<bool> QpdfTools::owner_password_matches(const std::vector<std::uint8_t>& bytes,
                                               std::string_view password) {
  return with_memory_document(bytes, password, [](QPDF& q) { return q.ownerPasswordMatched(); });
}

}  // namespace onpdf::engine
