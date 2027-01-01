#include "onpdf/core/engine/qpdf_tools.h"

#include "onpdf/core/fnv.h"
#include "onpdf/core/image/resample.h"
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
#include <qpdf/Pipeline.hh>
#include <qpdf/Pl_Buffer.hh>
#include <qpdf/Pl_DCT.hh>
#include <qpdf/Pl_Flate.hh>
#include <qpdf/QPDF.hh>
#include <qpdf/QPDFAcroFormDocumentHelper.hh>
#include <qpdf/QPDFAnnotationObjectHelper.hh>
#include <qpdf/QPDFFormFieldObjectHelper.hh>
#include <qpdf/QPDFNumberTreeObjectHelper.hh>
#include <qpdf/QPDFObjectHandle.hh>
#include <qpdf/QPDFPageDocumentHelper.hh>
#include <qpdf/QPDFPageObjectHelper.hh>
#include <qpdf/QPDFWriter.hh>
#include <qpdf/QUtil.hh>
#if defined(__clang__) || defined(__GNUC__)
#pragma GCC diagnostic pop
#endif

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <exception>
#include <functional>
#include <locale>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <span>
#include <sstream>
#include <stdexcept>
#include <string>
#include <tuple>
#include <unordered_map>
#include <utility>
#include <zlib.h>

namespace onpdf::engine {
namespace {

// 콘텐츠의 수. qpdf 의 getNumericValue 는 실수마다 istringstream 을 만들어 연산자 수십만 개인
// 도면에서 눈에 띄게 느리다 (#471). 유효 숫자 15 자리까지는 정수 ÷ 10^n 이 정확한 반올림이라 결과가
// 같다
double number_value(const QPDFObjectHandle& h) {
  if (!h.isReal()) return h.isNumber() ? h.getNumericValue() : 0.0;
  const std::string text = h.getRealValue();
  static constexpr double kPow10[] = {1e0, 1e1, 1e2,  1e3,  1e4,  1e5,  1e6,  1e7,
                                      1e8, 1e9, 1e10, 1e11, 1e12, 1e13, 1e14, 1e15};
  std::size_t i = 0;
  const bool negative = !text.empty() && text[0] == '-';
  if (negative || (!text.empty() && text[0] == '+')) ++i;
  std::int64_t digits = 0;
  int count = 0, decimals = 0;
  bool point = false;
  for (; i < text.size(); ++i) {
    const char c = text[i];
    if (c == '.' && !point) {
      point = true;
    } else if (c >= '0' && c <= '9' && ++count <= 15) {
      digits = digits * 10 + (c - '0');
      if (point) ++decimals;
    } else {
      return h.getNumericValue();  // 긴 수·특이한 표기는 qpdf 에 맡긴다
    }
  }
  if (count == 0) return h.getNumericValue();
  const double value = static_cast<double>(digits) / kPow10[decimals];
  return negative ? -value : value;
}

// 고친 콘텐츠를 스트림에 넣는다. 큰 콘텐츠는 빠른 단계로 직접 압축한다 — qpdf 가 쓸 때의 기본
// 단계는 수 MB 도면에서 줄 수정 시간의 큰 몫이었다 (#471). 작은 것은 qpdf 가 압축한다
void set_content(QPDFObjectHandle& stream, const std::string& data) {
  constexpr std::size_t kFastDeflateBytes = std::size_t{256} << 10;
  if (data.size() >= kFastDeflateBytes) {
    uLongf size = compressBound(static_cast<uLong>(data.size()));
    std::string packed(size, '\0');
    if (compress2(reinterpret_cast<Bytef*>(packed.data()), &size,
                  reinterpret_cast<const Bytef*>(data.data()), static_cast<uLong>(data.size()),
                  Z_BEST_SPEED) == Z_OK) {
      packed.resize(size);
      stream.replaceStreamData(packed, QPDFObjectHandle::newName("/FlateDecode"),
                               QPDFObjectHandle::newNull());
      return;
    }
  }
  stream.replaceStreamData(data, QPDFObjectHandle::newNull(), QPDFObjectHandle::newNull());
}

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

// 비ASCII 암호의 다른 바이트 표현 (#264): 보안 처리기 R2~R4(RC4·AES-128)의 암호는 PDFDocEncoding
// 바이트다. PDFium 은 UTF-8 입력을 바꿔 주지만 qpdf 객체 API 는 그대로 써서 "hôtel" 같은 암호가
// 맞지 않았다 (qpdf 작업 API 는 --password-mode=auto 처럼 둘 다 시도한다)
std::optional<std::string> pdfdoc_password(const std::string& password) {
  if (std::all_of(password.begin(), password.end(),
                  [](char c) { return static_cast<unsigned char>(c) < 0x80; }))
    return std::nullopt;
  std::string pdfdoc;
  if (!QUtil::utf8_to_pdf_doc(password, pdfdoc) || pdfdoc == password) return std::nullopt;
  return pdfdoc;
}

// 암호로 연다: UTF-8 그대로 → 암호 오류이고 비ASCII 면 PDFDocEncoding 으로 한 번 더 (새 QPDF —
// 실패한 객체는 다시 쓸 수 없다). 다른 오류는 그대로 던진다
template <class Process>
std::unique_ptr<QPDF> open_qpdf(const std::string& password, Process&& process) {
  auto attempt = [&](const std::string& pw) {
    auto q = std::make_unique<QPDF>();
    q->setSuppressWarnings(true);
    process(*q, pw.empty() ? nullptr : pw.c_str());
    return q;
  };
  try {
    return attempt(password);
  } catch (const std::exception& e) {
    const auto alternate = pdfdoc_password(password);
    if (!alternate || !is_password_error(e.what())) throw;
    return attempt(*alternate);
  }
}

std::unique_ptr<QPDF> open_qpdf_file(const std::filesystem::path& file, std::string_view password) {
  const std::string name = path_to_utf8(file);
  return open_qpdf(std::string(password),
                   [&](QPDF& q, const char* pw) { q.processFile(name.c_str(), pw); });
}

std::unique_ptr<QPDF> open_qpdf_memory(const std::vector<std::uint8_t>& bytes,
                                       std::string_view password) {
  return open_qpdf(std::string(password), [&](QPDF& q, const char* pw) {
    q.processMemoryFile("document", reinterpret_cast<const char*>(bytes.data()), bytes.size(), pw);
  });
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
  const std::string path = path_to_utf8(file);
  const std::string pw(password);
  QpdfHandle q(qpdf_init());
  if (!q) return make_error(ErrorCode::kJobFailed, "qpdf_init failed");
  qpdf_set_suppress_warnings(q.get(), QPDF_TRUE);
  qpdf_read(q.get(), path.c_str(), pw.c_str());
  if (!qpdf_has_error(q.get())) return q;
  // qpdf_get_error 는 오류를 돌려주고 지운다 — 한 번만 읽는다
  qpdf_error err = qpdf_get_error(q.get());
  const bool password_error = qpdf_get_error_code(q.get(), err) == qpdf_e_password;
  const char* text = qpdf_get_error_full_text(q.get(), err);
  const std::string message = tidy_error(text != nullptr ? text : "cannot read");
  if (password_error) {
    // 비ASCII 암호는 PDFDocEncoding 으로 한 번 더 (#264, open_qpdf 와 같다 — 새 핸들로)
    if (const auto alternate = pdfdoc_password(pw)) {
      QpdfHandle retry(qpdf_init());
      if (retry) {
        qpdf_set_suppress_warnings(retry.get(), QPDF_TRUE);
        qpdf_read(retry.get(), path.c_str(), alternate->c_str());
        if (!qpdf_has_error(retry.get())) return retry;
      }
    }
    return make_error(ErrorCode::kPasswordRequired, message);
  }
  std::error_code ec;
  if (!std::filesystem::exists(file, ec)) return make_error(ErrorCode::kFileNotFound, message);
  return make_error(ErrorCode::kInvalidFormat, message);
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
  return extract(input, std::vector<PageRange>{range}, output, progress, security);
}

Result<JobReport> QpdfTools::extract(const StructureInput& input,
                                     const std::vector<PageRange>& ranges,
                                     const std::filesystem::path& output,
                                     const ProgressFn& progress, const OutputSecurity& security) {
  if (ranges.empty()) return make_error(ErrorCode::kInvalidArgument, "no page range");
  std::string text;
  for (const PageRange& range : ranges) {
    if (range.first < 1 || range.last < range.first)
      return make_error(ErrorCode::kInvalidArgument, "bad page range");
    if (!text.empty()) text += ',';
    text += range_text(range);
  }
  std::error_code ec;
  if (std::filesystem::exists(output, ec) && std::filesystem::equivalent(output, input.path, ec)) {
    return make_error(ErrorCode::kInvalidArgument,
                      "output path is the input: " + path_to_utf8(output));
  }
  std::string json = "{\"inputFile\": " + json_path(input.path);
  if (!input.password.empty()) json += ", \"password\": " + json_string(input.password);
  json += ", \"outputFile\": " + json_path(output) + ", \"pages\": [" + page_entry(input, text) +
          "]" + security_json(security);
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

namespace {

// ---------------------------------------------------------------- 목차 (#256)

// PDFium CPDF_Dictionary::GetDictFor: 참조를 풀고 사전이면(스트림이면 그 사전) 돌려준다
QPDFObjectHandle outline_dict_for(QPDFObjectHandle holder, const char* key) {
  QPDFObjectHandle dict = holder.isStream() ? holder.getDict() : holder;
  if (!dict.isDictionary()) return QPDFObjectHandle::newNull();
  QPDFObjectHandle value = dict.getKey(key);
  return value.isDictionary() || value.isStream() ? value : QPDFObjectHandle::newNull();
}

QPDFObjectHandle outline_item_dict(QPDFObjectHandle node) {
  return node.isStream() ? node.getDict() : node;
}

// PDFium CPDF_Bookmark::GetTitle: ' ' 이하 코드는 공백
std::string pdfium_outline_title(QPDFObjectHandle node) {
  QPDFObjectHandle title = outline_item_dict(node).getKey("/Title");
  if (!title.isString()) return {};
  std::string text = title.getUTF8Value();
  for (char& ch : text) {
    const auto byte = static_cast<unsigned char>(ch);
    if (byte < 0x80 && byte <= 0x20) ch = ' ';
  }
  return text;
}

// PDFium load_outline 과 같은 전위 순회. 순번 → 항목 핸들
std::vector<QPDFObjectHandle> collect_outline(QPDF& q) {
  std::vector<QPDFObjectHandle> items;
  QPDFObjectHandle outlines = outline_dict_for(q.getRoot(), "/Outlines");
  if (outlines.isNull()) return items;
  struct Frame {
    QPDFObjectHandle next;
    int depth;
  };
  std::vector<Frame> stack;
  std::set<QPDFObjGen> visited;
  stack.push_back({outline_dict_for(outlines, "/First"), 0});
  while (!stack.empty()) {
    const std::size_t top = stack.size() - 1;
    QPDFObjectHandle node = stack[top].next;
    if (node.isNull()) {
      stack.pop_back();
      continue;
    }
    const QPDFObjGen og = node.getObjGen();
    if (og.isIndirect() && !visited.insert(og).second) {  // 순환: 이 체인을 끊는다
      stack.pop_back();
      continue;
    }
    if (items.size() >= 100'000) break;
    const int depth = stack[top].depth;
    QPDFObjectHandle next = outline_dict_for(node, "/Next");
    if (og.isIndirect() && next.isIndirect() && next.getObjGen() == og)
      next = QPDFObjectHandle::newNull();
    stack[top].next = next;
    items.push_back(node);
    QPDFObjectHandle child = outline_dict_for(node, "/First");
    if (!child.isNull() && depth + 1 < 32) stack.push_back({child, depth + 1});
  }
  return items;
}

// 보이는 자손 수 (열린 하위는 그 아래까지)
int visible_outline_items(const OutlinePlan& plan, int index) {
  int count = 0;
  for (int c : plan.items[static_cast<std::size_t>(index)].children) {
    count += 1;
    if (plan.items[static_cast<std::size_t>(c)].open) count += visible_outline_items(plan, c);
  }
  return count;
}

// 계획대로 /Outlines 를 다시 엮는다. 다시 쓴 항목 수
int rewrite_outline(QPDF& q, const OutlinePlan& plan) {
  const std::vector<QPDFObjectHandle> sources = collect_outline(q);
  if (sources.size() != plan.source_titles.size())
    throw std::runtime_error("outline mismatch: " + std::to_string(sources.size()) + " items, " +
                             std::to_string(plan.source_titles.size()) + " expected");
  for (std::size_t i = 0; i < sources.size(); ++i) {
    if (pdfium_outline_title(sources[i]) != plan.source_titles[i])
      throw std::runtime_error("outline mismatch at item " + std::to_string(i));
  }
  QPDFObjectHandle root = q.getRoot();
  if (plan.roots.empty()) {
    root.removeKey("/Outlines");
    return 0;
  }
  const std::vector<QPDFPageObjectHelper> pages = QPDFPageDocumentHelper(q).getAllPages();
  QPDFObjectHandle outlines = outline_dict_for(root, "/Outlines");
  if (outlines.isNull() || !outlines.isIndirect() || outlines.isStream()) {
    outlines = q.makeIndirectObject(QPDFObjectHandle::parse("<< /Type /Outlines >>"));
    root.replaceKey("/Outlines", outlines);
  }
  std::vector<QPDFObjectHandle> made(plan.items.size());
  for (std::size_t i = 0; i < plan.items.size(); ++i) {
    const OutlinePlanItem& item = plan.items[i];
    QPDFObjectHandle dict;
    if (item.source >= 0) {
      QPDFObjectHandle source = sources.at(static_cast<std::size_t>(item.source));
      // 직접 사전·스트림 항목은 간접 사전 사본으로 (링크는 간접 참조여야 한다)
      dict = source.isIndirect() && source.isDictionary()
                 ? source
                 : q.makeIndirectObject(outline_item_dict(source).shallowCopy());
    } else {
      dict = q.makeIndirectObject(QPDFObjectHandle::newDictionary());
    }
    if (item.title) dict.replaceKey("/Title", QPDFObjectHandle::newUnicodeString(*item.title));
    if (item.dest) {
      if (item.dest->page < 0 || item.dest->page >= static_cast<int>(pages.size()))
        throw std::runtime_error("outline destination page out of range");
      QPDFObjectHandle dest = QPDFObjectHandle::newArray();
      dest.appendItem(pages[static_cast<std::size_t>(item.dest->page)].getObjectHandle());
      dest.appendItem(QPDFObjectHandle::newName("/XYZ"));
      dest.appendItem(QPDFObjectHandle::newReal(item.dest->left, 2, true));
      dest.appendItem(QPDFObjectHandle::newReal(item.dest->top, 2, true));
      dest.appendItem(QPDFObjectHandle::newNull());
      dict.replaceKey("/Dest", dest);
      dict.removeKey("/A");
    } else if (item.clear_target) {
      dict.removeKey("/Dest");
      dict.removeKey("/A");
    }
    for (const char* key : {"/Parent", "/First", "/Last", "/Next", "/Prev", "/Count"})
      dict.removeKey(key);
    made[i] = dict;
  }
  auto link = [&](QPDFObjectHandle parent, const std::vector<int>& children) {
    for (std::size_t k = 0; k < children.size(); ++k) {
      QPDFObjectHandle child = made[static_cast<std::size_t>(children[k])];
      child.replaceKey("/Parent", parent);
      if (k > 0) child.replaceKey("/Prev", made[static_cast<std::size_t>(children[k - 1])]);
      if (k + 1 < children.size())
        child.replaceKey("/Next", made[static_cast<std::size_t>(children[k + 1])]);
    }
    parent.replaceKey("/First", made[static_cast<std::size_t>(children.front())]);
    parent.replaceKey("/Last", made[static_cast<std::size_t>(children.back())]);
  };
  for (std::size_t i = 0; i < plan.items.size(); ++i) {
    const OutlinePlanItem& item = plan.items[i];
    if (item.children.empty()) continue;
    link(made[i], item.children);
    const int visible = visible_outline_items(plan, static_cast<int>(i));
    made[i].replaceKey("/Count", QPDFObjectHandle::newInteger(item.open ? visible : -visible));
  }
  link(outlines, plan.roots);
  int top_visible = 0;
  for (int r : plan.roots) {
    top_visible += 1;
    if (plan.items[static_cast<std::size_t>(r)].open) top_visible += visible_outline_items(plan, r);
  }
  outlines.replaceKey("/Count", QPDFObjectHandle::newInteger(top_visible));
  return static_cast<int>(plan.items.size());
}

// 답글 연결 (#389): 쪽마다 /NM → 주석 사전 지도를 만들어 답글에 /IRT(부모)·/RT /R 을 쓴다.
// 직접 사전인 주석은 간접 객체로 바꿔 /Annots 에 다시 넣는다 (/IRT 는 간접 참조여야 한다 — 규격
// 표 170). 답글·부모 중 하나라도 없으면 예외 (안전 쪽: 연결이 빠진 저장본을 만들지 않는다)
int rewrite_reply_links(QPDF& q, const std::vector<ReplyLink>& links) {
  if (links.empty()) return 0;
  const std::vector<QPDFPageObjectHelper> pages = QPDFPageDocumentHelper(q).getAllPages();
  std::map<int, std::map<std::string, QPDFObjectHandle>> by_page;
  for (const ReplyLink& link : links) {
    if (link.page < 0 || link.page >= static_cast<int>(pages.size()))
      throw std::runtime_error("reply link page out of range: " + std::to_string(link.page));
    if (by_page.contains(link.page)) continue;
    QPDFObjectHandle annots =
        pages[static_cast<std::size_t>(link.page)].getObjectHandle().getKey("/Annots");
    std::map<std::string, QPDFObjectHandle>& names = by_page[link.page];
    if (!annots.isArray()) continue;
    for (int i = 0; i < annots.getArrayNItems(); ++i) {
      QPDFObjectHandle annot = annots.getArrayItem(i);
      if (!annot.isDictionary()) continue;
      if (!annot.isIndirect()) {  // 직접 사전은 간접 객체로 (참조 대상이 될 수 있게)
        annot = q.makeIndirectObject(annot.shallowCopy());
        annots.setArrayItem(i, annot);
      }
      QPDFObjectHandle nm = annot.getKey("/NM");
      if (nm.isString()) names.emplace(nm.getUTF8Value(), annot);
    }
  }
  int written = 0;
  for (const ReplyLink& link : links) {
    std::map<std::string, QPDFObjectHandle>& names = by_page[link.page];
    const auto reply = names.find(link.reply_nm);
    const auto parent = names.find(link.parent_nm);
    if (reply == names.end())
      throw std::runtime_error("reply annotation not found: " + link.reply_nm);
    if (parent == names.end())
      throw std::runtime_error("reply parent not found: " + link.parent_nm);
    if (reply->second.getObjGen() == parent->second.getObjGen())
      throw std::runtime_error("reply cannot answer itself: " + link.reply_nm);
    QPDFObjectHandle reply_dict = reply->second;  // 핸들은 공유 포인터 — 사본으로 고쳐도 같은 객체
    reply_dict.replaceKey("/IRT", parent->second);
    reply_dict.replaceKey("/RT", QPDFObjectHandle::newName("/R"));
    ++written;
  }
  return written;
}

// 선 주석 (#391): 메모리 문서의 운반체(/Square — PDFium 은 /Line 을 만들지 못한다)를 저장본에서
// /Line·/PolyLine 으로 바꾸고 /L(또는 /Vertices)·/LE·/BS·/IC 를 쓴다. 쪽마다 /NM → 사전 지도를
// 만들고(직접 사전은 간접 객체로), 없는 NM·쪽 범위 밖은 예외 (안전 쪽: 선이 사각형으로 남은 저장본을
// 만들지 않는다). 숫자는 newReal(로캘 무관)
int rewrite_line_annots(QPDF& q, const std::vector<LinePlanEntry>& entries) {
  if (entries.empty()) return 0;
  const std::vector<QPDFPageObjectHelper> pages = QPDFPageDocumentHelper(q).getAllPages();
  std::map<int, std::map<std::string, QPDFObjectHandle>> by_page;
  for (const LinePlanEntry& entry : entries) {
    if (entry.page < 0 || entry.page >= static_cast<int>(pages.size()))
      throw std::runtime_error("line annotation page out of range: " + std::to_string(entry.page));
    if (by_page.contains(entry.page)) continue;
    QPDFObjectHandle annots =
        pages[static_cast<std::size_t>(entry.page)].getObjectHandle().getKey("/Annots");
    std::map<std::string, QPDFObjectHandle>& names = by_page[entry.page];
    if (!annots.isArray()) continue;
    for (int i = 0; i < annots.getArrayNItems(); ++i) {
      QPDFObjectHandle annot = annots.getArrayItem(i);
      if (!annot.isDictionary()) continue;
      if (!annot.isIndirect()) {  // 규격 표 30: 주석 사전은 간접 참조
        annot = q.makeIndirectObject(annot.shallowCopy());
        annots.setArrayItem(i, annot);
      }
      QPDFObjectHandle nm = annot.getKey("/NM");
      if (nm.isString()) names.emplace(nm.getUTF8Value(), annot);
    }
  }
  const auto real = [](double v) { return QPDFObjectHandle::newReal(v, 4); };
  int written = 0;
  for (const LinePlanEntry& entry : entries) {
    std::map<std::string, QPDFObjectHandle>& names = by_page[entry.page];
    const auto found = names.find(entry.nm);
    if (found == names.end()) throw std::runtime_error("line annotation not found: " + entry.nm);
    if (entry.points.size() < 4 || entry.points.size() % 2 != 0 ||
        (!entry.polyline && entry.points.size() != 4)) {
      throw std::runtime_error("line annotation has bad points: " + entry.nm);
    }
    QPDFObjectHandle dict = found->second;  // 핸들은 공유 포인터 — 사본으로 고쳐도 같은 객체
    dict.replaceKey("/Subtype", QPDFObjectHandle::newName(entry.polyline ? "/PolyLine" : "/Line"));
    QPDFObjectHandle coords = QPDFObjectHandle::newArray();
    for (const double v : entry.points) coords.appendItem(real(v));
    if (entry.polyline) {
      dict.replaceKey("/Vertices", coords);
      dict.removeKey("/L");
    } else {
      dict.replaceKey("/L", coords);
      dict.removeKey("/Vertices");
    }
    QPDFObjectHandle le = QPDFObjectHandle::newArray();
    le.appendItem(QPDFObjectHandle::newName("/" + entry.le_start));
    le.appendItem(QPDFObjectHandle::newName("/" + entry.le_end));
    dict.replaceKey("/LE", le);
    QPDFObjectHandle bs = QPDFObjectHandle::newDictionary();
    bs.replaceKey("/W", real(entry.width));
    if (entry.dash.empty()) {
      bs.replaceKey("/S", QPDFObjectHandle::newName("/S"));
    } else {
      bs.replaceKey("/S", QPDFObjectHandle::newName("/D"));
      QPDFObjectHandle dash = QPDFObjectHandle::newArray();
      for (const double v : entry.dash) dash.appendItem(real(v));
      bs.replaceKey("/D", dash);
    }
    dict.replaceKey("/BS", bs);
    dict.removeKey("/Border");  // /BS 가 있으면 /Border 는 무시되지만 둘이 다르면 뷰어마다 다르다
    if (entry.interior) {
      QPDFObjectHandle ic = QPDFObjectHandle::newArray();
      ic.appendItem(real(entry.interior->r / 255.0));
      ic.appendItem(real(entry.interior->g / 255.0));
      ic.appendItem(real(entry.interior->b / 255.0));
      dict.replaceKey("/IC", ic);
    } else {
      dict.removeKey("/IC");
    }
    ++written;
  }
  return written;
}

// 도장 /Name (#392): 쪽의 /Annots 에서 /NM 이 같은 /Subtype /Stamp 사전에 /Name /<name> 을 쓴다.
// 선과 달리 **최선 노력** — 없는 NM·Stamp 아님·쪽 범위 밖은 건너뛴다(/Name 은 모양이 아니라 분류
// 힌트라 빠져도 저장본이 틀리지 않는다). 직접 사전은 간접 객체로(규격 표 30)
int rewrite_stamp_names(QPDF& q, const std::vector<StampPlanEntry>& entries) {
  if (entries.empty()) return 0;
  const std::vector<QPDFPageObjectHelper> pages = QPDFPageDocumentHelper(q).getAllPages();
  int written = 0;
  for (const StampPlanEntry& entry : entries) {
    if (entry.page < 0 || entry.page >= static_cast<int>(pages.size()) || entry.name.empty())
      continue;
    QPDFObjectHandle annots =
        pages[static_cast<std::size_t>(entry.page)].getObjectHandle().getKey("/Annots");
    if (!annots.isArray()) continue;
    for (int i = 0; i < annots.getArrayNItems(); ++i) {
      QPDFObjectHandle annot = annots.getArrayItem(i);
      if (!annot.isDictionary()) continue;
      QPDFObjectHandle nm = annot.getKey("/NM");
      if (!nm.isString() || nm.getUTF8Value() != entry.nm) continue;
      QPDFObjectHandle subtype = annot.getKey("/Subtype");
      if (!subtype.isName() || subtype.getName() != "/Stamp") break;
      if (!annot.isIndirect()) {
        annot = q.makeIndirectObject(annot.shallowCopy());
        annots.setArrayItem(i, annot);
      }
      annot.replaceKey("/Name", QPDFObjectHandle::newName("/" + entry.name));
      ++written;
      break;
    }
  }
  return written;
}

}  // namespace

namespace {
Result<void> compress_images(QPDF& q, const ImagePass& pass, CompressReport& report);  // (#473)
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
  if (!options.convert_cff_keys.empty() || embed_forms || options.security || options.outline ||
      options.replies || options.lines || options.stamps || options.repair || options.compress) {
    // 객체 모델 경로: 글꼴 사전을 고친 뒤 쓴다. QPDFWriter 는 트레일러에서 닿는 객체만 쓰므로
    // 미참조 폐기는 같다. repair(#281)도 이 경로 — #264 재시도·경고 수집이 여기에만 있다
    std::unique_ptr<QPDF> owned;
    try {
      owned = open_qpdf_file(input, password);  // (#264)
    } catch (const std::exception& e) {
      // 열기 실패와 처리 실패를 구별한다 — 복구로도 못 여는 입력은 kInvalidFormat (#281,
      // with_memory_document 와 같은 구분)
      const std::string text = e.what();
      if (is_password_error(text)) return make_error(ErrorCode::kPasswordRequired, text);
      return make_error(ErrorCode::kInvalidFormat, "qpdf: " + tidy_error(text));
    }
    try {
      QPDF& q = *owned;
      JobReport report;
      report.converted_fonts = convert_cff_fonts(q, options.convert_cff_keys);
      // 폼 구조 예외는 아래 catch 로 — 일부만 바꾼 재작성본을 쓰지 않고 PDFium 산출물로 저장한다
      if (embed_forms)
        report.form_appearances =
            embed_form_appearances(q, options.form_fields, *options.form_builder);
      if (options.outline) report.outline_items = rewrite_outline(q, *options.outline);    // (#256)
      if (options.replies) report.reply_links = rewrite_reply_links(q, *options.replies);  // (#389)
      if (options.lines) report.line_annots = rewrite_line_annots(q, *options.lines);      // (#391)
      if (options.stamps) report.stamp_names = rewrite_stamp_names(q, *options.stamps);    // (#392)
      if (options.compress) {  // (#473) 그림 다시 부호화
        CompressReport compress;
        if (auto ok = compress_images(q, *options.compress, compress); !ok)
          return std::unexpected(ok.error());
        report.compress = std::move(compress);
      }
      const std::string output_utf8 = path_to_utf8(output);  // qpdf 가 포인터를 쓰기 끝까지 쥔다
      QPDFWriter w(q, output_utf8.c_str());
      if (options.compress) {
        // 압축 수준은 qpdf 기본 — Pl_Flate::setCompressionLevel 은 전역이라 부르지 않는다
        w.setObjectStreamMode(qpdf_o_generate);
        w.setRecompressFlate(true);
      } else {
        w.setObjectStreamMode(qpdf_o_preserve);
      }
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
    const auto owned = open_qpdf_file(file, password);  // (#264)
    QPDF& q = *owned;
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
    const auto owned = open_qpdf_file(file, password);  // (#264)
    QPDF& q = *owned;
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
  std::vector<ContentOp> ops;  // 위치 대조용 (#393)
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

// ---- 아래 내용 내리기 (#252) ----
// 행렬 [a b c d e f] (행 벡터 규칙: p' = p × M)
using Mat6 = std::array<double, 6>;
Mat6 mat_mul(const Mat6& m, const Mat6& n) {  // m × n
  return {m[0] * n[0] + m[1] * n[2],        m[0] * n[1] + m[1] * n[3],
          m[2] * n[0] + m[3] * n[2],        m[2] * n[1] + m[3] * n[3],
          m[4] * n[0] + m[5] * n[2] + n[4], m[4] * n[1] + m[5] * n[3] + n[5]};
}
// 사용자 공간 이동 (0, dy) 를 선형부 L 앞에서 일으키는 이동 (tx, ty) = (0, dy) × L⁻¹. 역이 없으면
// nullopt
std::optional<std::pair<double, double>> pre_translation(const Mat6& l, double dy) {
  const double det = l[0] * l[3] - l[1] * l[2];
  if (std::abs(det) < 1e-12) return std::nullopt;
  // L⁻¹ = 1/det [d −b; −c a]; (0, dy) × L⁻¹ = dy × (−c, a) / det
  return std::pair{-dy * l[2] / det, dy * l[0] / det};
}
std::string real(double v) {
  return QPDFObjectHandle::newReal(std::abs(v) < 1e-9 ? 0.0 : v, 6).unparse();  // -0 금지
}

bool is_path_construction(const std::string& n) {
  return n == "m" || n == "l" || n == "c" || n == "v" || n == "y" || n == "h" || n == "re";
}
bool is_path_paint(const std::string& n) {
  return n == "S" || n == "s" || n == "f" || n == "F" || n == "f*" || n == "B" || n == "B*" ||
         n == "b" || n == "b*" || n == "n";
}

// 종류별 순번을 세고 옮길 연산자를 감싸는 편집을 edits 에 더한다. 거절이면 사유(편집은 더하지
// 않는다)
std::string shift_edits(const std::vector<ContentOp>& ops, const std::string& data,
                        const std::vector<int>& text_ordinal_of, const ContentShift& shift,
                        const std::function<int(const std::string&)>* do_kind,
                        std::vector<ContentEdit>& edits, int& shifted) {
  std::vector<ContentEdit> out;
  int images = 0, forms = 0, paths = 0, shadings = 0;
  std::set<int> seen_text, seen_image, seen_form, seen_path, seen_shading;
  Mat6 ctm{1, 0, 0, 1, 0, 0};
  std::vector<Mat6> saved;
  bool in_text = false;
  Mat6 tlm{1, 0, 0, 1, 0, 0};  // 선형부만 쓴다
  bool fresh = true;           // 마지막 위치 지정 뒤 표시 연산자가 없었다 (Tm = Tlm)
  std::size_t path_start = ops.size();
  bool path_clip = false;
  std::size_t open_bi = ops.size();
  const auto bytes = [&](std::size_t from, std::size_t to) {
    return std::string(data, from, to - from);
  };
  const auto wrap = [&](std::size_t from, std::size_t to) -> std::string {
    if (in_text) return "in-text-object";
    const auto t = pre_translation(ctm, shift.dy);
    if (!t) return "singular";
    out.push_back(
        {from, to,
         "q 1 0 0 1 " + real(t->first) + " " + real(t->second) + " cm " + bytes(from, to) + " Q"});
    ++shifted;
    return {};
  };
  const auto follower_continues = [&](std::size_t from) {
    for (std::size_t k = from; k < ops.size(); ++k) {
      const std::string& nm = ops[k].name;
      if (nm == "ET" || sets_text_line(nm)) return false;
      if ((nm == "Tj" || nm == "TJ") && text_ordinal_of[k] >= 0) return true;
    }
    return false;
  };
  const auto number = [](const QPDFObjectHandle& h) { return number_value(h); };
  for (std::size_t i = 0; i < ops.size(); ++i) {
    const ContentOp& op = ops[i];
    const std::string& nm = op.name;
    if (nm == "q") {
      saved.push_back(ctm);
    } else if (nm == "Q") {
      if (!saved.empty()) {
        ctm = saved.back();
        saved.pop_back();
      }
    } else if (nm == "cm" && op.operands.size() >= 6) {
      const std::size_t b = op.operands.size() - 6;
      Mat6 m{};
      for (int k = 0; k < 6; ++k)
        m[static_cast<std::size_t>(k)] = number(op.operands[b + static_cast<std::size_t>(k)]);
      ctm = mat_mul(m, ctm);
    } else if (nm == "BT") {
      in_text = true;
      tlm = {1, 0, 0, 1, 0, 0};
      fresh = true;
    } else if (nm == "ET") {
      in_text = false;
    } else if (nm == "Tm" && op.operands.size() >= 6) {
      const std::size_t b = op.operands.size() - 6;
      for (int k = 0; k < 4; ++k)
        tlm[static_cast<std::size_t>(k)] = number(op.operands[b + static_cast<std::size_t>(k)]);
      fresh = true;
    } else if (nm == "Td" || nm == "TD" || nm == "T*") {
      fresh = true;
    }
    // 텍스트
    if (text_ordinal_of[i] >= 0) {
      const int ordinal = text_ordinal_of[i];
      if (shift.text_ordinals.count(ordinal) != 0) {
        seen_text.insert(ordinal);
        const bool positioned = fresh || nm == "'" || nm == "\"";
        if (!positioned || follower_continues(i + 1)) return "displacement";
        const auto t = pre_translation(mat_mul(tlm, ctm), shift.dy);
        if (!t) return "singular";
        const std::string tx = real(t->first), ty = real(t->second);
        const std::string ntx = real(-t->first), nty = real(-t->second);
        out.push_back(
            {op.start, op.end,
             tx + " " + ty + " Td " + bytes(op.start, op.end) + " " + ntx + " " + nty + " Td"});
        ++shifted;
      }
    }
    if (is_show_op(nm)) fresh = false;
    // 경로
    if (is_path_construction(nm)) {
      if (path_start == ops.size()) {
        path_start = i;
        path_clip = false;
      }
    } else if (nm == "W" || nm == "W*") {
      path_clip = true;
    } else if (is_path_paint(nm)) {
      const std::size_t from = path_start == ops.size() ? i : path_start;
      path_start = ops.size();
      if (nm != "n") {
        const int ordinal = paths++;
        if (shift.path_ordinals.count(ordinal) != 0) {
          seen_path.insert(ordinal);
          if (path_clip) return "clip";
          if (auto why = wrap(ops[from].start, op.end); !why.empty()) return why;
        }
      }
    }
    // 이미지·Form·셰이딩
    if (nm == "Do" && !op.operands.empty() && op.operands.back().isName() && do_kind != nullptr) {
      const int kind = (*do_kind)(op.operands.back().getName());
      if (kind == 1) {
        const int ordinal = images++;
        if (shift.image_ordinals.count(ordinal) != 0) {
          seen_image.insert(ordinal);
          if (auto why = wrap(op.start, op.end); !why.empty()) return why;
        }
      } else if (kind == 2) {
        const int ordinal = forms++;
        if (shift.form_ordinals.count(ordinal) != 0) {
          seen_form.insert(ordinal);
          if (auto why = wrap(op.start, op.end); !why.empty()) return why;
        }
      }
    } else if (nm == "BI") {
      open_bi = i;
    } else if (nm == "EI" && open_bi < i) {
      const int ordinal = images++;
      if (shift.image_ordinals.count(ordinal) != 0) {
        seen_image.insert(ordinal);
        if (auto why = wrap(ops[open_bi].start, op.end); !why.empty()) return why;
      }
      open_bi = ops.size();
    } else if (nm == "sh") {
      const int ordinal = shadings++;
      if (shift.shading_ordinals.count(ordinal) != 0) {
        seen_shading.insert(ordinal);
        if (auto why = wrap(op.start, op.end); !why.empty()) return why;
      }
    }
  }
  if (images != shift.image_count || forms != shift.form_count || paths != shift.path_count ||
      shadings != shift.shading_count)
    return "count";
  if (seen_text != shift.text_ordinals || seen_image != shift.image_ordinals ||
      seen_form != shift.form_ordinals || seen_path != shift.path_ordinals ||
      seen_shading != shift.shading_ordinals)
    return "missing";
  edits.insert(edits.end(), out.begin(), out.end());
  return {};
}

// ---- 순번 ↔ 위치 대조 (#393) ----
Mat6 matrix_of(QPDFObjectHandle h) {  // 사전의 /Matrix. 없거나 잘못됐으면 단위 행렬
  Mat6 m{1, 0, 0, 1, 0, 0};
  if (!h.isArray() || h.getArrayNItems() != 6) return m;
  for (int k = 0; k < 6; ++k) {
    QPDFObjectHandle v = h.getArrayItem(k);
    m[static_cast<std::size_t>(k)] = number_value(v);
  }
  return m;
}
std::pair<double, double> mat_apply(const Mat6& m, double x, double y) {
  return {x * m[0] + y * m[2] + m[4], x * m[1] + y * m[3] + m[5]};
}
PlaceBox mat_box(const Mat6& m, const PlaceBox& r) {
  PlaceBox out{1e300, 1e300, -1e300, -1e300};
  for (const double x : {r[0], r[2]}) {
    for (const double y : {r[1], r[3]}) {
      const auto [px, py] = mat_apply(m, x, y);
      out = {std::min(out[0], px), std::min(out[1], py), std::max(out[2], px),
             std::max(out[3], py)};
    }
  }
  return out;
}

// Do 이름 → 1 이미지, 2 Form, 0 그 밖
std::function<int(const std::string&)> do_kind_of(QPDFObjectHandle resources) {
  QPDFObjectHandle xobjects =
      resources.isDictionary() ? resources.getKey("/XObject") : QPDFObjectHandle::newNull();
  return [xobjects](const std::string& name) mutable {
    QPDFObjectHandle x =
        xobjects.isDictionary() ? xobjects.getKey(name) : QPDFObjectHandle::newNull();
    if (!x.isStream()) return 0;
    QPDFObjectHandle subtype = x.getDict().getKey("/Subtype");
    return subtype.isNameAndEquals("/Image") ? 1 : subtype.isNameAndEquals("/Form") ? 2 : 0;
  };
}

QPDFObjectHandle font_resource(QPDFObjectHandle resources, const std::string& name) {
  if (!resources.isDictionary()) return QPDFObjectHandle::newNull();
  QPDFObjectHandle fonts = resources.getKey("/Font");
  if (!fonts.isDictionary()) return QPDFObjectHandle::newNull();
  return fonts.getKey(name);
}

// 세로쓰기 글꼴인가 (Type0 의 CMap 이 WMode 1). 이어지는 글이 y 축으로 나아간다
bool is_vertical_font(QPDFObjectHandle font) {
  if (!font.isDictionary() || !font.getKey("/Subtype").isNameAndEquals("/Type0")) return false;
  QPDFObjectHandle encoding = font.getKey("/Encoding");
  if (encoding.isName()) return encoding.getName() == "/V" || encoding.getName().ends_with("-V");
  if (!encoding.isStream()) return false;
  QPDFObjectHandle mode = encoding.getDict().getKey("/WMode");
  return mode.isInteger() && mode.getIntValue() == 1;
}

// 연산자를 따라가며 종류별 순번의 위치를 계산한다. 상태 규칙은 PDFium 과 같다: 글 행렬·줄 위치도
// q/Q 로 저장·복원되고, 모자란 피연산자는 0 이다. base = 컨테이너의 첫 CTM (Form 은 /Matrix)
ContentPlaces trace_places(const std::vector<ContentOp>& ops, const Mat6& base,
                           QPDFObjectHandle resources) {
  const std::function<int(const std::string&)> do_kind = do_kind_of(resources);
  std::map<std::string, bool> vertical_fonts;
  struct State {
    Mat6 ctm{1, 0, 0, 1, 0, 0};
    Mat6 tm{1, 0, 0, 1, 0, 0};
    double line_x = 0, line_y = 0;  // 줄 시작 (글 행렬 안)
    double leading = 0, rise = 0, font_size = 1, h_scale = 1;
    bool vertical = false;
    bool fresh = true;  // 위치 지정 뒤 표시 연산자가 없었다
  };
  ContentPlaces out;
  State s;
  s.ctm = base;
  std::vector<State> saved;
  std::optional<PlaceBox> path;
  std::optional<std::pair<double, double>> pending_move;  // 뒤에 선이 없는 m 은 PDFium 이 버린다
  bool inline_image = false;
  const auto grow = [&](double x, double y) {
    if (!path) path = PlaceBox{x, y, x, y};
    *path = {std::min((*path)[0], x), std::min((*path)[1], y), std::max((*path)[2], x),
             std::max((*path)[3], y)};
  };
  const auto next_line = [&](double tx, double ty) {
    s.line_x += tx;
    s.line_y += ty;
    s.fresh = true;
  };
  for (const ContentOp& op : ops) {
    const std::string& nm = op.name;
    // 끝에서 k 번째 피연산자의 수
    const auto num = [&](std::size_t k) {
      if (k >= op.operands.size()) return 0.0;
      const QPDFObjectHandle& h = op.operands[op.operands.size() - 1 - k];
      return number_value(h);
    };
    const auto matrix = [&] { return Mat6{num(5), num(4), num(3), num(2), num(1), num(0)}; };
    if (nm == "q") {
      saved.push_back(s);
    } else if (nm == "Q") {
      if (!saved.empty()) {
        s = saved.back();
        saved.pop_back();
      }
    } else if (nm == "cm") {
      s.ctm = mat_mul(matrix(), s.ctm);
    } else if (nm == "BT") {
      s.tm = {1, 0, 0, 1, 0, 0};
      s.line_x = s.line_y = 0;
      s.fresh = true;
    } else if (nm == "Tm") {
      s.tm = matrix();
      s.line_x = s.line_y = 0;
      s.fresh = true;
    } else if (nm == "Td") {
      next_line(num(1), num(0));
    } else if (nm == "TD") {
      next_line(num(1), num(0));
      s.leading = -num(0);
    } else if (nm == "T*" || nm == "'" || nm == "\"") {
      next_line(0, -s.leading);
    } else if (nm == "TL") {
      s.leading = num(0);
    } else if (nm == "Ts") {
      s.rise = num(0);
    } else if (nm == "Tz") {
      s.h_scale = num(0) / 100.0;
    } else if (nm == "Tf") {
      s.font_size = num(0);
      if (op.operands.size() >= 2 && op.operands[op.operands.size() - 2].isName()) {
        const std::string name = op.operands[op.operands.size() - 2].getName();
        const auto [it, added] = vertical_fonts.try_emplace(name, false);
        if (added) it->second = is_vertical_font(font_resource(resources, name));
        s.vertical = it->second;
      }
    } else if (is_path_construction(nm)) {
      const auto flush_move = [&] {
        if (pending_move) grow(pending_move->first, pending_move->second);
        pending_move.reset();
      };
      if (nm == "m") {
        pending_move = {num(1), num(0)};
      } else if (nm == "re") {
        pending_move.reset();
        grow(num(3), num(2));
        grow(num(3) + num(1), num(2) + num(0));
      } else {
        flush_move();
        if (nm != "h") grow(num(1), num(0));
        if (nm == "c" || nm == "v" || nm == "y") grow(num(3), num(2));
        if (nm == "c") grow(num(5), num(4));
      }
    } else if (is_path_paint(nm)) {
      if (nm != "n") out.paths.push_back(mat_box(s.ctm, path.value_or(PlaceBox{0, 0, 0, 0})));
      path.reset();
      pending_move.reset();
    } else if (nm == "BI") {
      inline_image = true;
    } else if (nm == "EI") {
      if (inline_image) out.images.push_back(mat_box(s.ctm, {0, 0, 1, 1}));
      inline_image = false;
    } else if (nm == "Do" && !op.operands.empty() && op.operands.back().isName()) {
      const int kind = do_kind(op.operands.back().getName());
      if (kind == 1) out.images.push_back(mat_box(s.ctm, {0, 0, 1, 1}));
      if (kind == 2) out.forms.push_back(mat_box(s.ctm, {0, 0, 1, 1}));
    }
    if (!is_show_op(nm)) continue;
    if (non_empty_show(nm, op.operands)) {
      double x = s.line_x, y = s.line_y + s.rise;
      if (nm == "TJ") {  // 첫 글자 앞의 커닝 수는 시작 자리를 옮긴다
        for (auto& item : op.operands.back().getArrayAsVector()) {
          if (item.isString() && !item.getStringValue().empty()) break;
          if (!item.isNumber()) continue;
          const double kern = number_value(item) * s.font_size / 1000.0;
          (s.vertical ? y : x) -= s.vertical ? kern : kern * s.h_scale;
        }
      }
      const Mat6 full = mat_mul(s.tm, s.ctm);
      TextPlace place;
      std::tie(place.x, place.y) = mat_apply(full, x, y);
      const std::size_t axis = s.vertical ? 2 : 0;
      const double len = std::hypot(full[axis], full[axis + 1]);
      if (len > 0) {
        place.dir_x = full[axis] / len;
        place.dir_y = full[axis + 1] / len;
      }
      place.exact = s.fresh;
      out.text.push_back(place);
    }
    // 글자가 없어도 TJ 의 수는 뒤 글을 민다
    if (!op.operands.empty()) s.fresh = false;
  }
  return out;
}

// 콘텐츠에서 기대한 순번들이 제자리인지. 비면 맞다
std::string check_places(const std::vector<ContentOp>& ops, const Mat6& base,
                         QPDFObjectHandle resources, const std::map<int, ExpectedPlaces>& expected,
                         int container) {
  const auto it = expected.find(container);
  if (it == expected.end()) return {};
  return find_place_mismatch(trace_places(ops, base, resources), it->second);
}

RewriteResult rewrite_content(QPDF& owner, const std::string& data, const std::set<int>& ordinals,
                              int ordinal_base, int& needs_displacement,
                              std::vector<std::string>* do_names,
                              const std::vector<ShowOpFit>& fits = {}, int* fitted = nullptr,
                              int* already = nullptr,
                              const std::set<std::string>* known_fonts = nullptr,
                              const ContentShift* shift = nullptr,
                              const std::function<int(const std::string&)>* do_kind = nullptr,
                              SurgeryReport* shift_report = nullptr) {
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
  // 쪽 자원에 없는 글꼴 이름의 Tf 는 지운다 (#248): 줄을 지운 뒤 같은 쪽의 다음 편집에서 PDFium
  // GenerateContent 가 쓰이지 않는 글꼴 자원을 걷어 내면, 표시 연산자만 지운 빈 `BT /F1 11 Tf … ET`
  // 의 Tf 가 없는 이름을 가리킨다(Poppler "Unknown font tag"). 이미 잘못된 연산자라 지워도 그리는
  // 것은 같다
  // 원래부터 자원에 없는 이름을 쓰는 망가진 문서는 건드리지 않도록, 다음 Tf 전까지 남는 표시
  // 연산자가 하나도 없는(= 이 Tf 로 그려지는 글자가 없는) 것만 지운다
  if (known_fonts != nullptr) {
    for (std::size_t i = 0; i < c.ops.size(); ++i) {
      const ContentOp& op = c.ops[i];
      if (op.name != "Tf" || op.operands.size() < 2 ||
          !op.operands[op.operands.size() - 2].isName())
        continue;
      if (known_fonts->count(op.operands[op.operands.size() - 2].getName()) != 0) continue;
      bool draws = false;
      for (std::size_t k = i + 1; k < c.ops.size() && c.ops[k].name != "Tf"; ++k) {
        if (!is_show_op(c.ops[k].name)) continue;
        if (ordinal_of[k] < 0 || ordinals.count(ordinal_of[k]) == 0) {
          draws = true;
          break;
        }
      }
      if (!draws) r.edits.push_back({op.start, op.end, " "});
    }
  }
  if (shift != nullptr && shift_report != nullptr) {
    shift_report->shift_refusal =
        shift_edits(c.ops, data, ordinal_of, *shift, do_kind, r.edits, shift_report->shifted);
  }
  std::sort(r.edits.begin(), r.edits.end(),
            [](const ContentEdit& x, const ContentEdit& y) { return x.start < y.start; });
  r.ops = std::move(c.ops);
  return r;
}

std::string stream_bytes(QPDFObjectHandle h) {
  auto buf = h.getStreamData(qpdf_dl_all);
  return {reinterpret_cast<const char*>(buf->getBuffer()), buf->getSize()};
}

// 쪽의 콘텐츠 스트림들 (/Contents 가 배열이면 순서대로)
std::vector<QPDFObjectHandle> content_streams_of(QPDFPageObjectHelper& page) {
  std::vector<QPDFObjectHandle> out;
  QPDFObjectHandle contents = page.getObjectHandle().getKey("/Contents");
  if (contents.isArray()) {
    for (auto& item : contents.getArrayAsVector()) {
      if (item.isStream()) out.push_back(item);
    }
  } else if (contents.isStream()) {
    out.push_back(contents);
  }
  return out;
}

// 쪽 콘텐츠 스트림의 사용자(쪽) 수 — 여러 쪽의 /Contents 가 같은 스트림을 가리키는 생성 문서(템플릿
// 쪽). 그 스트림을 고치면 분석·검증하지 않은 다른 쪽도 같은 순번의 글리프를 잃으므로 수술은
// 거절한다
std::map<QPDFObjGen, int> content_stream_users(std::vector<QPDFPageObjectHelper>& pages) {
  std::map<QPDFObjGen, int> users;
  for (QPDFPageObjectHelper& p : pages) {
    std::set<QPDFObjGen> seen;  // 한 쪽이 같은 스트림을 두 번 그려도 사용자 1
    for (QPDFObjectHandle& s : content_streams_of(p)) {
      if (s.isIndirect() && seen.insert(s.getObjGen()).second) ++users[s.getObjGen()];
    }
  }
  return users;
}

bool any_shared(const std::vector<QPDFObjectHandle>& streams,
                const std::map<QPDFObjGen, int>& users) {
  for (const QPDFObjectHandle& s : streams) {
    if (!s.isIndirect()) continue;
    if (auto it = users.find(s.getObjGen()); it != users.end() && it->second > 1) return true;
  }
  return false;
}

}  // namespace

Result<SurgeryReport> QpdfTools::remove_text_show_ops(const std::vector<std::uint8_t>& in,
                                                      std::string_view password, int page_index,
                                                      const ShowOpSurgery& ops) {
  SurgeryReport report;
  try {
    const auto owned = open_qpdf_memory(in, password);  // (#264)
    QPDF& q = *owned;
    auto pages = QPDFPageDocumentHelper(q).getAllPages();
    if (page_index < 0 || page_index >= static_cast<int>(pages.size())) {
      return make_error(ErrorCode::kInvalidArgument, "page index out of range");
    }
    QPDFPageObjectHelper& page = pages[static_cast<std::size_t>(page_index)];
    // /Contents 가 배열이면 스트림마다 따로 다룬다 — 하나로 합치면 PDFium 이 뒤의 편집에서 원본
    // 스트림까지 다시 쓴다(손실)
    std::vector<QPDFObjectHandle> streams = content_streams_of(page);
    std::vector<std::string> do_names;
    std::vector<ShowOpFit> page_fits;
    for (const auto& f : ops.fits) {
      if (f.container < 0) page_fits.push_back(f);
    }
    // 쪽 스트림을 고치는 수술이면 다른 쪽과 공유하는 스트림은 거절 (리뷰 F2 — 리댁션과 같은 규칙)
    if ((!ops.page_ordinals.empty() || !page_fits.empty() || ops.shift) &&
        any_shared(streams, content_stream_users(pages))) {
      report.shared_content = 1;
      return report;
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
    // 쪽 글꼴 자원 이름 (/Resources 는 상속될 수 있다). 사전이 없으면 손대지 않는다
    std::set<std::string> known_fonts;
    bool fonts_known = false;
    if (!ops.page_ordinals.empty()) {
      QPDFObjectHandle res = page.getAttribute("/Resources", false);
      QPDFObjectHandle fonts =
          res.isDictionary() ? res.getKey("/Font") : QPDFObjectHandle::newNull();
      if (fonts.isDictionary()) {
        for (const auto& key : fonts.getKeys()) known_fonts.insert(key);
        fonts_known = true;
      }
    }
    // Do 의 종류 (1 이미지, 2 Form, 0 그 밖) — 내리기 순번용 (#252)
    QPDFObjectHandle page_resources = page.getAttribute("/Resources", false);
    const std::function<int(const std::string&)> do_kind = do_kind_of(page_resources);
    RewriteResult r = rewrite_content(q, joined, ops.page_ordinals, 0, report.needs_displacement,
                                      &do_names, page_fits, &report.fitted, &report.already_fitted,
                                      fonts_known ? &known_fonts : nullptr,
                                      ops.shift ? &*ops.shift : nullptr, &do_kind, &report);
    if (!report.shift_refusal.empty()) return report;
    if (r.dangling)
      return make_error(ErrorCode::kUnsupported, "content stream ends inside an operator");
    for (std::size_t k = 0; k < streams.size(); ++k) {
      bool changed = false;
      const std::string out =
          apply_edits(joined, r.edits, segments[k].first, segments[k].second, &changed);
      if (changed) set_content(streams[k], out);
    }
    report.page_show_ops = r.show_ops;
    report.place_mismatch =
        check_places(r.ops, {1, 0, 0, 1, 0, 0}, page_resources, ops.expected, -1);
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
        if (report.place_mismatch.empty()) {
          QPDFObjectHandle form_resources = form.getDict().getKey("/Resources");
          report.place_mismatch = check_places(
              fr.ops, matrix_of(form.getDict().getKey("/Matrix")),
              form_resources.isDictionary() ? form_resources : resources, ops.expected, form_index);
        }
        bool changed = false;
        const std::string out = apply_edits(form_data, fr.edits, 0, form_data.size(), &changed);
        if (changed) set_content(form, out);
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

// ---- 순서 바꾸기 (#331) ----
namespace {

constexpr Mat6 kIdentity{1, 0, 0, 1, 0, 0};

std::optional<Mat6> mat_inverse(const Mat6& m) {
  const double det = m[0] * m[3] - m[1] * m[2];
  if (std::abs(det) < 1e-12) return std::nullopt;
  const Mat6 l{m[3] / det, -m[1] / det, -m[2] / det, m[0] / det, 0, 0};
  return Mat6{l[0], l[1], l[2], l[3], -(m[4] * l[0] + m[5] * l[2]), -(m[4] * l[1] + m[5] * l[3])};
}
bool near_identity(const Mat6& m) {
  for (std::size_t i = 0; i < 6; ++i)
    if (std::abs(m[i] - kIdentity[i]) > 1e-6) return false;
  return true;
}

// 그림 블록이 기대는 상태: 좌표 변환과 ExtGState (색·선은 이미지에 쓰이지 않는다)
struct ImageState {
  Mat6 ctm = kIdentity;
  std::vector<std::string> gs;
  bool clipped = false;
  std::vector<ImageState> saved;
  void apply(const ContentOp& op) {
    if (op.name == "q") {
      ImageState copy = *this;
      copy.saved.clear();
      saved.push_back(std::move(copy));
    } else if (op.name == "Q") {
      if (saved.empty()) return;
      ImageState top = std::move(saved.back());
      saved.pop_back();
      ctm = top.ctm;
      gs = std::move(top.gs);
      clipped = top.clipped;
    } else if (op.name == "cm" && op.operands.size() >= 6) {
      Mat6 m{};
      for (std::size_t k = 0; k < 6; ++k) {
        const QPDFObjectHandle& h = op.operands[op.operands.size() - 6 + k];
        m[k] = number_value(h);
      }
      ctm = mat_mul(m, ctm);
    } else if (op.name == "gs" && !op.operands.empty() && op.operands.back().isName()) {
      gs.push_back(op.operands.back().unparse());
    } else if (op.name == "W" || op.name == "W*") {
      clipped = true;
    }
  }
};

bool paints(const ContentOp& op) {
  if (is_show_op(op.name)) return non_empty_show(op.name, op.operands);
  return op.name == "Do" || op.name == "BI" || op.name == "sh" ||
         (is_path_paint(op.name) && op.name != "n");
}

bool begins_mark(const ContentOp& op, std::string_view mark_id) {
  if (op.name != "BDC" || op.operands.size() < 2) return false;
  const QPDFObjectHandle& tag = op.operands[op.operands.size() - 2];
  QPDFObjectHandle dict = op.operands.back();
  if (!tag.isNameAndEquals("/OnPdf") || !dict.isDictionary()) return false;
  QPDFObjectHandle id = dict.getKey("/id");
  return id.isString() && (id.getUTF8Value() == mark_id || id.getStringValue() == mark_id);
}

}  // namespace

Result<ReorderReport> QpdfTools::reorder_content_stream(const std::vector<std::uint8_t>& in,
                                                        std::string_view password, int page_index,
                                                        std::string_view mark_id, bool to_front) {
  ReorderReport report;
  const auto refuse = [&](const char* why) {
    report.refusal = why;
    return report;
  };
  try {
    const auto owned = open_qpdf_memory(in, password);  // (#264)
    QPDF& q = *owned;
    auto pages = QPDFPageDocumentHelper(q).getAllPages();
    if (page_index < 0 || page_index >= static_cast<int>(pages.size()))
      return make_error(ErrorCode::kInvalidArgument, "page index out of range");
    QPDFPageObjectHelper& page = pages[static_cast<std::size_t>(page_index)];
    std::vector<QPDFObjectHandle> streams = content_streams_of(page);
    std::string joined;
    std::vector<std::pair<std::size_t, std::size_t>> ranges;  // 이어 붙인 바이트에서 스트림 자리
    for (QPDFObjectHandle& stream : streams) {
      if (!joined.empty()) joined += '\n';
      const std::size_t from = joined.size();
      joined += stream_bytes(stream);
      ranges.emplace_back(from, joined.size());
    }
    CollectOps parsed;
    auto scratch = QPDFObjectHandle::newStream(&q, joined);  // 파서용 임시 객체
    QPDFObjectHandle::parseContentStream(scratch, &parsed);
    if (parsed.dangling) return refuse("dangling");
    const std::vector<ContentOp>& ops = parsed.ops;

    // 1. 그 객체의 마크 블록 `/OnPdf <<…>> BDC … EMC`: 그리기 하나, q/Q 가 닫혀 있다
    std::size_t first = ops.size();
    ImageState here;
    for (std::size_t k = 0; k < ops.size(); ++k) {
      if (begins_mark(ops[k], mark_id)) {
        first = k;
        break;
      }
      here.apply(ops[k]);
    }
    if (first == ops.size()) return refuse("not-found");
    if (here.clipped) return refuse("clip");
    std::size_t last = first;
    int marks = 0, depth = 0, painted = 0;
    for (; last < ops.size(); ++last) {
      const ContentOp& op = ops[last];
      if (op.name == "BDC" || op.name == "BMC") ++marks;
      if (op.name == "q") ++depth;
      if (op.name == "Q" && --depth < 0) return refuse("unbalanced");
      if (op.name == "cm" && depth == 0) return refuse("unbalanced");
      if (op.name == "BT" || op.name == "ET") return refuse("mixed");
      if (paints(op)) ++painted;
      if (op.name == "EMC" && --marks == 0) break;
    }
    if (last == ops.size() || depth != 0) return refuse("unbalanced");
    if (painted != 1) return refuse("mixed");
    for (std::size_t k = first + 1; k <= last; ++k)
      if (begins_mark(ops[k], mark_id)) return refuse("mixed");
    bool already = true;
    for (std::size_t k = to_front ? last + 1 : 0; k < (to_front ? ops.size() : first); ++k)
      already = already && !paints(ops[k]);
    if (already) return refuse("already");

    // 2. 블록을 잘라 낸 나머지. 스트림은 고치지 않고 이 쪽 전용 사본으로 바꾼다 (공유 스트림).
    // 남은 것이 아무것도 그리지 않고 상태도 남기지 않으면 스트림째 뺀다
    const std::size_t cut_from = ops[first].start, cut_to = ops[last].end;
    const std::vector<ContentEdit> cut{{cut_from, cut_to, " "}};
    std::vector<QPDFObjectHandle> rest;
    for (std::size_t k = 0; k < streams.size(); ++k) {
      const auto [from, to] = ranges[k];
      if (cut_to <= from || cut_from >= to) {
        rest.push_back(streams[k]);
        continue;
      }
      bool needed = cut_from < from || cut_to > to;  // 블록이 스트림을 넘어간다
      int level = 0;
      for (std::size_t n = 0; n < ops.size() && !needed; ++n) {
        if (ops[n].start < from || ops[n].start >= to || (n >= first && n <= last)) continue;
        const std::string& name = ops[n].name;
        if (name == "q") {
          ++level;
        } else if (name == "Q") {
          needed = --level < 0;
        } else {
          needed = level == 0 || paints(ops[n]);
        }
      }
      if (!needed && level == 0) continue;
      rest.push_back(QPDFObjectHandle::newStream(&q, apply_edits(joined, cut, from, to, nullptr)));
    }

    // 3. 새 스트림: P × (새 자리의 변환) = 원래 변환
    ImageState after;
    if (to_front) {
      for (std::size_t k = 0; k < ops.size(); ++k)
        if (k < first || k > last) after.apply(ops[k]);
      if (after.clipped) return refuse("clip");  // 남은 내용이 끝에 클립을 남긴다 (리뷰 I1)
    }
    const auto inverse = mat_inverse(after.ctm);
    if (!inverse || !mat_inverse(here.ctm)) return refuse("singular");
    const Mat6 fix = mat_mul(here.ctm, *inverse);
    std::string body = "q\n";
    if (!near_identity(fix)) {
      for (const double v : fix) body += QPDFObjectHandle::newReal(v, 9).unparse() + " ";
      body += "cm\n";
    }
    for (const std::string& name : here.gs) body += name + " gs\n";
    body.append(joined, cut_from, cut_to - cut_from);
    body += "\nQ\n";
    const std::vector<QPDFObjectHandle> moved{QPDFObjectHandle::newStream(&q, body)};
    // 배열은 이 쪽 전용으로 새로 만든다 — 다른 쪽과 공유하던 배열·스트림은 그대로
    std::vector<QPDFObjectHandle> order = to_front ? rest : moved;
    const std::vector<QPDFObjectHandle>& tail = to_front ? moved : rest;
    order.insert(order.end(), tail.begin(), tail.end());
    page.getObjectHandle().replaceKey("/Contents", QPDFObjectHandle::newArray(order));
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

// ---- 원본 객체 옮기기·크기 (#463 이미지·#465 글) ----
namespace {

// 클립 하나의 경계. 축에 맞는 사각형이 아니거나 모르는 가림(글자 클립·소프트 마스크)이면 nullopt
using ClipBox = std::optional<PlaceBox>;

bool box_contains(const PlaceBox& outer, const PlaceBox& inner) {
  constexpr double kSlack = 0.1;
  return outer[0] <= inner[0] + kSlack && outer[1] <= inner[1] + kSlack &&
         outer[2] >= inner[2] - kSlack && outer[3] >= inner[3] - kSlack;
}

// 점들이 축에 맞는 사각형 하나의 꼭짓점을 차례로 돈 것인가
ClipBox rect_of_points(const std::vector<std::pair<double, double>>& points) {
  if (points.size() < 4 || points.size() > 5) return std::nullopt;
  if (points.size() == 5 && (std::abs(points[4].first - points[0].first) > 1e-3 ||
                             std::abs(points[4].second - points[0].second) > 1e-3))
    return std::nullopt;
  PlaceBox box{1e300, 1e300, -1e300, -1e300};
  for (std::size_t k = 0; k < 4; ++k) {
    const auto [x, y] = points[k];
    const auto [nx, ny] = points[(k + 1) % 4];
    const bool horizontal = std::abs(y - ny) < 1e-3, vertical = std::abs(x - nx) < 1e-3;
    const auto [ox, oy] = points[(k + 2) % 4];
    const bool next_horizontal = std::abs(oy - ny) < 1e-3, next_vertical = std::abs(ox - nx) < 1e-3;
    if (!(horizontal && next_vertical) && !(vertical && next_horizontal)) return std::nullopt;
    box = {std::min(box[0], x), std::min(box[1], y), std::max(box[2], x), std::max(box[3], y)};
  }
  return box;
}

struct PlacementState {
  Mat6 ctm = kIdentity;
  std::vector<ClipBox> clips;
  // 글 상태. 글 행렬도 q/Q 로 저장·복원된다 (PDFium 과 같다). 선형부만 쓴다
  Mat6 tm = kIdentity;
  double render_mode = 0, rise = 0, h_scale = 1, font_size = 0;
  bool font_known = false;  // 크기를 알고 가로쓰기다
};
struct OpenBlock {
  std::size_t op = 0;  // q 의 자리
  PlacementState at;   // q 시점 (블록 바깥) 의 상태
  bool in_text = false;
};
// 옮길 객체 하나
struct Relocated {
  std::size_t first = 0, last = 0;  // 그리는 연산자 (인라인 이미지는 BI … EI)
  bool text = false;
  bool in_text = false;
  PlacementState at;
  std::vector<OpenBlock> around;
  PlaceBox box{};  // 옛 자리
};

std::string matrix_bytes(const Mat6& m) {
  std::string out;
  for (const double v : m)
    out += QPDFObjectHandle::newReal(std::abs(v) < 1e-9 ? 0.0 : v, 9).unparse() + " ";
  return out;
}

Mat6 cm_operands(const ContentOp& op) {
  Mat6 m{};
  if (op.operands.size() < 6) return kIdentity;
  for (std::size_t k = 0; k < 6; ++k) {
    const QPDFObjectHandle& h = op.operands[op.operands.size() - 6 + k];
    m[k] = number_value(h);
  }
  return m;
}

// 수 하나뿐인 TJ 면 그 수
std::optional<double> lone_kern(const ContentOp& op) {
  if (op.name != "TJ" || op.operands.size() != 1 || !op.operands[0].isArray() ||
      op.operands[0].getArrayNItems() != 1)
    return std::nullopt;
  QPDFObjectHandle item = op.operands[0].getArrayItem(0);
  return item.isNumber() ? std::optional<double>(number_value(item)) : std::nullopt;
}

// 표시 연산자 하나를 그 자리에서 옮긴다: 가로는 앞뒤 TJ 수(합이 0), 세로는 글 올림(Ts). 글 행렬과
// 줄 위치가 그대로라 같은 BT 에서 이어지는 글이 밀리지 않는다 (Td 는 이어짐을 끊는다)
std::string text_edit(const std::vector<ContentOp>& ops, const std::string& data,
                      const Relocated& item, const Mat6& transform,
                      std::vector<ContentEdit>& edits) {
  const PlacementState& at = item.at;
  const double unit = at.font_size * at.h_scale / 1000.0;
  if (!at.font_known || std::abs(unit) < 1e-9) return "font";
  const auto inverse = mat_inverse(mat_mul(at.tm, at.ctm));
  if (!inverse) return "singular";
  const double dx = transform[4], dy = transform[5];
  double kern = -(dx * (*inverse)[0] + dy * (*inverse)[2]) / unit;
  double rise = at.rise + dx * (*inverse)[1] + dy * (*inverse)[3];
  const auto before = [&](double r) { return real(rise) + " Ts [" + real(r) + "] TJ "; };
  const auto after = [&](double r, double old_rise) {
    return " [" + real(-r) + "] TJ " + real(old_rise) + " Ts";
  };
  const std::size_t i = item.first;
  const ContentOp& op = ops[i];
  // 앞선 이동이 감싼 모양이면 그 값을 고친다 — 연타해도 겹이 쌓이지 않는다
  if (i >= 2 && i + 2 < ops.size() && ops[i - 2].name == "Ts" && ops[i + 2].name == "Ts" &&
      ops[i + 2].operands.size() == 1 && ops[i + 2].operands[0].isNumber() &&
      (op.name == "Tj" || op.name == "TJ")) {
    const auto lead = lone_kern(ops[i - 1]), trail = lone_kern(ops[i + 1]);
    if (lead && trail && std::abs(*lead + *trail) < 1e-6) {
      kern += *lead;
      edits.push_back({ops[i - 2].start, op.start, before(kern)});
      edits.push_back(
          {op.end, ops[i + 2].end, after(kern, ops[i + 2].operands[0].getNumericValue())});
      return {};
    }
  }
  std::string lead, show = data.substr(op.start, op.end - op.start);
  if (op.name == "'" || op.name == "\"") {  // 줄 바꿈이 먼저다
    if (op.operands.empty()) return "font";
    if (op.name == "\"" && op.operands.size() >= 3)
      lead = op.operands[op.operands.size() - 3].unparse() + " Tw " +
             op.operands[op.operands.size() - 2].unparse() + " Tc ";
    lead += "T* ";
    show = op.operands.back().unparse() + " Tj";
  }
  edits.push_back({op.start, op.end, lead + before(kern) + show + after(kern, at.rise)});
  return {};
}

// 고른 객체의 자리만 바꾸는 편집. 객체를 자르는 클립은 함께 옮겨야 모양이 남는다 → 바깥에 남는
// 클립이 옛 자리와 새 자리를 모두 담는 가장 작은 q … Q 블록(없으면 연산자 자신)을 고른다. 블록은
// 고른 객체만 그려야 한다. 거절이면 사유
std::string relocation_edits(const std::vector<ContentOp>& ops, const std::string& data,
                             const std::function<int(const std::string&)>& do_kind,
                             QPDFObjectHandle resources, const ContentRelocation& edit,
                             std::vector<ContentEdit>& edits) {
  PlacementState now;
  std::vector<OpenBlock> open;
  std::vector<std::pair<double, double>> points;
  bool path_rect = true, path_clip = false, in_text = false, text_clip = false;
  int images = 0, texts = 0;
  std::size_t open_bi = ops.size();
  std::vector<Relocated> items;
  std::set<std::size_t> painted_by_us;  // 고른 객체를 그리는 연산자 (paints() 기준)
  const auto found_image = [&](std::size_t from, std::size_t to) {
    if (edit.image != images++) return;
    items.push_back({from, to, false, in_text, now, open, mat_box(now.ctm, {0, 0, 1, 1})});
    painted_by_us.insert(from);
  };
  for (std::size_t i = 0; i < ops.size(); ++i) {
    const ContentOp& op = ops[i];
    const std::string& nm = op.name;
    const auto number = [&](std::size_t from_end) {
      if (op.operands.size() < from_end) return 0.0;
      const QPDFObjectHandle& h = op.operands[op.operands.size() - from_end];
      return number_value(h);
    };
    if (nm == "q") {
      open.push_back({i, now, in_text});
    } else if (nm == "Q") {
      if (!open.empty()) {
        now = std::move(open.back().at);
        open.pop_back();
      }
    } else if (nm == "cm") {
      now.ctm = mat_mul(cm_operands(op), now.ctm);
    } else if (nm == "BT") {
      in_text = true;
      text_clip = false;
      now.tm = kIdentity;
    } else if (nm == "ET") {
      in_text = false;
      if (text_clip) now.clips.push_back(std::nullopt);
    } else if (nm == "Tm") {
      now.tm = cm_operands(op);
    } else if (nm == "Tr") {
      now.render_mode = number(1);
    } else if (nm == "Ts") {
      now.rise = number(1);
    } else if (nm == "Tz") {
      now.h_scale = number(1) / 100.0;
    } else if (nm == "Tf") {
      now.font_size = number(1);
      now.font_known = op.operands.size() >= 2 && op.operands[op.operands.size() - 2].isName() &&
                       !is_vertical_font(
                           font_resource(resources, op.operands[op.operands.size() - 2].getName()));
    } else if (is_show_op(nm)) {
      text_clip = text_clip || now.render_mode >= 4;
      if (non_empty_show(nm, op.operands)) {
        if (const auto it = edit.text.find(texts++); it != edit.text.end()) {
          items.push_back({i, i, true, in_text, now, open, it->second});
          painted_by_us.insert(i);
        }
      }
    } else if (nm == "gs" && !op.operands.empty() && op.operands.back().isName()) {
      QPDFObjectHandle states =
          resources.isDictionary() ? resources.getKey("/ExtGState") : QPDFObjectHandle::newNull();
      QPDFObjectHandle state = states.isDictionary() ? states.getKey(op.operands.back().getName())
                                                     : QPDFObjectHandle::newNull();
      // 소프트 마스크는 gs 시점의 좌표에 놓인다 — 클립처럼 객체와 함께 옮겨야 한다
      if (state.isDictionary() && state.getKey("/SMask").isDictionary())
        now.clips.push_back(std::nullopt);
      if (state.isDictionary() && state.hasKey("/Font")) now.font_known = false;
    } else if (nm == "re") {
      const double x = number(4), y = number(3), w = number(2), h = number(1);
      for (const auto& [px, py] :
           {std::pair{x, y}, std::pair{x + w, y}, std::pair{x + w, y + h}, std::pair{x, y + h}})
        points.push_back(mat_apply(now.ctm, px, py));
    } else if (nm == "m" || nm == "l") {
      points.push_back(mat_apply(now.ctm, number(2), number(1)));
    } else if (nm == "c" || nm == "v" || nm == "y") {
      path_rect = false;
    } else if (nm == "W" || nm == "W*") {
      path_clip = true;
    } else if (is_path_paint(nm)) {
      if (path_clip) now.clips.push_back(path_rect ? rect_of_points(points) : std::nullopt);
      points.clear();
      path_rect = true;
      path_clip = false;
    } else if (nm == "Do" && !op.operands.empty() && op.operands.back().isName()) {
      if (do_kind(op.operands.back().getName()) == 1) found_image(i, i);
    } else if (nm == "BI") {
      open_bi = i;
    } else if (nm == "EI" && open_bi < i) {
      found_image(open_bi, i);
      open_bi = ops.size();
    }
  }
  if ((edit.image && images != edit.image_count) ||
      (!edit.text.empty() && texts != edit.text_count) ||
      items.size() != edit.text.size() + (edit.image ? 1 : 0))
    return "count";

  // 쪽 밖은 어차피 보이지 않는다
  const auto visible = [&](const PlaceBox& b) {
    return PlaceBox{std::max(b[0], edit.page_box[0]), std::max(b[1], edit.page_box[1]),
                    std::min(b[2], edit.page_box[2]), std::min(b[3], edit.page_box[3])};
  };
  const auto free_of = [&](const std::vector<ClipBox>& clips, const PlaceBox& box) {
    return std::all_of(clips.begin(), clips.end(), [&](const ClipBox& c) {
      return c && box_contains(*c, visible(box)) &&
             box_contains(*c, visible(mat_box(edit.transform, box)));
    });
  };
  // M × outer × T = M' × outer. 블록 바로 앞뒤가 `q … cm` · `Q` 이면(생성기의 보통 모양이자 앞선
  // 편집이 감싼 모양) 그 cm 을 고쳐 쓰고, 아니면 새로 감싼다 — 연타해도 겹이 쌓이지 않는다
  const auto fixed = [&](const Mat6& m, const Mat6& base) -> std::optional<std::string> {
    const auto inverse = mat_inverse(base);
    if (!inverse) return std::nullopt;
    return matrix_bytes(mat_mul(mat_mul(mat_mul(m, base), edit.transform), *inverse)) + "cm";
  };
  const auto replace_cm = [&](std::size_t at, const Mat6& base) -> std::string {
    const auto text = fixed(cm_operands(ops[at]), base);
    if (!text) return "singular";
    edits.push_back({ops[at].start, ops[at].end, *text});
    return {};
  };
  const auto move_range = [&](std::size_t first, std::size_t last,
                              const Mat6& outer) -> std::string {
    if (first >= 2 && last + 1 < ops.size() && ops[first - 1].name == "cm" &&
        ops[first - 1].operands.size() == 6 && ops[first - 2].name == "q" &&
        ops[last + 1].name == "Q") {
      const auto inverse = mat_inverse(cm_operands(ops[first - 1]));
      if (!inverse) return "singular";
      return replace_cm(first - 1, mat_mul(*inverse, outer));
    }
    if (ops[first].name == "q" && ops[first + 1].name == "cm" &&
        ops[first + 1].operands.size() == 6)
      return replace_cm(first + 1, outer);
    const auto wrap = fixed(kIdentity, outer);
    if (!wrap) return "singular";
    const std::size_t from = ops[first].start, to = ops[last].end;
    edits.push_back({from, to, "q " + *wrap + " " + data.substr(from, to - from) + " Q"});
    return {};
  };
  struct Block {
    std::size_t last = 0;
    Mat6 outer = kIdentity;
  };
  std::map<std::size_t, Block> blocks;  // 여는 q 의 자리 → 옮길 블록
  std::vector<const Relocated*> in_place;
  for (const Relocated& item : items) {
    if (item.in_text && !item.text) return "in-text-object";
    if (free_of(item.at.clips, item.box)) {
      in_place.push_back(&item);
      continue;
    }
    bool chosen = false;
    for (auto block = item.around.rbegin(); block != item.around.rend() && !chosen; ++block) {
      int depth = 0;
      std::size_t end = block->op;
      bool only_ours = true;
      for (; end < ops.size(); ++end) {
        if (ops[end].name == "q") ++depth;
        if (paints(ops[end]) && !painted_by_us.contains(end)) only_ours = false;
        if (ops[end].name == "Q" && --depth == 0) break;
      }
      if (end == ops.size() || !only_ours) return "clip";  // 다른 내용도 함께 잘리는 클립
      if (block->in_text) continue;
      // 블록 안의 고른 객체가 모두 바깥 클립에 걸리지 않아야 한다
      bool free = true;
      for (const Relocated& other : items)
        if (other.first > block->op && other.last < end)
          free = free && free_of(block->at.clips, other.box);
      if (!free) continue;
      blocks[block->op] = {end, block->at.ctm};
      chosen = true;
    }
    if (!chosen) return "clip";
  }
  // 바깥 블록이 이미 옮기는 것은 두 번 옮기지 않는다
  const auto covered = [&](std::size_t first) {
    return std::any_of(blocks.begin(), blocks.end(),
                       [&](const auto& b) { return b.first < first && first < b.second.last; });
  };
  for (const auto& [first, block] : blocks) {
    if (covered(first)) continue;
    if (auto why = move_range(first, block.last, block.outer); !why.empty()) return why;
  }
  for (const Relocated* item : in_place) {
    if (covered(item->first)) continue;
    const std::string why = item->text ? text_edit(ops, data, *item, edit.transform, edits)
                                       : move_range(item->first, item->last, item->at.ctm);
    if (!why.empty()) return why;
  }
  // "Td[(…)]TJ" 처럼 붙여 쓴 내용: 넣는 글이 앞뒤 연산자와 한 낱말이 되지 않게 띄운다
  const auto spaced = [&](std::size_t at) {
    return at >= data.size() || std::string_view(" \t\r\n\f").contains(data[at]);
  };
  for (ContentEdit& e : edits) {
    if (e.start > 0 && !spaced(e.start - 1)) e.text.insert(0, 1, ' ');
    if (!spaced(e.end)) e.text += ' ';
  }
  std::sort(edits.begin(), edits.end(),
            [](const ContentEdit& a, const ContentEdit& b) { return a.start < b.start; });
  return {};
}

}  // namespace

Result<RelocationReport> QpdfTools::relocate(const std::vector<std::uint8_t>& in,
                                             std::string_view password, int page_index,
                                             const ContentRelocation& edit) {
  RelocationReport report;
  const auto refuse = [&](std::string why) {
    report.refusal = std::move(why);
    return report;
  };
  try {
    const auto owned = open_qpdf_memory(in, password);  // (#264)
    QPDF& q = *owned;
    auto pages = QPDFPageDocumentHelper(q).getAllPages();
    if (page_index < 0 || page_index >= static_cast<int>(pages.size()))
      return make_error(ErrorCode::kInvalidArgument, "page index out of range");
    QPDFPageObjectHelper& page = pages[static_cast<std::size_t>(page_index)];
    std::vector<QPDFObjectHandle> streams = content_streams_of(page);
    if (any_shared(streams, content_stream_users(pages))) return refuse("shared-content");
    std::string joined;
    std::vector<std::pair<std::size_t, std::size_t>> segments;
    for (QPDFObjectHandle& stream : streams) {
      if (!joined.empty()) joined += '\n';
      const std::size_t from = joined.size();
      joined += stream_bytes(stream);
      segments.emplace_back(from, joined.size());
    }
    CollectOps parsed;
    auto scratch = QPDFObjectHandle::newStream(&q, joined);  // 파서용 임시 객체
    QPDFObjectHandle::parseContentStream(scratch, &parsed);
    if (parsed.dangling) return refuse("dangling");
    QPDFObjectHandle resources = page.getAttribute("/Resources", false);
    if (!check_places(parsed.ops, kIdentity, resources, {{-1, edit.expected}}, -1).empty())
      return refuse("object-map-mismatch");
    std::vector<ContentEdit> edits;
    if (auto why =
            relocation_edits(parsed.ops, joined, do_kind_of(resources), resources, edit, edits);
        !why.empty())
      return refuse(std::move(why));
    for (std::size_t k = 0; k < streams.size(); ++k) {
      bool changed = false;
      const std::string out =
          apply_edits(joined, edits, segments[k].first, segments[k].second, &changed);
      if (changed) set_content(streams[k], out);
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

// ---- 리댁션 수술 (#207) ----
namespace {

// 글꼴 사전의 코드 길이: 1 = 단순 글꼴(1바이트), 2 = Type0 /Identity-H, -1 = 세로쓰기(Identity-V),
// 0 = 판정 불가(다른 CMap — 코드 경계를 모른다, P1)
int code_bytes_of(QPDFObjectHandle font) {
  if (!font.isDictionary()) return 0;
  QPDFObjectHandle subtype = font.getKey("/Subtype");
  if (!subtype.isNameAndEquals("/Type0")) return 1;
  QPDFObjectHandle encoding = font.getKey("/Encoding");
  if (encoding.isNameAndEquals("/Identity-H")) return 2;
  if (encoding.isNameAndEquals("/Identity-V")) return -1;
  return 0;
}

// 표시 연산자 피연산자를 코드·수치 열로 펼친 것
struct ShowPiece {
  bool is_number = false;
  double number = 0.0;
  std::string bytes;  // 문자열 바이트
};

std::vector<ShowPiece> show_pieces(const ContentOp& op) {
  std::vector<ShowPiece> pieces;
  if (op.operands.empty()) return pieces;
  const QPDFObjectHandle& last = op.operands.back();
  if (op.name == "TJ" && last.isArray()) {
    for (auto& item : last.getArrayAsVector()) {
      if (item.isString()) {
        pieces.push_back({false, 0.0, item.getStringValue()});
      } else if (item.isNumber()) {
        pieces.push_back({true, number_value(item), {}});
      }
    }
  } else if (last.isString()) {
    pieces.push_back({false, 0.0, last.getStringValue()});
  }
  return pieces;
}

std::string number_text(double v) {
  return QPDFObjectHandle::newReal(v, 3).unparse();
}

// 연산자 하나를 글리프 단위로 잘라 `[…] TJ` 로. 실패면 거절 사유
std::optional<std::string> split_show_op(const ContentOp& op, int code_bytes,
                                         const ShowOpRedaction& red, bool follower_shifts,
                                         std::string* out, int* removed) {
  const std::vector<ShowPiece> pieces = show_pieces(op);
  // 추출 글리프 순번 → 코드 순번. PDFium 추출(CloseTempLine)은 공백 뒤의 공백을 접으므로 단순
  // 글꼴의 코드 32 가 코드 32 바로 뒤에 오면 추출에 없다 — 그 코드는 앞 글리프의 구간에 딸려 간다
  std::vector<int> code_of_glyph;
  int codes = 0;
  bool prev_space = false;
  for (const ShowPiece& p : pieces) {
    if (p.is_number) continue;
    if (p.bytes.size() % static_cast<std::size_t>(code_bytes) != 0) return "glyph-mismatch";
    for (std::size_t i = 0; i < p.bytes.size(); i += static_cast<std::size_t>(code_bytes)) {
      const bool space = code_bytes == 1 && p.bytes[i] == ' ';
      if (!(space && prev_space)) code_of_glyph.push_back(codes);
      prev_space = space;
      ++codes;
    }
  }
  code_of_glyph.push_back(codes);
  if (static_cast<int>(code_of_glyph.size()) - 1 != red.glyph_count) return "glyph-mismatch";
  const auto run_of = [&](int code) -> const GlyphRun* {
    for (const GlyphRun& r : red.runs) {
      if (r.first < 0 || r.first + r.count >= static_cast<int>(code_of_glyph.size())) continue;
      const int from = code_of_glyph[static_cast<std::size_t>(r.first)];
      const int to = code_of_glyph[static_cast<std::size_t>(r.first + r.count)];
      if (code >= from && code < to) return &r;
    }
    return nullptr;
  };
  std::string prefix;
  if (op.name == "'") {
    prefix = "T* ";
  } else if (op.name == "\"") {
    const std::size_t m = op.operands.size();
    if (m >= 3)
      prefix = op.operands[m - 3].unparse() + " Tw " + op.operands[m - 2].unparse() + " Tc ";
    prefix += "T* ";
  }
  std::string array = "[";
  std::string current;  // 유지한 코드
  const auto flush = [&] {
    if (current.empty()) return;
    array += " " + QPDFObjectHandle::newString(current).unparseBinary();
    current.clear();
  };
  // 수치는 앞에 공백을 둔다 — "-500-2719" 처럼 붙으면 한 토큰으로 읽혀 두 번째 수치가 사라진다
  const auto put_number = [&](double v) { array += " " + number_text(v); };
  bool in_run = false;
  double run_adjust = 0.0;
  int g = 0;
  for (const ShowPiece& p : pieces) {
    if (p.is_number) {
      if (in_run) continue;  // 지운 글리프와 다음 유지 글리프 사이의 수치는 측정값에 들어 있다
      flush();
      put_number(p.number);
      continue;
    }
    for (std::size_t i = 0; i + static_cast<std::size_t>(code_bytes) <= p.bytes.size();
         i += static_cast<std::size_t>(code_bytes), ++g) {
      if (const GlyphRun* r = run_of(g); r != nullptr) {
        if (!in_run) {
          flush();
          in_run = true;
          run_adjust = r->adjust;
        }
        ++*removed;
        continue;
      }
      if (in_run) {
        put_number(run_adjust);
        in_run = false;
      }
      current.append(p.bytes, i, static_cast<std::size_t>(code_bytes));
    }
  }
  flush();
  if (in_run) {
    if (red.tail_adjust) {
      put_number(*red.tail_adjust);
    } else if (follower_shifts) {
      return "displacement";
    }
  }
  array += " ]";
  *out = " " + prefix + array + " TJ ";
  return std::nullopt;
}

struct RedactRewrite {
  std::vector<ContentEdit> edits;
  int show_ops = 0;
  int image_ops = 0;
  bool dangling = false;
  std::string refusal;
  int refused_ordinal = -1;
  int glyphs = 0;
  int images = 0;
  std::vector<std::string> do_names;          // 모든 Do (Form 순번용)
  std::vector<std::string> removed_do_names;  // 지운 이미지 Do 이름
  std::set<std::string> kept_do_names;        // 남은 Do 이름 (자원 정리 판단)
  std::vector<int>
      touched_mcids;  // 지운 것을 감싼 마크 콘텐츠의 /MCID (구조 트리 대체 문자열 제거)
  std::vector<std::pair<QPDFObjectHandle, std::string>>
      touched_properties;  // 이름 자원 속성 사전 + 이름 — 자원 쪽의 대체 문자열도 뺀다
};

// 값 안에 간접 참조가 있는가 (인라인 사전으로 옮길 수 없다)
bool contains_indirect(QPDFObjectHandle v, int depth = 0) {
  if (v.isIndirect()) return true;
  if (depth > 16) return true;
  if (v.isDictionary()) {
    for (const auto& [k, item] : v.ditems())
      if (contains_indirect(item, depth + 1)) return true;
  } else if (v.isArray()) {
    for (auto& item : v.getArrayAsVector())
      if (contains_indirect(item, depth + 1)) return true;
  }
  return false;
}

constexpr const char* kAlternateTextKeys[] = {"/ActualText", "/Alt", "/E"};

bool has_alternate_text(QPDFObjectHandle dict) {
  for (const char* k : kAlternateTextKeys)
    if (dict.hasKey(k)) return true;
  return false;
}

void strip_alternate_text(QPDFObjectHandle dict) {
  for (const char* k : kAlternateTextKeys)
    if (dict.hasKey(k)) dict.removeKey(k);
}

QPDFObjectHandle property_resource(QPDFObjectHandle resources, const std::string& name) {
  if (!resources.isDictionary()) return QPDFObjectHandle::newNull();
  QPDFObjectHandle props = resources.getKey("/Properties");
  if (!props.isDictionary()) return QPDFObjectHandle::newNull();
  return props.getKey(name);
}

RedactRewrite rewrite_for_redaction(QPDF& owner, const std::string& data,
                                    QPDFObjectHandle resources, QPDFObjectHandle page_resources,
                                    const std::vector<ShowOpRedaction>& show_ops,
                                    const std::set<int>& image_ordinals, const Mat6& base,
                                    const std::map<int, ExpectedPlaces>& expected, int container) {
  CollectOps c;
  auto stream = QPDFObjectHandle::newStream(&owner, data);
  QPDFObjectHandle::parseContentStream(stream, &c);
  RedactRewrite r;
  r.dangling = c.dangling;
  QPDFObjectHandle xobjects =
      resources.isDictionary() ? resources.getKey("/XObject") : QPDFObjectHandle::newNull();
  const auto xobject_of = [&](const std::string& name) {
    return xobjects.isDictionary() ? xobjects.getKey(name) : QPDFObjectHandle::newNull();
  };
  std::vector<int> ordinal_of(c.ops.size(), -1);
  std::vector<int> image_of(c.ops.size(), -1);
  std::vector<std::size_t> image_end(c.ops.size(), 0);  // 인라인 이미지는 EI 까지
  std::vector<std::string> font_at(c.ops.size());
  int n = 0, m = 0;
  std::string font;
  std::vector<std::string> saved_fonts;
  std::size_t open_bi = c.ops.size();
  for (std::size_t i = 0; i < c.ops.size(); ++i) {
    const ContentOp& op = c.ops[i];
    font_at[i] = font;
    if (is_show_op(op.name) && non_empty_show(op.name, op.operands)) ordinal_of[i] = n++;
    if (op.name == "Tf" && !op.operands.empty() && op.operands.front().isName()) {
      font = op.operands.front().getName();
    } else if (op.name == "q") {
      saved_fonts.push_back(font);
    } else if (op.name == "Q") {
      font = saved_fonts.empty() ? std::string() : saved_fonts.back();
      if (!saved_fonts.empty()) saved_fonts.pop_back();
    } else if (op.name == "Do" && !op.operands.empty() && op.operands.back().isName()) {
      const std::string name = op.operands.back().getName();
      r.do_names.push_back(name);
      QPDFObjectHandle x = xobject_of(name);
      if (x.isStream() && x.getDict().getKey("/Subtype").isNameAndEquals("/Image")) {
        image_of[i] = m++;
        image_end[i] = op.end;
      }
    } else if (op.name == "BI") {
      open_bi = i;
    } else if (op.name == "EI" && open_bi < i) {
      image_of[open_bi] = m++;
      image_end[open_bi] = op.end;
      open_bi = c.ops.size();
    }
  }
  r.show_ops = n;
  r.image_ops = m;
  // 순번의 위치가 PDFium 과 다르면 글리프 수를 보기 전에 거절 (#393 — 개수 비교는 호출자가 먼저)
  if (!check_places(c.ops, base, resources.isDictionary() ? resources : page_resources, expected,
                    container)
           .empty()) {
    r.refusal = "object-map-mismatch";
    return r;
  }
  auto follower_shifts = [&](std::size_t from) {
    for (std::size_t k = from; k < c.ops.size(); ++k) {
      const std::string& nm = c.ops[k].name;
      if (nm == "ET" || sets_text_line(nm)) return false;
      if ((nm == "Tj" || nm == "TJ") && ordinal_of[k] >= 0) return true;
    }
    return false;
  };
  // 마크 콘텐츠(BDC/BMC … EMC) 중첩: 지운 글리프·이미지를 감싼 구간은 대체 문자열(/ActualText·
  // /Alt·/E)이 지운 글을 그대로 담으므로 속성 사전에서 그 키를 뺀다 (리뷰 F1)
  std::vector<std::size_t> marked_stack;
  std::set<std::size_t> touched_marks;
  const auto touch_marks = [&] {
    for (std::size_t k : marked_stack) touched_marks.insert(k);
  };
  for (std::size_t i = 0; i < c.ops.size(); ++i) {
    const ContentOp& op = c.ops[i];
    if (op.name == "BDC" || op.name == "BMC") {
      marked_stack.push_back(i);
    } else if (op.name == "EMC" && !marked_stack.empty()) {
      marked_stack.pop_back();
    }
    if (image_of[i] >= 0) {
      const std::string name = op.name == "Do" ? op.operands.back().getName() : std::string();
      if (image_ordinals.count(image_of[i]) != 0) {
        r.edits.push_back({op.start, image_end[i], " "});
        ++r.images;
        touch_marks();
        if (!name.empty()) r.removed_do_names.push_back(name);
      } else if (!name.empty()) {
        r.kept_do_names.insert(name);
      }
      continue;
    }
    if (ordinal_of[i] < 0) continue;
    const auto red = std::find_if(show_ops.begin(), show_ops.end(), [&](const ShowOpRedaction& s) {
      return s.ordinal == ordinal_of[i];
    });
    if (red == show_ops.end()) continue;
    const auto refuse = [&](const std::string& why) {
      r.refusal = why;
      r.refused_ordinal = ordinal_of[i];
    };
    if (red->whole) {
      std::string text = " ";
      if (op.name == "'") {
        text = " T* ";
      } else if (op.name == "\"") {
        const std::size_t k = op.operands.size();
        text.clear();
        if (k >= 3)
          text +=
              " " + op.operands[k - 3].unparse() + " Tw " + op.operands[k - 2].unparse() + " Tc";
        text += " T* ";
      }
      if (red->tail_adjust) {
        text += "[" + number_text(*red->tail_adjust) + "] TJ ";
      } else if (follower_shifts(i + 1)) {
        refuse("displacement");
        return r;
      }
      r.edits.push_back({op.start, op.end, text});
      r.glyphs += red->glyph_count;
      touch_marks();
      continue;
    }
    // 글리프 분할: 그 시점의 글꼴로 코드 길이를 정한다 (Form 자원 → 쪽 자원 순)
    QPDFObjectHandle font_dict = font_resource(resources, font_at[i]);
    if (font_dict.isNull()) font_dict = font_resource(page_resources, font_at[i]);
    const int code_bytes = code_bytes_of(font_dict);
    if (code_bytes < 0) {
      refuse("vertical");
      return r;
    }
    if (code_bytes == 0) {
      refuse("unsupported-encoding");
      return r;
    }
    std::string replaced;
    int removed = 0;
    if (auto why =
            split_show_op(op, code_bytes, *red, follower_shifts(i + 1), &replaced, &removed)) {
      refuse(*why);
      return r;
    }
    r.edits.push_back({op.start, op.end, replaced});
    r.glyphs += removed;
    touch_marks();
  }
  for (std::size_t k : touched_marks) {
    const ContentOp& op = c.ops[k];
    if (op.name != "BDC" || op.operands.size() < 2 || !op.operands[0].isName()) continue;
    QPDFObjectHandle prop = op.operands[1];
    std::string resource_name;
    if (prop.isName()) {
      resource_name = prop.getName();
      prop = property_resource(resources, resource_name);
      if (prop.isNull()) prop = property_resource(page_resources, resource_name);
    }
    if (!prop.isDictionary()) continue;
    if (QPDFObjectHandle mcid = prop.getKey("/MCID"); mcid.isInteger())
      r.touched_mcids.push_back(static_cast<int>(mcid.getIntValue()));
    if (!has_alternate_text(prop)) continue;
    // 인라인 사전으로 바꿔 쓴다 (이름 자원은 다른 쪽이 같은 사전을 볼 수 있다). 간접 참조가 든
    // 값(OC 등)은 인라인에 넣을 수 없다 → 거절
    std::map<std::string, QPDFObjectHandle> kept;
    for (const auto& [key, value] : prop.ditems()) {
      bool drop = false;
      for (const char* a : kAlternateTextKeys) drop = drop || key == a;
      if (drop) continue;
      if (contains_indirect(value)) {
        r.refusal = "alternate-text";
        r.refused_ordinal = -1;
        return r;
      }
      kept[key] = value;
    }
    const std::string inline_dict = QPDFObjectHandle::newDictionary(kept).unparse();
    r.edits.push_back({op.start, op.end, op.operands[0].unparse() + " " + inline_dict + " BDC"});
    if (!resource_name.empty()) r.touched_properties.emplace_back(prop, resource_name);
  }
  std::sort(r.edits.begin(), r.edits.end(),
            [](const ContentEdit& a, const ContentEdit& b) { return a.start < b.start; });
  return r;
}

// 구조 트리(#207 리뷰 F1): 지운 것을 감싼 마크 콘텐츠(MCID)의 구조 요소와 그 조상의 대체 문자열을
// 뺀다 — 조상의 /ActualText 도 그 글을 담는다. holder(쪽 또는 Form 사전)의 /StructParents 로 부모
// 트리를 찾고, 없으면 쪽의 것
void strip_struct_alternate_text(QPDF& q, QPDFObjectHandle holder, QPDFObjectHandle page,
                                 const std::vector<int>& mcids) {
  if (mcids.empty()) return;
  QPDFObjectHandle root = q.getRoot().getKey("/StructTreeRoot");
  if (!root.isDictionary()) return;
  QPDFObjectHandle parent_tree = root.getKey("/ParentTree");
  if (!parent_tree.isDictionary()) return;
  QPDFObjectHandle key = holder.getKey("/StructParents");
  if (!key.isInteger()) key = page.getKey("/StructParents");
  if (!key.isInteger()) return;
  QPDFNumberTreeObjectHelper tree(parent_tree, q);
  QPDFObjectHandle entries;
  if (!tree.findObject(key.getIntValue(), entries) || !entries.isArray()) return;
  std::set<QPDFObjGen> seen;
  for (int mcid : mcids) {
    if (mcid < 0 || mcid >= entries.getArrayNItems()) continue;
    QPDFObjectHandle elem = entries.getArrayItem(mcid);
    for (int depth = 0; depth < 64 && elem.isDictionary(); ++depth) {
      if (elem.isIndirect() && !seen.insert(elem.getObjGen()).second) break;
      strip_alternate_text(elem);
      if (elem.getKey("/Type").isNameAndEquals("/StructTreeRoot")) break;
      elem = elem.getKey("/P");
    }
  }
}

// 자원 사전의 /XObject 가 object 를 가리키는가
bool resources_use(QPDFObjectHandle resources, QPDFObjectHandle object) {
  if (!resources.isDictionary() || !object.isIndirect()) return false;
  QPDFObjectHandle xo = resources.getKey("/XObject");
  if (!xo.isDictionary()) return false;
  for (const auto& [key, value] : xo.ditems()) {
    if (value.isIndirect() && value.getObjGen() == object.getObjGen()) return true;
  }
  return false;
}

}  // namespace

Result<RedactionReport> QpdfTools::redact_content(const std::vector<std::uint8_t>& in,
                                                  std::string_view password,
                                                  const std::vector<RedactionSurgery>& pages_in,
                                                  bool dry_run) {
  RedactionReport report;
  try {
    const auto owned = open_qpdf_memory(in, password);  // (#264)
    QPDF& q = *owned;
    auto pages = QPDFPageDocumentHelper(q).getAllPages();
    // XObject 의 다른 사용자 수: 모든 쪽의 자원 + 자원을 가진 모든 스트림 (Form·외형·패턴)
    const auto users_of = [&](QPDFObjectHandle object) {
      int users = 0;
      for (QPDFPageObjectHelper& other : pages) {
        if (resources_use(other.getAttribute("/Resources", false), object)) ++users;
      }
      for (QPDFObjectHandle& stream : q.getAllObjects()) {
        if (!stream.isStream()) continue;
        if (resources_use(stream.getDict().getKey("/Resources"), object)) ++users;
      }
      return users;
    };
    const auto refuse = [&](const std::string& why, int page, int container, int ordinal) {
      report.refusal = why;
      report.refused_page = page;
      report.refused_container = container;
      report.refused_ordinal = ordinal;
    };
    const std::map<QPDFObjGen, int> content_users = content_stream_users(pages);
    // 자원 정리: 지운 Do 이름이 그 컨테이너에 더 없고 다른 사용자도 없으면 항목을 뺀다
    const auto clean_xobjects = [&](QPDFObjectHandle resources, const RedactRewrite& rr) {
      if (!resources.isDictionary()) return;
      QPDFObjectHandle xo = resources.getKey("/XObject");
      if (!xo.isDictionary()) return;
      std::set<std::string> done;
      for (const std::string& name : rr.removed_do_names) {
        if (!done.insert(name).second) continue;
        if (rr.kept_do_names.count(name) != 0) continue;
        QPDFObjectHandle object = xo.getKey(name);
        // 간접 객체면 자기 자원도 사용자로 세어진다 — 그 밖의 사용자가 있으면 항목을 남긴다 (그
        // 쪽·Form 은 계속 그린다; 자원 사전이 /Pages 에서 상속돼 여러 쪽이 같은 사전을 보는 경우도
        // 여기에 걸려 보수적으로 남는다)
        if (object.isIndirect() && users_of(object) > 1) {
          ++report.shared_images;
          continue;
        }
        if (!dry_run) xo.removeKey(name);
      }
    };
    for (const RedactionSurgery& surgery : pages_in) {
      if (surgery.page_index < 0 || surgery.page_index >= static_cast<int>(pages.size())) {
        return make_error(ErrorCode::kInvalidArgument, "page index out of range");
      }
      QPDFPageObjectHelper& page = pages[static_cast<std::size_t>(surgery.page_index)];
      std::vector<QPDFObjectHandle> streams = content_streams_of(page);
      std::string joined;
      std::vector<std::pair<std::size_t, std::size_t>> segments;
      for (QPDFObjectHandle& stream : streams) {
        if (!joined.empty()) joined += '\n';
        const std::string data = stream_bytes(stream);
        segments.emplace_back(joined.size(), joined.size() + data.size());
        joined += data;
      }
      QPDFObjectHandle resources = page.getAttribute("/Resources", false);
      static const std::vector<ShowOpRedaction> kNoOps;
      static const std::set<int> kNoImages;
      const auto ops_of = [&](int container) -> const std::vector<ShowOpRedaction>& {
        auto it = surgery.show_ops.find(container);
        return it == surgery.show_ops.end() ? kNoOps : it->second;
      };
      const auto images_of = [&](int container) -> const std::set<int>& {
        auto it = surgery.image_ordinals.find(container);
        return it == surgery.image_ordinals.end() ? kNoImages : it->second;
      };
      const auto counts_ok = [&](int container, int show_ops, int image_ops) {
        if (auto it = surgery.text_counts.find(container);
            it != surgery.text_counts.end() && it->second != show_ops)
          return false;
        if (auto it = surgery.image_counts.find(container);
            it != surgery.image_counts.end() && it->second != image_ops)
          return false;
        return true;
      };
      // 쪽 스트림 자체를 고칠 때만: 다른 쪽과 공유하는 스트림이면 거절 (Form 안만 고치는 수술은
      // Form 의 사용자 수로 따로 본다)
      if ((!ops_of(-1).empty() || !images_of(-1).empty()) && any_shared(streams, content_users)) {
        refuse("shared-content", surgery.page_index, -1, -1);
        return report;
      }
      RedactRewrite pr =
          rewrite_for_redaction(q, joined, resources, resources, ops_of(-1), images_of(-1),
                                {1, 0, 0, 1, 0, 0}, surgery.expected, -1);
      if (pr.dangling) {
        refuse("dangling", surgery.page_index, -1, -1);
        return report;
      }
      if (!counts_ok(-1, pr.show_ops, pr.image_ops)) {
        const bool text_bad =
            surgery.text_counts.count(-1) != 0 && surgery.text_counts.at(-1) != pr.show_ops;
        refuse(text_bad ? "content-mismatch" : "image-mismatch", surgery.page_index, -1, -1);
        return report;
      }
      if (!pr.refusal.empty()) {
        refuse(pr.refusal, surgery.page_index, -1, pr.refused_ordinal);
        return report;
      }
      report.glyphs_removed += pr.glyphs;
      report.images_removed += pr.images;
      if (!dry_run) {
        for (std::size_t k = 0; k < streams.size(); ++k) {
          bool changed = false;
          const std::string out =
              apply_edits(joined, pr.edits, segments[k].first, segments[k].second, &changed);
          if (changed) set_content(streams[k], out);
        }
        for (auto& [dict, name] : pr.touched_properties) strip_alternate_text(dict);
        strip_struct_alternate_text(q, page.getObjectHandle(), page.getObjectHandle(),
                                    pr.touched_mcids);
      }
      // Form 1단계
      std::set<int> containers;
      for (const auto& [container, ops] : surgery.show_ops)
        if (container >= 0) containers.insert(container);
      for (const auto& [container, ords] : surgery.image_ordinals)
        if (container >= 0) containers.insert(container);
      std::vector<QPDFObjectHandle> forms;
      QPDFObjectHandle xobjects =
          resources.isDictionary() ? resources.getKey("/XObject") : QPDFObjectHandle::newNull();
      for (const std::string& name : pr.do_names) {
        QPDFObjectHandle x =
            xobjects.isDictionary() ? xobjects.getKey(name) : QPDFObjectHandle::newNull();
        if (x.isStream() && x.getDict().getKey("/Subtype").isNameAndEquals("/Form"))
          forms.push_back(x);
      }
      std::vector<std::pair<QPDFObjectHandle, RedactRewrite>> form_rewrites;
      for (int container : containers) {
        if (container >= static_cast<int>(forms.size())) {
          refuse("content-mismatch", surgery.page_index, container, -1);
          return report;
        }
        QPDFObjectHandle form = forms[static_cast<std::size_t>(container)];
        int drawn_here = 0;
        for (const QPDFObjectHandle& f : forms) {
          if (f.isIndirect() && form.isIndirect() && f.getObjGen() == form.getObjGen())
            ++drawn_here;
        }
        if (users_of(form) > 1 || drawn_here > 1) {
          ++report.shared_forms;
          refuse("shared-form", surgery.page_index, container, -1);
          return report;
        }
        QPDFObjectHandle form_resources = form.getDict().getKey("/Resources");
        const std::string form_data = stream_bytes(form);
        RedactRewrite fr = rewrite_for_redaction(
            q, form_data, form_resources, resources, ops_of(container), images_of(container),
            matrix_of(form.getDict().getKey("/Matrix")), surgery.expected, container);
        if (fr.dangling) {
          refuse("dangling", surgery.page_index, container, -1);
          return report;
        }
        if (!counts_ok(container, fr.show_ops, fr.image_ops)) {
          const bool text_bad = surgery.text_counts.count(container) != 0 &&
                                surgery.text_counts.at(container) != fr.show_ops;
          refuse(text_bad ? "content-mismatch" : "image-mismatch", surgery.page_index, container,
                 -1);
          return report;
        }
        if (!fr.refusal.empty()) {
          refuse(fr.refusal, surgery.page_index, container, fr.refused_ordinal);
          return report;
        }
        report.glyphs_removed += fr.glyphs;
        report.images_removed += fr.images;
        form_rewrites.emplace_back(form, std::move(fr));
      }
      if (!dry_run) {
        for (auto& [form, fr] : form_rewrites) {
          bool changed = false;
          const std::string form_data = stream_bytes(form);
          const std::string out = apply_edits(form_data, fr.edits, 0, form_data.size(), &changed);
          if (changed) set_content(form, out);
          for (auto& [dict, name] : fr.touched_properties) strip_alternate_text(dict);
          strip_struct_alternate_text(q, form.getDict(), page.getObjectHandle(), fr.touched_mcids);
        }
      }
      clean_xobjects(resources, pr);
      for (auto& [form, fr] : form_rewrites)
        clean_xobjects(form.getDict().getKey("/Resources"), fr);
    }
    if (dry_run) return report;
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

// ---- 글자 코드 치환 (#394) ----
namespace {

// 문자열 안 바이트 하나와 그 원문 자리 [start, end) (연산자 첫 바이트 기준)
struct StringByte {
  std::size_t start = 0;
  std::size_t end = 0;
  unsigned char value = 0;
  bool hex = false;
};

// 연산자 원문에서 문자열 피연산자들의 바이트를 순서대로. 문법이 이상하면 nullopt
std::optional<std::vector<StringByte>> string_bytes(std::string_view s) {
  std::vector<StringByte> out;
  const auto hex_value = [](char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
  };
  const auto octal = [&](std::size_t i) { return i < s.size() && s[i] >= '0' && s[i] <= '7'; };
  for (std::size_t i = 0; i < s.size();) {
    if (s[i] == '%') {
      while (i < s.size() && s[i] != '\n' && s[i] != '\r') ++i;
    } else if (s[i] == '(') {
      int depth = 1;
      ++i;
      while (depth > 0) {
        if (i >= s.size()) return std::nullopt;
        const std::size_t from = i;
        const char c = s[i++];
        int value = static_cast<unsigned char>(c);
        if (c == '(') {
          ++depth;
        } else if (c == ')') {
          if (--depth == 0) break;
        } else if (c == '\r') {  // 줄 끝은 \n 하나로 읽는다
          if (i < s.size() && s[i] == '\n') ++i;
          value = '\n';
        } else if (c == '\\') {
          if (i >= s.size()) return std::nullopt;
          const char e = s[i];
          if (octal(i)) {
            value = 0;
            for (int k = 0; k < 3 && octal(i); ++k) value = value * 8 + (s[i++] - '0');
            value &= 0xFF;
          } else {
            ++i;
            if (e == '\r' || e == '\n') {  // 줄 잇기: 바이트가 없다
              if (e == '\r' && i < s.size() && s[i] == '\n') ++i;
              continue;
            }
            value = e == 'n'   ? '\n'
                    : e == 'r' ? '\r'
                    : e == 't' ? '\t'
                    : e == 'b' ? '\b'
                    : e == 'f' ? '\f'
                               : static_cast<unsigned char>(e);
          }
        }
        out.push_back({from, i, static_cast<unsigned char>(value), false});
      }
    } else if (s[i] == '<') {
      ++i;
      if (i < s.size() && s[i] == '<') return std::nullopt;  // 사전은 표시 연산자에 없다
      int high = -1;
      std::size_t from = i;
      for (;; ++i) {
        if (i >= s.size()) return std::nullopt;
        if (s[i] == '>') break;
        const int v = hex_value(s[i]);
        if (v < 0) {
          if (std::strchr(" \t\r\n\f", s[i]) == nullptr) return std::nullopt;
          continue;
        }
        if (high < 0) {
          high = v;
          from = i;
        } else {
          out.push_back({from, i + 1, static_cast<unsigned char>(high * 16 + v), true});
          high = -1;
        }
      }
      if (high >= 0) out.push_back({from, i, static_cast<unsigned char>(high * 16), true});
      ++i;
    } else {
      ++i;
    }
  }
  return out;
}

std::string encoded_byte(unsigned char value, bool hex, bool raw_allowed) {
  char text[8];
  if (hex) {
    std::snprintf(text, sizeof text, "%02X", static_cast<unsigned>(value));
    return text;
  }
  if (raw_allowed && value > 0x20 && value < 0x7F && value != '(' && value != ')' && value != '\\')
    return std::string(1, static_cast<char>(value));
  std::snprintf(text, sizeof text, "\\%03o", static_cast<unsigned>(value));
  return text;
}

// ASCII 글자의 표준 글리프 이름 (Differences 용). 글자·숫자 밖
const std::map<std::string, char32_t>& ascii_glyph_names() {
  static const std::map<std::string, char32_t> names = [] {
    std::map<std::string, char32_t> m{
        {"/exclam", '!'},      {"/quotedbl", '"'},   {"/numbersign", '#'},   {"/dollar", '$'},
        {"/percent", '%'},     {"/ampersand", '&'},  {"/quotesingle", '\''}, {"/parenleft", '('},
        {"/parenright", ')'},  {"/asterisk", '*'},   {"/plus", '+'},         {"/comma", ','},
        {"/hyphen", '-'},      {"/period", '.'},     {"/slash", '/'},        {"/zero", '0'},
        {"/one", '1'},         {"/two", '2'},        {"/three", '3'},        {"/four", '4'},
        {"/five", '5'},        {"/six", '6'},        {"/seven", '7'},        {"/eight", '8'},
        {"/nine", '9'},        {"/colon", ':'},      {"/semicolon", ';'},    {"/less", '<'},
        {"/equal", '='},       {"/greater", '>'},    {"/question", '?'},     {"/at", '@'},
        {"/bracketleft", '['}, {"/backslash", '\\'}, {"/bracketright", ']'}, {"/asciicircum", '^'},
        {"/underscore", '_'},  {"/grave", '`'},      {"/braceleft", '{'},    {"/bar", '|'},
        {"/braceright", '}'},  {"/asciitilde", '~'}};
    for (char c = 'A'; c <= 'Z'; ++c) m["/" + std::string(1, c)] = static_cast<char32_t>(c);
    for (char c = 'a'; c <= 'z'; ++c) m["/" + std::string(1, c)] = static_cast<char32_t>(c);
    return m;
  }();
  return names;
}

unsigned long string_number(const std::string& bytes) {
  unsigned long v = 0;
  for (const char c : bytes) v = (v << 8) | static_cast<unsigned char>(c);
  return v;
}

// UTF-16BE 한 글자. 여러 글자(합자)·잘못된 값이면 nullopt
std::optional<char32_t> single_utf16(const std::string& b) {
  if (b.size() == 1) return static_cast<unsigned char>(b[0]);
  if (b.size() == 2) {
    const auto v = static_cast<char32_t>(string_number(b));
    if (v >= 0xD800 && v < 0xE000) return std::nullopt;
    return v;
  }
  if (b.size() == 4) {
    const auto hi = static_cast<char32_t>(string_number(b.substr(0, 2))),
               lo = static_cast<char32_t>(string_number(b.substr(2)));
    if (hi >= 0xD800 && hi < 0xDC00 && lo >= 0xDC00 && lo < 0xE000)
      return 0x10000 + ((hi - 0xD800) << 10) + (lo - 0xDC00);
  }
  return std::nullopt;
}

// 글꼴의 코드 ↔ 글자 대응과 폭 (천분율). 대응을 확실히 아는 코드만 담는다
struct FontCodes {
  int code_bytes = 0;  // code_bytes_of
  std::map<unsigned long, char32_t> chars;
  std::map<unsigned long, double> widths;
  std::optional<double> default_width;
  [[nodiscard]] std::optional<unsigned long> code_for(char32_t c) const {
    std::optional<unsigned long> found;
    for (const auto& [code, ch] : chars) {
      if (ch != c) continue;
      if (found) return std::nullopt;  // 모양이 다른 글리프일 수 있다 (작은 대문자 등)
      found = code;
    }
    return found;
  }
  [[nodiscard]] std::optional<double> width_of(unsigned long code) const {
    if (const auto it = widths.find(code); it != widths.end()) return it->second;
    return default_width;
  }
};

FontCodes font_codes(QPDF& owner, QPDFObjectHandle font) {
  FontCodes out;
  out.code_bytes = code_bytes_of(font);
  if (out.code_bytes <= 0) return out;
  const unsigned long limit = out.code_bytes == 1 ? 0xFF : 0xFFFF;
  if (QPDFObjectHandle cmap = font.getKey("/ToUnicode"); cmap.isStream()) {
    CollectOps c;
    auto stream = QPDFObjectHandle::newStream(&owner, stream_bytes(cmap));
    QPDFObjectHandle::parseContentStream(stream, &c);
    const auto put = [&](unsigned long code, const std::string& dst, unsigned long offset) {
      if (code > limit) return;
      if (const auto ch = single_utf16(dst)) out.chars[code] = *ch + static_cast<char32_t>(offset);
    };
    for (const ContentOp& op : c.ops) {
      const auto& a = op.operands;
      if (op.name == "endbfchar") {
        for (std::size_t i = 0; i + 1 < a.size(); i += 2)
          if (a[i].isString() && a[i + 1].isString())
            put(string_number(a[i].getStringValue()), a[i + 1].getStringValue(), 0);
      } else if (op.name == "endbfrange") {
        for (std::size_t i = 0; i + 2 < a.size(); i += 3) {
          if (!a[i].isString() || !a[i + 1].isString()) continue;
          const unsigned long lo = string_number(a[i].getStringValue()),
                              hi = std::min(string_number(a[i + 1].getStringValue()), limit);
          QPDFObjectHandle dst = a[i + 2];
          for (unsigned long code = lo; code <= hi; ++code) {
            if (dst.isString()) {
              put(code, dst.getStringValue(), code - lo);
            } else if (dst.isArray() && static_cast<int>(code - lo) < dst.getArrayNItems()) {
              QPDFObjectHandle item = dst.getArrayItem(static_cast<int>(code - lo));
              if (item.isString()) put(code, item.getStringValue(), 0);
            }
          }
        }
      }
    }
  } else if (out.code_bytes == 1) {
    // ToUnicode 가 없는 단순 글꼴: 이름 있는 인코딩의 ASCII 와 Differences 의 표준 이름만 안다
    QPDFObjectHandle encoding = font.getKey("/Encoding");
    QPDFObjectHandle base = encoding.isDictionary() ? encoding.getKey("/BaseEncoding") : encoding;
    if (base.isNameAndEquals("/WinAnsiEncoding") || base.isNameAndEquals("/MacRomanEncoding"))
      for (unsigned long code = 0x21; code < 0x7F; ++code)
        out.chars[code] = static_cast<char32_t>(code);
    if (encoding.isDictionary() && encoding.getKey("/Differences").isArray()) {
      unsigned long code = 0;
      for (auto& item : encoding.getKey("/Differences").getArrayAsVector()) {
        if (item.isInteger()) {
          code = static_cast<unsigned long>(std::clamp(item.getIntValue(), 0LL, 256LL));
        } else if (item.isName() && code <= limit) {
          out.chars.erase(code);
          const auto& names = ascii_glyph_names();
          if (const auto it = names.find(item.getName()); it != names.end())
            out.chars[code] = it->second;
          ++code;
        }
      }
    }
  }
  if (out.code_bytes == 1) {
    QPDFObjectHandle first = font.getKey("/FirstChar"), widths = font.getKey("/Widths");
    if (first.isInteger() && widths.isArray()) {
      long long code = first.getIntValue();
      for (auto& w : widths.getArrayAsVector()) {
        if (code >= 0 && w.isNumber())
          out.widths[static_cast<unsigned long>(code)] = w.getNumericValue();
        ++code;
      }
    }
    return out;
  }
  QPDFObjectHandle list = font.getKey("/DescendantFonts");
  if (!list.isArray() || list.getArrayNItems() < 1 || !list.getArrayItem(0).isDictionary())
    return out;
  QPDFObjectHandle cid = list.getArrayItem(0);
  out.default_width = cid.getKey("/DW").isNumber() ? cid.getKey("/DW").getNumericValue() : 1000.0;
  if (QPDFObjectHandle w = cid.getKey("/W"); w.isArray()) {
    const auto items = w.getArrayAsVector();
    for (std::size_t i = 0; i + 1 < items.size();) {
      if (!items[i].isInteger()) break;
      const long long from = std::clamp(items[i].getIntValue(), 0LL, 0xFFFFLL);
      if (items[i + 1].isArray()) {
        long long code = from;
        for (auto& v : items[i + 1].getArrayAsVector()) {
          if (v.isNumber()) out.widths[static_cast<unsigned long>(code)] = v.getNumericValue();
          ++code;
        }
        i += 2;
      } else {
        if (i + 2 >= items.size() || !items[i + 1].isInteger() || !items[i + 2].isNumber()) break;
        const long long to = std::min(items[i + 1].getIntValue(), 0xFFFFLL);
        for (long long code = from; code <= to; ++code)
          out.widths[static_cast<unsigned long>(code)] = items[i + 2].getNumericValue();
        i += 3;
      }
    }
  }
  return out;
}

// 폭이 다른 글자로 바꾸면 같은 연산자의 뒤 글자가 그만큼 밀린다. 표 열이 눈에 띄게 어긋나지 않는
// 만큼만 받는다: 0.25em 이고 연산자 폭의 5% 이내 (M4 폭 기준과 같다). 단위는 천분율 em
constexpr double kMaxSwapShift = 250.0;
constexpr double kMaxSwapShiftRatio = 0.05;

// 연산자 하나의 치환을 edits 에 더한다. 비면 성공, 아니면 거절 사유
std::string swap_in_op(const ContentOp& op, std::string_view data, const FontCodes& font,
                       const std::vector<const CodeSwap*>& swaps, bool follower_shifts,
                       std::vector<ContentEdit>& edits) {
  if (font.code_bytes < 0) return "vertical";
  if (font.code_bytes == 0) return "unsupported-encoding";
  const std::string_view source = data.substr(op.start, op.end - op.start);
  const auto located = string_bytes(source);
  std::string decoded;
  double kerning = 0.0;
  const std::vector<ShowPiece> pieces = show_pieces(op);
  const auto unit = static_cast<std::size_t>(font.code_bytes);
  for (const ShowPiece& p : pieces) {
    if (p.is_number) {
      kerning += p.number;
    } else {
      if (p.bytes.size() % unit != 0) return "glyph-mismatch";
      decoded += p.bytes;
    }
  }
  // 원문에서 찾은 바이트가 qpdf 가 읽은 문자열과 같아야 자리를 믿는다
  const auto same_bytes = [](const std::vector<StringByte>& a, const std::string& b) {
    return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(), [](auto x, char y) {
             return x.value == static_cast<unsigned char>(y);
           });
  };
  if (!located || !same_bytes(*located, decoded)) return "syntax";
  const std::size_t count = decoded.size() / unit;
  // 글리프 순번 → 코드 순번: PDFium 추출은 공백 뒤의 공백을 접는다 (split_show_op 과 같은 규칙)
  std::vector<std::size_t> code_of_glyph;
  for (std::size_t i = 0; i < count; ++i)
    if (!(unit == 1 && i > 0 && decoded[i] == ' ' && decoded[i - 1] == ' '))
      code_of_glyph.push_back(i);
  std::map<std::size_t, unsigned long> changed;  // 코드 순번 → 새 코드
  for (const CodeSwap* swap : swaps) {
    if (swap->glyph_count != static_cast<int>(code_of_glyph.size()) || swap->glyph < 0 ||
        swap->glyph >= swap->glyph_count)
      return "glyph-mismatch";
    const std::size_t at = code_of_glyph[static_cast<std::size_t>(swap->glyph)];
    const unsigned long old_code = string_number(decoded.substr(at * unit, unit));
    const auto known = font.chars.find(old_code);
    if (known == font.chars.end() || known->second != swap->from) return "no-code";
    const auto code = font.code_for(swap->to);
    if (!code) return "no-code";
    changed[at] = *code;
  }
  double total = -kerning, shift = 0.0, worst = 0.0;
  for (std::size_t i = 0; i < count; ++i) {
    const auto width = font.width_of(string_number(decoded.substr(i * unit, unit)));
    if (!width) return "width";
    total += *width;
    if (const auto it = changed.find(i); it != changed.end()) {
      const auto wide = font.width_of(it->second);
      if (!wide) return "width";
      shift += *wide - *width;
      worst = std::max(worst, std::abs(shift));
    }
  }
  if (worst > kMaxSwapShift || worst > kMaxSwapShiftRatio * std::abs(total)) return "width";
  if (follower_shifts && std::abs(shift) > 1.0) return "width";  // 뒤 연산자까지 밀린다
  std::vector<ContentEdit> local;
  std::string expected = decoded;
  for (const auto& [at, code] : changed) {
    for (std::size_t k = 0; k < unit; ++k) {
      const std::size_t pos = at * unit + k;
      const auto value = static_cast<unsigned char>(code >> (8 * (unit - 1 - k)));
      const StringByte& place = (*located)[pos];
      if (value == place.value) continue;
      expected[pos] = static_cast<char>(value);
      // 앞이 짧은 8진 표기(\5)면 숫자를 그대로 이어 쓸 수 없다
      bool raw = true;
      if (pos > 0 && value >= '0' && value <= '7') {
        const StringByte& prev = (*located)[pos - 1];
        const std::string_view text = source.substr(prev.start, prev.end - prev.start);
        raw = !(text.size() >= 2 && text.size() < 4 && text[0] == '\\' && text[1] >= '0' &&
                text[1] <= '7');
      }
      local.push_back(
          {op.start + place.start, op.start + place.end, encoded_byte(value, place.hex, raw)});
    }
  }
  const auto after = string_bytes(apply_edits(std::string(data), local, op.start, op.end, nullptr));
  if (!after || !same_bytes(*after, expected)) return "syntax";
  edits.insert(edits.end(), local.begin(), local.end());
  return {};
}

// 컨테이너 하나의 치환 목록
std::string swap_in_content(QPDF& owner, const std::string& data, QPDFObjectHandle resources,
                            QPDFObjectHandle page_resources, const Mat6& base,
                            const CodeSwapPlan& plan, int container,
                            std::vector<ContentEdit>& edits) {
  CollectOps c;
  auto stream = QPDFObjectHandle::newStream(&owner, data);
  QPDFObjectHandle::parseContentStream(stream, &c);
  if (c.dangling) return "dangling";
  std::map<int, std::vector<const CodeSwap*>> by_ordinal;
  for (const CodeSwap& swap : plan.swaps)
    if (swap.container == container) by_ordinal[swap.ordinal].push_back(&swap);
  std::vector<int> ordinal_of(c.ops.size(), -1);
  std::vector<std::string> font_at(c.ops.size());
  int n = 0;
  std::string font;
  std::vector<std::string> saved;
  for (std::size_t i = 0; i < c.ops.size(); ++i) {
    const ContentOp& op = c.ops[i];
    font_at[i] = font;
    if (is_show_op(op.name) && non_empty_show(op.name, op.operands)) ordinal_of[i] = n++;
    if (op.name == "Tf" && op.operands.size() >= 2 &&
        op.operands[op.operands.size() - 2].isName()) {
      font = op.operands[op.operands.size() - 2].getName();
    } else if (op.name == "q") {
      saved.push_back(font);
    } else if (op.name == "Q" && !saved.empty()) {
      font = saved.back();
      saved.pop_back();
    }
  }
  if (const auto it = plan.text_counts.find(container);
      it == plan.text_counts.end() || it->second != n)
    return "content-mismatch";
  if (!check_places(c.ops, base, resources.isDictionary() ? resources : page_resources,
                    plan.expected, container)
           .empty())
    return "object-map-mismatch";
  const auto follower_shifts = [&](std::size_t from) {
    for (std::size_t k = from; k < c.ops.size(); ++k) {
      if (c.ops[k].name == "ET" || sets_text_line(c.ops[k].name)) return false;
      if (ordinal_of[k] >= 0) return true;
    }
    return false;
  };
  std::map<std::string, FontCodes> fonts;
  std::size_t done = 0;
  for (std::size_t i = 0; i < c.ops.size(); ++i) {
    const auto swaps = ordinal_of[i] < 0 ? by_ordinal.end() : by_ordinal.find(ordinal_of[i]);
    if (swaps == by_ordinal.end()) continue;
    auto codes = fonts.find(font_at[i]);
    if (codes == fonts.end()) {
      QPDFObjectHandle dict = font_resource(resources, font_at[i]);
      if (dict.isNull()) dict = font_resource(page_resources, font_at[i]);
      codes = fonts.emplace(font_at[i], font_codes(owner, dict)).first;
    }
    if (auto why =
            swap_in_op(c.ops[i], data, codes->second, swaps->second, follower_shifts(i + 1), edits);
        !why.empty())
      return why;
    ++done;
  }
  return done == by_ordinal.size() ? std::string() : "content-mismatch";
}

}  // namespace

Result<CodeSwapReport> QpdfTools::swap_codes(const std::vector<std::uint8_t>& in,
                                             std::string_view password, int page_index,
                                             const CodeSwapPlan& plan) {
  CodeSwapReport report;
  const auto refuse = [&](std::string why) {
    report.refusal = std::move(why);
    return report;
  };
  try {
    const auto owned = open_qpdf_memory(in, password);
    QPDF& q = *owned;
    auto pages = QPDFPageDocumentHelper(q).getAllPages();
    if (page_index < 0 || page_index >= static_cast<int>(pages.size()))
      return make_error(ErrorCode::kInvalidArgument, "page index out of range");
    QPDFPageObjectHelper& page = pages[static_cast<std::size_t>(page_index)];
    QPDFObjectHandle resources = page.getAttribute("/Resources", false);
    std::vector<QPDFObjectHandle> streams = content_streams_of(page);
    std::string joined;
    std::vector<std::pair<std::size_t, std::size_t>> segments;
    for (QPDFObjectHandle& stream : streams) {
      if (!joined.empty()) joined += '\n';
      const std::string data = stream_bytes(stream);
      segments.emplace_back(joined.size(), joined.size() + data.size());
      joined += data;
    }
    std::set<int> containers;
    for (const CodeSwap& swap : plan.swaps) containers.insert(swap.container);
    std::vector<QPDFObjectHandle> forms;  // 쪽의 Form Do 순서
    if (!containers.empty() && *containers.rbegin() >= 0) {
      CollectOps c;
      auto stream = QPDFObjectHandle::newStream(&q, joined);
      QPDFObjectHandle::parseContentStream(stream, &c);
      const auto kind = do_kind_of(resources);
      for (const ContentOp& op : c.ops) {
        if (op.name != "Do" || op.operands.empty() || !op.operands.back().isName()) continue;
        const std::string name = op.operands.back().getName();
        if (kind(name) == 2) forms.push_back(resources.getKey("/XObject").getKey(name));
      }
    }
    for (const int container : containers) {
      std::vector<ContentEdit> edits;
      const auto by_start = [](const ContentEdit& a, const ContentEdit& b) {
        return a.start < b.start;
      };
      if (container < 0) {
        if (any_shared(streams, content_stream_users(pages))) return refuse("shared-content");
        if (auto why = swap_in_content(q, joined, resources, resources, {1, 0, 0, 1, 0, 0}, plan,
                                       container, edits);
            !why.empty())
          return refuse(std::move(why));
        std::sort(edits.begin(), edits.end(), by_start);
        for (std::size_t k = 0; k < streams.size(); ++k) {
          bool changed = false;
          const std::string out =
              apply_edits(joined, edits, segments[k].first, segments[k].second, &changed);
          if (changed) set_content(streams[k], out);
        }
        continue;
      }
      if (container >= static_cast<int>(forms.size())) return refuse("content-mismatch");
      QPDFObjectHandle form = forms[static_cast<std::size_t>(container)];
      int users = 0;
      for (QPDFPageObjectHelper& other : pages)
        if (resources_use(other.getAttribute("/Resources", false), form)) ++users;
      for (QPDFObjectHandle& object : q.getAllObjects())
        if (object.isStream() && resources_use(object.getDict().getKey("/Resources"), form))
          ++users;
      const auto drawn = std::count_if(forms.begin(), forms.end(), [&](const auto& f) {
        return f.isIndirect() && form.isIndirect() && f.getObjGen() == form.getObjGen();
      });
      if (users > 1 || drawn > 1) return refuse("shared-form");
      const std::string data = stream_bytes(form);
      if (auto why =
              swap_in_content(q, data, form.getDict().getKey("/Resources"), resources,
                              matrix_of(form.getDict().getKey("/Matrix")), plan, container, edits);
          !why.empty())
        return refuse(std::move(why));
      std::sort(edits.begin(), edits.end(), by_start);
      set_content(form, apply_edits(data, edits, 0, data.size(), nullptr));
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

Result<std::string> QpdfTools::page_content(const std::vector<std::uint8_t>& in,
                                            std::string_view password, int page_index) {
  try {
    const auto owned = open_qpdf_memory(in, password);  // (#264)
    QPDF& q = *owned;
    auto pages = QPDFPageDocumentHelper(q).getAllPages();
    if (page_index < 0 || page_index >= static_cast<int>(pages.size()))
      return make_error(ErrorCode::kInvalidArgument, "page index out of range");
    std::string joined;
    for (QPDFObjectHandle& stream :
         content_streams_of(pages[static_cast<std::size_t>(page_index)])) {
      if (!joined.empty()) joined += '\n';
      joined += stream_bytes(stream);
    }
    return joined;
  } catch (const std::exception& e) {
    return make_error(ErrorCode::kJobFailed, std::string("qpdf: ") + e.what());
  }
}

Result<std::map<int, ContentPlaces>> QpdfTools::content_places(const std::vector<std::uint8_t>& in,
                                                               std::string_view password,
                                                               int page_index) {
  std::map<int, ContentPlaces> out;
  try {
    const auto owned = open_qpdf_memory(in, password);
    QPDF& q = *owned;
    auto pages = QPDFPageDocumentHelper(q).getAllPages();
    if (page_index < 0 || page_index >= static_cast<int>(pages.size()))
      return make_error(ErrorCode::kInvalidArgument, "page index out of range");
    QPDFPageObjectHelper& page = pages[static_cast<std::size_t>(page_index)];
    std::string joined;
    for (QPDFObjectHandle& stream : content_streams_of(page)) {
      if (!joined.empty()) joined += '\n';
      joined += stream_bytes(stream);
    }
    const auto collect = [&](const std::string& data) {
      CollectOps c;
      auto stream = QPDFObjectHandle::newStream(&q, data);
      QPDFObjectHandle::parseContentStream(stream, &c);
      return std::move(c.ops);
    };
    QPDFObjectHandle resources = page.getAttribute("/Resources", false);
    const auto ops = collect(joined);
    const auto kind = do_kind_of(resources);
    out[-1] = trace_places(ops, {1, 0, 0, 1, 0, 0}, resources);
    int form_index = 0;
    for (const ContentOp& op : ops) {
      if (op.name != "Do" || op.operands.empty() || !op.operands.back().isName()) continue;
      const std::string name = op.operands.back().getName();
      if (kind(name) != 2) continue;
      QPDFObjectHandle form = resources.getKey("/XObject").getKey(name);
      QPDFObjectHandle own = form.getDict().getKey("/Resources");
      out[form_index++] =
          trace_places(collect(stream_bytes(form)), matrix_of(form.getDict().getKey("/Matrix")),
                       own.isDictionary() ? own : resources);
    }
  } catch (const std::exception& e) {
    return make_error(ErrorCode::kJobFailed, std::string("qpdf: ") + e.what());
  }
  return out;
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
    const auto owned = open_qpdf_memory(bytes, password);  // (#264)
    QPDF& q = *owned;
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

Result<std::vector<std::string>> QpdfTools::outline_titles(const std::vector<std::uint8_t>& bytes,
                                                           std::string_view password) {
  return with_memory_document(bytes, password, [](QPDF& q) {
    (void)QPDFPageDocumentHelper(q).getAllPages();  // 쪽 트리를 못 읽으면 재작성도 못 한다
    std::vector<std::string> titles;
    for (const auto& node : collect_outline(q)) titles.push_back(pdfium_outline_title(node));
    return titles;
  });
}

namespace {

MissingAppearances missing_appearances_of(QPDF& q) {
  MissingAppearances out;
  for (auto& page : QPDFPageDocumentHelper(q).getAllPages()) {
    const int index = out.page_count++;
    QPDFObjectHandle annots = page.getObjectHandle().getKey("/Annots");
    if (!annots.isArray()) continue;
    for (auto& annot : annots.getArrayAsVector()) {
      if (!annot.isDictionary()) continue;
      QPDFObjectHandle name = annot.getKey("/NM");
      if (!name.isString() || !name.getUTF8Value().starts_with("onpdf-")) continue;
      QPDFObjectHandle ap = annot.getKey("/AP");
      if (ap.isDictionary() && ap.getKey("/N").isStream()) continue;
      out.pages.push_back(index);
      break;
    }
  }
  return out;
}

// /C·/IC 배열 → 색 (#390): 0개 = 없음(투명), 1 = 회색, 3 = RGB, 4 = CMYK → RGB
std::optional<Color> color_of_array(QPDFObjectHandle array, std::uint8_t alpha) {
  if (!array.isArray()) return std::nullopt;
  std::vector<double> v;
  for (auto& item : array.getArrayAsVector()) v.push_back(number_or(item, 0.0));
  const auto to_byte = [](double x) {
    return static_cast<std::uint8_t>(std::lround(std::clamp(x, 0.0, 1.0) * 255.0));
  };
  Color c;
  c.a = alpha;
  if (v.size() == 1) {
    c.r = c.g = c.b = to_byte(v[0]);
  } else if (v.size() == 3) {
    c.r = to_byte(v[0]);
    c.g = to_byte(v[1]);
    c.b = to_byte(v[2]);
  } else if (v.size() == 4) {
    c.r = to_byte((1.0 - v[0]) * (1.0 - v[3]));
    c.g = to_byte((1.0 - v[1]) * (1.0 - v[3]));
    c.b = to_byte((1.0 - v[2]) * (1.0 - v[3]));
  } else {
    return std::nullopt;
  }
  return c;
}

std::vector<FreeTextScan> freetexts_of(QPDF& q) {
  std::vector<FreeTextScan> out;
  int page_index = 0;
  for (auto& page : QPDFPageDocumentHelper(q).getAllPages()) {
    const int index = page_index++;
    QPDFObjectHandle annots = page.getObjectHandle().getKey("/Annots");
    if (!annots.isArray()) continue;
    int annot_index = 0;
    for (auto& annot : annots.getArrayAsVector()) {
      const int at = annot_index++;
      if (!annot.isDictionary() || !annot.getKey("/Subtype").isNameAndEquals("/FreeText"))
        continue;
      FreeTextScan scan;
      scan.page = index;
      scan.index = at;
      if (QPDFObjectHandle nm = annot.getKey("/NM"); nm.isString()) scan.nm = nm.getUTF8Value();
      const double ca = number_or(annot.getKey("/CA"), 1.0);
      scan.fill = color_of_array(
          annot.getKey("/C"), static_cast<std::uint8_t>(std::lround(std::clamp(ca, 0.0, 1.0) * 255.0)));
      if (QPDFObjectHandle bs = annot.getKey("/BS"); bs.isDictionary() && bs.getKey("/W").isNumber())
        scan.bs_width = bs.getKey("/W").getNumericValue();
      scan.typewriter = annot.getKey("/IT").isNameAndEquals("/FreeTextTypewriter");
      scan.callout = annot.hasKey("/CL");
      scan.rich_text = annot.hasKey("/RC");
      out.push_back(std::move(scan));
    }
  }
  return out;
}

// /Line·/PolyLine 사전 가운데 PDFium 공개 API 로 못 읽는 값 (#391). 점은 PDFium 이 읽는다
std::vector<LineScan> lines_of(QPDF& q) {
  std::vector<LineScan> out;
  int page_index = 0;
  for (auto& page : QPDFPageDocumentHelper(q).getAllPages()) {
    const int index = page_index++;
    QPDFObjectHandle annots = page.getObjectHandle().getKey("/Annots");
    if (!annots.isArray()) continue;
    int annot_index = 0;
    for (auto& annot : annots.getArrayAsVector()) {
      const int at = annot_index++;
      if (!annot.isDictionary()) continue;
      QPDFObjectHandle subtype = annot.getKey("/Subtype");
      const bool line = subtype.isNameAndEquals("/Line");
      const bool polyline = subtype.isNameAndEquals("/PolyLine");
      if (!line && !polyline) continue;
      LineScan scan;
      scan.page = index;
      scan.index = at;
      scan.polyline = polyline;
      if (QPDFObjectHandle nm = annot.getKey("/NM"); nm.isString()) scan.nm = nm.getUTF8Value();
      if (QPDFObjectHandle le = annot.getKey("/LE"); le.isArray() && le.getArrayNItems() == 2) {
        QPDFObjectHandle a = le.getArrayItem(0), b = le.getArrayItem(1);
        if (a.isName()) scan.le_start = a.getName().substr(1);
        if (b.isName()) scan.le_end = b.getName().substr(1);
      }
      if (QPDFObjectHandle bs = annot.getKey("/BS"); bs.isDictionary()) {
        scan.has_bs = true;
        if (bs.getKey("/W").isNumber()) scan.bs_width = bs.getKey("/W").getNumericValue();
        if (bs.getKey("/S").isNameAndEquals("/D")) {
          QPDFObjectHandle d = bs.getKey("/D");
          if (d.isArray()) {
            for (auto& item : d.getArrayAsVector())
              if (item.isNumber()) scan.dash.push_back(number_value(item));
          }
          if (scan.dash.empty()) scan.dash = {3.0};  // 규격 기본값 [3]
        }
      }
      const double ca = number_or(annot.getKey("/CA"), 1.0);
      const auto alpha = static_cast<std::uint8_t>(std::lround(std::clamp(ca, 0.0, 1.0) * 255.0));
      scan.color = color_of_array(annot.getKey("/C"), alpha).value_or(Color{0, 0, 0, alpha});
      scan.interior = color_of_array(annot.getKey("/IC"), alpha);
      const double ll = number_or(annot.getKey("/LL"), 0.0);
      QPDFObjectHandle cap = annot.getKey("/Cap");
      scan.has_leader = std::abs(ll) > 1e-9 || (cap.isBool() && cap.getBoolValue());
      out.push_back(std::move(scan));
    }
  }
  return out;
}

}  // namespace

Result<MissingAppearances> QpdfTools::scan_missing_appearances(
    const std::vector<std::uint8_t>& bytes, std::string_view password) {
  return with_memory_document(bytes, password, missing_appearances_of);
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
    try {  // (#415) 같은 파싱 — 못 읽으면 첫 저장이 모든 쪽을 연다 (#376 이전 동작)
      out.missing_appearances = missing_appearances_of(q);
    } catch (const std::exception&) {
    }
    try {  // (#390) 같은 파싱 — 못 읽으면 FreeText 의 /C·/BS 를 모른 채 둔다
      out.freetexts = freetexts_of(q);
    } catch (const std::exception&) {
    }
    try {  // (#391) 같은 파싱 — 못 읽으면 선의 /LE·/BS·/C 는 기본값
      out.lines = lines_of(q);
    } catch (const std::exception&) {
    }
    out.owner_password_matched = q.ownerPasswordMatched();  // (#185) 같은 파싱
    try {  // (#256) 같은 파싱 — 못 읽으면 목차를 다시 쓸 수 없다
      (void)QPDFPageDocumentHelper(q).getAllPages();
      std::vector<std::string> titles;
      for (const auto& node : collect_outline(q)) titles.push_back(pdfium_outline_title(node));
      out.outline_titles = std::move(titles);
    } catch (const std::exception&) {
    }
    // (#281) 같은 파싱 — 위 순회가 끌어낸 lazy 파싱 경고까지 이 시점에 모두 모인다
    for (const auto& warning : q.getWarnings()) out.qpdf_warnings.push_back(warning.what());
    out.qpdf_health = out.qpdf_warnings.empty() ? QpdfHealth::kOk : QpdfHealth::kWarned;
    return out;
  });
}

Result<bool> QpdfTools::owner_password_matches(const std::vector<std::uint8_t>& bytes,
                                               std::string_view password) {
  return with_memory_document(bytes, password, [](QPDF& q) { return q.ownerPasswordMatched(); });
}


// ---- 용량 줄이기 (#473) ----
namespace {

constexpr int kPlaceOpBudget = 2'000'000;  // 문서당 그림 자리 걷기의 연산자 상한
constexpr int kPlaceMaxDepth = 32;

struct ImagePlaces {
  std::vector<std::pair<double, double>> places;
  bool unknown = false;
};

// 그림 XObject 마다 그리는 자리. unknown_seen 은 "크기 모름" 으로 걷는 스트림(패턴·Type3 글리프·
// SMask 그룹·깊이 초과 Form)의 문서 전체 방문 집합 — 스트림마다 새로 만들면 지수적으로 돈다
// (스파이크: issue14999_reduced.pdf 10분 → 0.5초)
struct PlaceCensus {
  std::map<QPDFObjGen, ImagePlaces> images;
  std::set<QPDFObjGen> unknown_seen;
  int ops = 0;
  bool over_budget = false;
};

void walk_places(PlaceCensus& census, QPDFObjectHandle contents, QPDFObjectHandle resources,
                 const Mat6& base, bool unknown, int depth, std::set<QPDFObjGen>& stack);

// 자원의 패턴·Type3 글리프·ExtGState SMask 그룹 안 그림은 그리는 크기를 모른다
void walk_unknown_resources(PlaceCensus& census, QPDFObjectHandle resources, int depth) {
  if (!resources.isDictionary() || census.over_budget || depth > kPlaceMaxDepth) return;
  auto walk_once = [&](QPDFObjectHandle stream, QPDFObjectHandle parent) {
    if (!stream.isStream() || !census.unknown_seen.insert(stream.getObjGen()).second) return;
    QPDFObjectHandle res = stream.getDict().getKey("/Resources");
    if (!res.isDictionary()) res = parent;
    std::set<QPDFObjGen> stack;
    walk_places(census, stream, res, Mat6{1, 0, 0, 1, 0, 0}, true, depth + 1, stack);
  };
  QPDFObjectHandle patterns = resources.getKey("/Pattern");
  if (patterns.isDictionary())
    for (const auto& key : patterns.getKeys()) walk_once(patterns.getKey(key), resources);
  QPDFObjectHandle fonts = resources.getKey("/Font");
  if (fonts.isDictionary()) {
    for (const auto& key : fonts.getKeys()) {
      QPDFObjectHandle font = fonts.getKey(key);
      if (!font.isDictionary() || !font.getKey("/Subtype").isNameAndEquals("/Type3")) continue;
      QPDFObjectHandle procs = font.getKey("/CharProcs");
      QPDFObjectHandle font_res = font.getKey("/Resources");
      if (!font_res.isDictionary()) font_res = resources;
      if (procs.isDictionary())
        for (const auto& name : procs.getKeys()) walk_once(procs.getKey(name), font_res);
    }
  }
  QPDFObjectHandle states = resources.getKey("/ExtGState");
  if (states.isDictionary()) {
    for (const auto& key : states.getKeys()) {
      QPDFObjectHandle gs = states.getKey(key);
      if (!gs.isDictionary()) continue;
      QPDFObjectHandle smask = gs.getKey("/SMask");
      if (smask.isDictionary()) walk_once(smask.getKey("/G"), resources);
    }
  }
}

// q/Q/cm/Do 만 따라간다 (행 벡터 규칙, cm 은 ctm = M × ctm). 그림은 단위 정사각형의 두 변 길이를
// 남기고, Form 은 /Matrix × ctm 으로 들어간다
class PlaceWalker : public QPDFObjectHandle::ParserCallbacks {
 public:
  PlaceWalker(PlaceCensus& census, QPDFObjectHandle resources, const Mat6& base, bool unknown,
              int depth, std::set<QPDFObjGen>& stack)
      : census_(census),
        resources_(resources),
        ctm_(base),
        unknown_(unknown),
        depth_(depth),
        stack_(stack) {}

  void handleObject(QPDFObjectHandle obj) override {
    if (!obj.isOperator()) {
      if (operands_.size() < 8) operands_.push_back(obj);
      return;
    }
    if (++census_.ops > kPlaceOpBudget || census_.over_budget) {
      census_.over_budget = true;
      terminateParsing();
    }
    const std::string op = obj.getOperatorValue();
    if (op == "q") {
      saved_.push_back(ctm_);
    } else if (op == "Q") {
      if (!saved_.empty()) {
        ctm_ = saved_.back();
        saved_.pop_back();
      }
    } else if (op == "cm" && operands_.size() == 6) {
      Mat6 m{};
      bool ok = true;
      for (std::size_t i = 0; i < 6; ++i) {
        ok = ok && operands_[i].isNumber();
        m[i] = number_value(operands_[i]);
      }
      if (ok) ctm_ = mat_mul(m, ctm_);
    } else if (op == "Do" && operands_.size() == 1 && operands_[0].isName()) {
      draw(operands_[0].getName());
    }
    operands_.clear();
  }
  void handleEOF() override {}

 private:
  void draw(const std::string& name) {
    if (!resources_.isDictionary()) return;
    QPDFObjectHandle xobjects = resources_.getKey("/XObject");
    if (!xobjects.isDictionary()) return;
    QPDFObjectHandle x = xobjects.getKey(name);
    if (!x.isStream()) return;
    QPDFObjectHandle dict = x.getDict();
    QPDFObjectHandle subtype = dict.getKey("/Subtype");
    if (subtype.isNameAndEquals("/Image")) {
      ImagePlaces& use = census_.images[x.getObjGen()];
      if (unknown_)
        use.unknown = true;
      else
        use.places.emplace_back(std::hypot(ctm_[0], ctm_[1]), std::hypot(ctm_[2], ctm_[3]));
      return;
    }
    if (!subtype.isNameAndEquals("/Form")) return;
    QPDFObjectHandle res = dict.getKey("/Resources");
    if (!res.isDictionary()) res = resources_;  // 옛 규칙: 없으면 부모 자원
    const QPDFObjGen og = x.getObjGen();
    if (unknown_) {
      if (!census_.unknown_seen.insert(og).second) return;
      std::set<QPDFObjGen> stack;
      walk_places(census_, x, res, Mat6{1, 0, 0, 1, 0, 0}, true, depth_ + 1, stack);
      return;
    }
    if (depth_ >= kPlaceMaxDepth || stack_.count(og)) {
      // 깊이 초과·순환: 안의 그림은 크기를 모른다 (작게 잡아 지나치게 줄이지 않게)
      if (!census_.unknown_seen.insert(og).second) return;
      std::set<QPDFObjGen> stack;
      walk_places(census_, x, res, Mat6{1, 0, 0, 1, 0, 0}, true, depth_ + 1, stack);
      return;
    }
    stack_.insert(og);
    walk_places(census_, x, res, mat_mul(matrix_of(dict.getKey("/Matrix")), ctm_), false,
                depth_ + 1, stack_);
    stack_.erase(og);
  }

  PlaceCensus& census_;
  QPDFObjectHandle resources_;
  Mat6 ctm_;
  bool unknown_;
  int depth_;
  std::set<QPDFObjGen>& stack_;
  std::vector<QPDFObjectHandle> operands_;
  std::vector<Mat6> saved_;
};

void walk_places(PlaceCensus& census, QPDFObjectHandle contents, QPDFObjectHandle resources,
                 const Mat6& base, bool unknown, int depth, std::set<QPDFObjGen>& stack) {
  if (census.over_budget || depth > kPlaceMaxDepth + 1) return;
  PlaceWalker walker(census, resources, base, unknown, depth, stack);
  try {
    QPDFObjectHandle::parseContentStream(contents, &walker);
  } catch (const std::exception&) {
    // 깨진 콘텐츠: 거기까지 본 자리만 남는다. 뷰어도 그 뒤를 그리지 못한다
  }
  walk_unknown_resources(census, resources, depth);
}

// 주석 모양의 BBox 를 /Matrix 로 옮긴 상자를 /Rect 에 맞추는 행렬 (규격 12.5.5) 과 /Matrix 의 곱
Mat6 appearance_base(QPDFObjectHandle ap, QPDFObjectHandle rect) {
  QPDFObjectHandle dict = ap.getDict();
  const Mat6 m = matrix_of(dict.getKey("/Matrix"));
  QPDFObjectHandle bbox = dict.getKey("/BBox");
  if (!bbox.isArray() || bbox.getArrayNItems() != 4 || !rect.isArray() ||
      rect.getArrayNItems() != 4)
    return m;
  std::array<double, 4> b{}, r{};
  for (int i = 0; i < 4; ++i) {
    b[static_cast<std::size_t>(i)] = number_value(bbox.getArrayItem(i));
    r[static_cast<std::size_t>(i)] = number_value(rect.getArrayItem(i));
  }
  const PlaceBox box = mat_box(m, {b[0], b[1], b[2], b[3]});
  const double rw = std::abs(r[2] - r[0]), rh = std::abs(r[3] - r[1]);
  const double sx = box[2] > box[0] ? rw / (box[2] - box[0]) : 1.0;
  const double sy = box[3] > box[1] ? rh / (box[3] - box[1]) : 1.0;
  const Mat6 a{sx, 0, 0, sy, std::min(r[0], r[2]) - box[0] * sx,
               std::min(r[1], r[3]) - box[1] * sy};
  return mat_mul(m, a);
}

PlaceCensus collect_image_places(QPDF& q) {
  PlaceCensus census;
  for (QPDFPageObjectHelper& page : QPDFPageDocumentHelper(q).getAllPages()) {
    if (census.over_budget) break;
    QPDFObjectHandle page_obj = page.getObjectHandle();
    QPDFObjectHandle unit = page_obj.getKey("/UserUnit");
    const double u = unit.isNumber() && number_value(unit) > 0 ? number_value(unit) : 1.0;
    const Mat6 base{u, 0, 0, u, 0, 0};
    QPDFObjectHandle resources = page.getAttribute("/Resources", false);
    QPDFObjectHandle contents = page_obj.getKey("/Contents");
    if (contents.isStream() || contents.isArray()) {
      std::set<QPDFObjGen> stack;
      walk_places(census, contents, resources, base, false, 0, stack);
    }
    QPDFObjectHandle annots = page_obj.getKey("/Annots");
    if (!annots.isArray()) continue;
    for (QPDFObjectHandle annot : annots.aitems()) {
      if (!annot.isDictionary()) continue;
      QPDFObjectHandle ap = annot.getKey("/AP");
      if (!ap.isDictionary()) continue;
      for (const char* kind : {"/N", "/R", "/D"}) {
        QPDFObjectHandle entry = ap.getKey(kind);
        std::vector<QPDFObjectHandle> streams;
        if (entry.isStream()) {
          streams.push_back(entry);
        } else if (entry.isDictionary()) {
          for (const auto& state : entry.getKeys())
            if (entry.getKey(state).isStream()) streams.push_back(entry.getKey(state));
        }
        for (QPDFObjectHandle& stream : streams) {
          QPDFObjectHandle res = stream.getDict().getKey("/Resources");
          std::set<QPDFObjGen> stack{stream.getObjGen()};
          walk_places(census, stream, res,
                      mat_mul(appearance_base(stream, annot.getKey("/Rect")), base), false, 1,
                      stack);
        }
      }
    }
  }
  return census;
}

enum class FilterKind { kRaw, kDct, kJpx, kBilevel, kOther };

FilterKind filter_kind_of(QPDFObjectHandle filter, QPDFObjectHandle parms) {
  std::vector<std::string> names;
  if (filter.isName()) {
    names.push_back(filter.getName());
  } else if (filter.isArray()) {
    for (QPDFObjectHandle f : filter.aitems()) {
      if (!f.isName()) return FilterKind::kOther;
      names.push_back(f.getName());
    }
  } else if (!filter.isNull()) {
    return FilterKind::kOther;
  }
  FilterKind kind = FilterKind::kRaw;
  for (const std::string& n : names) {
    if (n == "/JPXDecode") return FilterKind::kJpx;
    if (n == "/JBIG2Decode" || n == "/CCITTFaxDecode" || n == "/CCF") return FilterKind::kBilevel;
    if (n == "/DCTDecode" || n == "/DCT") {
      kind = FilterKind::kDct;
    } else if (n != "/FlateDecode" && n != "/Fl" && n != "/LZWDecode" && n != "/LZW" &&
               n != "/ASCIIHexDecode" && n != "/AHx" && n != "/ASCII85Decode" && n != "/A85" &&
               n != "/RunLengthDecode" && n != "/RL") {
      return FilterKind::kOther;  // /Crypt·모르는 이름
    }
  }
  // DCT 의 /ColorTransform 은 qpdf 해독기가 따르지 않는다 — 건드리지 않는다
  auto has_color_transform = [](QPDFObjectHandle p) {
    return p.isDictionary() && p.hasKey("/ColorTransform");
  };
  if (kind == FilterKind::kDct) {
    if (has_color_transform(parms)) return FilterKind::kOther;
    if (parms.isArray())
      for (QPDFObjectHandle p : parms.aitems())
        if (has_color_transform(p)) return FilterKind::kOther;
  }
  return kind;
}

int image_components(QPDFObjectHandle cs) {
  if (cs.isName()) {
    const std::string n = cs.getName();
    if (n == "/DeviceGray") return 1;
    if (n == "/DeviceRGB") return 3;
    if (n == "/DeviceCMYK") return 4;
    return 0;
  }
  if (!cs.isArray() || cs.getArrayNItems() < 2 || !cs.getArrayItem(0).isName()) return 0;
  const std::string family = cs.getArrayItem(0).getName();
  if (family == "/CalGray") return 1;
  if (family == "/CalRGB") return 3;
  if (family == "/ICCBased") {
    QPDFObjectHandle icc = cs.getArrayItem(1);
    if (!icc.isStream()) return 0;
    QPDFObjectHandle n = icc.getDict().getKey("/N");
    if (!n.isInteger()) return 0;
    const long long v = n.getIntValue();
    return v == 1 || v == 3 || v == 4 ? static_cast<int>(v) : 0;
  }
  return 0;
}

int int_key(QPDFObjectHandle dict, const char* key) {
  QPDFObjectHandle v = dict.getKey(key);
  if (!v.isInteger()) return 0;
  const long long n = v.getIntValue();
  return n > 0 && n < (1LL << 30) ? static_cast<int>(n) : 0;
}

bool is_default_decode(QPDFObjectHandle decode, int comps) {
  if (decode.isNull()) return true;
  if (!decode.isArray() || decode.getArrayNItems() != comps * 2) return false;
  for (int i = 0; i < comps; ++i) {
    QPDFObjectHandle lo = decode.getArrayItem(2 * i), hi = decode.getArrayItem(2 * i + 1);
    if (!lo.isNumber() || !hi.isNumber() || number_value(lo) != 0 || number_value(hi) != 1)
      return false;
  }
  return true;
}

// JPEG 머리의 APP14 "Adobe" 표식 (Photoshop 의 반전 CMYK 관례)
bool has_adobe_marker(QPDFObjectHandle image) {
  auto raw = image.getRawStreamData();
  const auto* b = raw->getBuffer();
  const std::size_t n = std::min<std::size_t>(raw->getSize(), 65536);
  for (std::size_t i = 0; i + 9 < n; ++i) {
    if (b[i] == 0xFF && b[i + 1] == 0xEE && std::memcmp(b + i + 4, "Adobe", 5) == 0) return true;
  }
  return false;
}

std::uintmax_t raw_length(QPDFObjectHandle stream) {
  QPDFObjectHandle len = stream.getDict().getKey("/Length");
  if (len.isInteger() && len.getIntValue() >= 0)
    return static_cast<std::uintmax_t>(len.getIntValue());
  return stream.getRawStreamData()->getSize();
}

std::string buffer_string(Pl_Buffer& buffer) {
  auto b = buffer.getBufferSharedPointer();
  return {reinterpret_cast<const char*>(b->getBuffer()), b->getSize()};
}

// JPEG 부호화 (qpdf 의 libjpeg). CMYK 는 Adobe 표식 없이 반전하지 않은 표본 — PDFium·Poppler·
// CoreGraphics 모두 원본과 같게 그린다(스파이크). 실패는 nullopt
std::optional<std::string> encode_jpeg(const std::vector<std::uint8_t>& px, int w, int h, int comps,
                                       int quality) {
  try {
    Pl_Buffer out("onpdf-jpeg");
    const J_COLOR_SPACE cs = comps == 1 ? JCS_GRAYSCALE : comps == 3 ? JCS_RGB : JCS_CMYK;
    auto config = Pl_DCT::make_compress_config([quality, comps](jpeg_compress_struct* c) {
      jpeg_set_quality(c, quality, TRUE);
      if (comps == 4) c->write_Adobe_marker = FALSE;
    });
    Pl_DCT dct("onpdf-dct", &out, static_cast<JDIMENSION>(w), static_cast<JDIMENSION>(h), comps, cs,
               config.get());
    dct.write(px.data(), px.size());
    dct.finish();
    return buffer_string(out);
  } catch (const std::exception&) {
    return std::nullopt;
  }
}

// 만든 JPEG 을 다시 해독해 표본 수가 맞는지 (부호화기 오류를 쓰기 전에 잡는다)
bool jpeg_round_trips(const std::string& jpeg, int w, int h, int comps) {
  try {
    Pl_Buffer out("onpdf-jpeg-check");
    Pl_DCT dct("onpdf-dct-check", &out);
    dct.write(reinterpret_cast<const unsigned char*>(jpeg.data()), jpeg.size());
    dct.finish();
    return out.getBufferSharedPointer()->getSize() ==
           static_cast<std::size_t>(w) * static_cast<std::size_t>(h) *
               static_cast<std::size_t>(comps);
  } catch (const std::exception&) {
    return false;
  }
}

std::string encode_flate(const std::vector<std::uint8_t>& px) {
  Pl_Buffer out("onpdf-flate");
  Pl_Flate flate("onpdf-flate-enc", &out, Pl_Flate::a_deflate);
  flate.write(px.data(), px.size());
  flate.finish();
  return buffer_string(out);
}

struct SmaskFacts {
  bool ok = true;
  int width = 0, height = 0, bits = 0;
};

SmaskFacts smask_facts(QPDFObjectHandle smask, const std::map<QPDFObjGen, int>& users) {
  SmaskFacts f;
  if (!smask.isStream()) return f;  // 없음 (이름 /None 등도 없음으로 본다)
  QPDFObjectHandle d = smask.getDict();
  f.width = int_key(d, "/Width");
  f.height = int_key(d, "/Height");
  f.bits = int_key(d, "/BitsPerComponent");
  QPDFObjectHandle cs = d.getKey("/ColorSpace");
  const auto found = users.find(smask.getObjGen());
  f.ok = f.width > 0 && f.height > 0 && (f.bits == 8 || f.bits == 16) &&
         (cs.isNull() || cs.isNameAndEquals("/DeviceGray")) && !d.hasKey("/Matte") &&
         is_default_decode(d.getKey("/Decode"), 1) &&
         filter_kind_of(d.getKey("/Filter"), d.getKey("/DecodeParms")) == FilterKind::kRaw &&
         static_cast<std::int64_t>(f.width) * f.height <= kMaxCompressPixels &&
         (found == users.end() || found->second <= 1);
  return f;
}

// 해독본을 선언 크기(need)까지만 모은다. 압축 폭탄(작은 /Width 에 큰 Flate 본문)이 메모리를 다
// 쓰지 않게, 선언보다 한참 많이 나오면 해독을 멈춘다 (리뷰 W2)
class LimitedSink : public Pipeline {
 public:
  explicit LimitedSink(std::size_t need)
      : Pipeline("onpdf-limited", nullptr), need_(need), cap_(need + need / 2 + (1u << 20)) {
    data_.reserve(need);
  }
  void write(unsigned char const* data, size_t len) override {
    total_ += len;
    if (total_ > cap_) {
      overflow_ = true;
      throw std::length_error("decoded image larger than declared");
    }
    const std::size_t keep = std::min(len, need_ - std::min(need_, data_.size()));
    data_.append(reinterpret_cast<const char*>(data), keep);
  }
  void finish() override {}
  bool overflow() const { return overflow_; }
  std::string take() { return std::move(data_); }

 private:
  std::size_t need_, cap_, total_ = 0;
  std::string data_;
  bool overflow_ = false;
};

enum class DecodeOutcome { kOk, kFailed, kTooLarge };

// need 바이트를 해독해 out 에. 선언보다 짧으면 kFailed, 한참 길면 kTooLarge
DecodeOutcome decode_limited(QPDFObjectHandle stream, std::size_t need, std::string& out) {
  LimitedSink sink(need);
  bool ok = false;
  try {
    bool attempted = false;
    ok = stream.pipeStreamData(&sink, &attempted, 0, qpdf_dl_all, true, false) && attempted;
  } catch (const std::exception&) {
    ok = false;
  }
  if (sink.overflow()) return DecodeOutcome::kTooLarge;
  out = sink.take();
  if (!ok || out.size() < need) return DecodeOutcome::kFailed;
  return DecodeOutcome::kOk;
}

// 그림 하나: 해독 → 축소 → JPEG → 왕복 확인 → (SMask 도) → 작아질 때만 교체. 건드리지 않으면 이유
ImageSkip recompress_image(QPDFObjectHandle image, const ImageFacts& facts,
                           const ImageAction& action, const SmaskFacts& smask,
                           std::uintmax_t& before, std::uintmax_t& after) {
  QPDFObjectHandle dict = image.getDict();
  QPDFObjectHandle smask_obj = dict.getKey("/SMask");
  const bool has_smask = smask_obj.isStream();
  const std::uintmax_t smask_len = has_smask ? raw_length(smask_obj) : 0;
  before = raw_length(image) + smask_len;
  after = before;
  const int w = facts.width, h = facts.height, comps = facts.components;
  const std::size_t need = static_cast<std::size_t>(w) * static_cast<std::size_t>(h) *
                           static_cast<std::size_t>(comps) *
                           static_cast<std::size_t>(facts.bits / 8);
  std::string decoded;
  switch (decode_limited(image, need, decoded)) {
    case DecodeOutcome::kOk:
      break;
    case DecodeOutcome::kFailed:
      return ImageSkip::kDecodeFailed;
    case DecodeOutcome::kTooLarge:
      return ImageSkip::kTooLarge;
  }
  const int nw = action.new_width, nh = action.new_height;
  std::vector<std::uint8_t> px = ::onpdf::image::box_downsample(
      std::span(reinterpret_cast<const std::uint8_t*>(decoded.data()), need), w, h, comps,
      facts.bits, nw, nh);
  std::string().swap(decoded);  // 해독본은 바로 놓는다 (큰 스캔)
  if (px.empty()) return ImageSkip::kDecodeFailed;
  auto jpeg = encode_jpeg(px, nw, nh, comps, action.quality);
  std::vector<std::uint8_t>().swap(px);
  if (!jpeg || !jpeg_round_trips(*jpeg, nw, nh, comps)) return ImageSkip::kDecodeFailed;

  std::optional<std::string> new_smask;
  int snw = smask.width, snh = smask.height;
  if (has_smask && (action.downsample(facts) || smask.bits == 16)) {
    snw = std::clamp(static_cast<int>(std::lround(static_cast<double>(smask.width) * nw / w)), 1,
                     smask.width);
    snh = std::clamp(static_cast<int>(std::lround(static_cast<double>(smask.height) * nh / h)), 1,
                     smask.height);
    const std::size_t alpha_need = static_cast<std::size_t>(smask.width) *
                                   static_cast<std::size_t>(smask.height) *
                                   static_cast<std::size_t>(smask.bits / 8);
    std::string alpha;
    if (decode_limited(smask_obj, alpha_need, alpha) != DecodeOutcome::kOk)
      return ImageSkip::kSmask;
    auto shrunk = ::onpdf::image::box_downsample(
        std::span(reinterpret_cast<const std::uint8_t*>(alpha.data()), alpha_need), smask.width,
        smask.height, 1, smask.bits, snw, snh);
    if (shrunk.empty()) return ImageSkip::kSmask;
    new_smask = encode_flate(shrunk);
  }
  const std::uintmax_t candidate = jpeg->size() + (new_smask ? new_smask->size() : smask_len);
  if (candidate >= before) return ImageSkip::kNotSmaller;

  image.replaceStreamData(*jpeg, QPDFObjectHandle::newName("/DCTDecode"),
                          QPDFObjectHandle::newNull());
  dict.replaceKey("/Width", QPDFObjectHandle::newInteger(nw));
  dict.replaceKey("/Height", QPDFObjectHandle::newInteger(nh));
  dict.replaceKey("/BitsPerComponent", QPDFObjectHandle::newInteger(8));
  if (new_smask) {
    smask_obj.replaceStreamData(*new_smask, QPDFObjectHandle::newName("/FlateDecode"),
                                QPDFObjectHandle::newNull());
    QPDFObjectHandle sd = smask_obj.getDict();
    sd.replaceKey("/Width", QPDFObjectHandle::newInteger(snw));
    sd.replaceKey("/Height", QPDFObjectHandle::newInteger(snh));
    sd.replaceKey("/BitsPerComponent", QPDFObjectHandle::newInteger(8));
  }
  after = candidate;
  return ImageSkip::kNone;
}

Result<void> compress_images(QPDF& q, const ImagePass& pass, CompressReport& report) {
  const bool lossy = pass.params.threshold_dpi > 0;
  if (lossy && q.isEncrypted() && !q.ownerPasswordMatched() && !q.allowModifyOther())
    return make_error(ErrorCode::kPermissionDenied,
                      "compress: the document does not allow changing its content");
  std::vector<QPDFObjectHandle> images;
  std::map<QPDFObjGen, int> smask_users;
  for (QPDFObjectHandle obj : q.getAllObjects()) {
    if (!obj.isStream() || !obj.getDict().getKey("/Subtype").isNameAndEquals("/Image")) continue;
    QPDFObjectHandle smask = obj.getDict().getKey("/SMask");
    if (smask.isStream()) ++smask_users[smask.getObjGen()];
    images.push_back(obj);
  }
  // SMask 로 쓰이는 그림은 본 그림과 함께 다룬다
  std::vector<QPDFObjectHandle> primary;
  for (QPDFObjectHandle& obj : images)
    if (!smask_users.count(obj.getObjGen())) primary.push_back(obj);
  report.images = static_cast<int>(primary.size());
  if (!lossy) return {};

  // 자리 말고는 다 아는 사실을 먼저 읽는다. 자리를 빼면 모두 건너뛸 그림뿐이면 걷지 않는다 —
  // 선만 있는 큰 도면에서 자리 걷기가 시간의 대부분이다 (리뷰 W1)
  std::vector<ImageFacts> all_facts(primary.size());
  std::vector<SmaskFacts> all_smasks(primary.size());
  bool any_candidate = false;
  for (std::size_t i = 0; i < primary.size(); ++i) {
    QPDFObjectHandle d = primary[i].getDict();
    ImageFacts& facts = all_facts[i];
    facts.width = int_key(d, "/Width");
    facts.height = int_key(d, "/Height");
    facts.bits = int_key(d, "/BitsPerComponent");
    QPDFObjectHandle image_mask = d.getKey("/ImageMask");
    facts.image_mask = image_mask.isBool() && image_mask.getBoolValue();
    facts.mask = !d.getKey("/Mask").isNull();
    switch (filter_kind_of(d.getKey("/Filter"), d.getKey("/DecodeParms"))) {
      case FilterKind::kRaw:
        facts.codec = ImageFacts::Codec::kRaw;
        break;
      case FilterKind::kDct:
        facts.codec = ImageFacts::Codec::kDct;
        break;
      case FilterKind::kJpx:
        facts.codec = ImageFacts::Codec::kJpx;
        break;
      case FilterKind::kBilevel:
        facts.codec = ImageFacts::Codec::kBilevel;
        break;
      case FilterKind::kOther:
        facts.codec = ImageFacts::Codec::kOther;
        break;
    }
    facts.components = image_components(d.getKey("/ColorSpace"));
    facts.default_decode = facts.components == 0 || is_default_decode(d.getKey("/Decode"),
                                                                     facts.components);
    all_smasks[i] = smask_facts(d.getKey("/SMask"), smask_users);
    facts.smask_ok = all_smasks[i].ok;
    // 자리를 모른다고 두면 판정은 자리 앞의 검사를 모두 지난 그림에서만 kUnknownPlace 다
    ImageFacts probe = facts;
    probe.unknown_place = true;
    if (plan_image_action(probe, pass.params).skip == ImageSkip::kUnknownPlace)
      any_candidate = true;
  }
  PlaceCensus census;
  if (any_candidate) census = collect_image_places(q);
  report.walk_over_budget = census.over_budget;
  for (std::size_t i = 0; i < primary.size(); ++i) {
    if (pass.should_cancel && pass.should_cancel())
      return make_error(ErrorCode::kCancelled, "compress cancelled");
    if (pass.progress) pass.progress(10 + static_cast<int>(75 * i / primary.size()));
    QPDFObjectHandle image = primary[i];
    QPDFObjectHandle d = image.getDict();
    ImageFacts& facts = all_facts[i];
    const SmaskFacts& smask = all_smasks[i];
    const auto use = census.images.find(image.getObjGen());
    if (use != census.images.end()) {
      facts.places = use->second.places;
      facts.unknown_place = use->second.unknown;
    }
    if (census.over_budget) facts.unknown_place = true;
    std::uintmax_t before = raw_length(image);
    QPDFObjectHandle smask_obj = d.getKey("/SMask");
    if (smask_obj.isStream()) before += raw_length(smask_obj);
    std::uintmax_t after = before;
    ImageAction action = plan_image_action(facts, pass.params);
    // 표식 검사는 원시 바이트를 읽으므로 나머지가 모두 통과한 DCT CMYK 에만
    if (action.skip == ImageSkip::kNone && facts.codec == ImageFacts::Codec::kDct &&
        facts.components == 4 && has_adobe_marker(image))
      action.skip = ImageSkip::kAdobeCmyk;
    ImageSkip result = action.skip;
    if (result == ImageSkip::kNone) {
      try {
        result = recompress_image(image, facts, action, smask, before, after);
      } catch (const std::bad_alloc&) {
        result = ImageSkip::kTooLarge;
        after = before;
      } catch (const std::exception&) {
        result = ImageSkip::kDecodeFailed;
        after = before;
      }
    }
    report.image_bytes_before += before;
    report.image_bytes_after += after;
    if (result == ImageSkip::kNone) {
      ++report.recompressed;
      if (action.downsample(facts)) ++report.downsampled;
    } else {
      ++report.skipped[std::string(image_skip_name(result))];
    }
  }
  if (pass.progress) pass.progress(85);
  return {};
}

}  // namespace

Result<std::vector<ImageCensusEntry>> QpdfTools::image_census(const std::filesystem::path& file,
                                                             std::string_view password) {
  try {
    const auto owned = open_qpdf_file(file, password);  // (#264)
    QPDF& q = *owned;
    auto name_of = [](QPDFObjectHandle h) -> std::string {
      if (h.isName()) return h.getName().substr(1);
      if (h.isArray() && h.getArrayNItems() > 0 && h.getArrayItem(0).isName())
        return h.getArrayItem(0).getName().substr(1);
      return {};
    };
    std::set<QPDFObjGen> smasks;
    std::vector<QPDFObjectHandle> images;
    for (QPDFObjectHandle obj : q.getAllObjects()) {
      if (!obj.isStream() || !obj.getDict().getKey("/Subtype").isNameAndEquals("/Image")) continue;
      images.push_back(obj);
      if (QPDFObjectHandle sm = obj.getDict().getKey("/SMask"); sm.isStream())
        smasks.insert(sm.getObjGen());
    }
    std::vector<ImageCensusEntry> out;
    for (QPDFObjectHandle& obj : images) {
      if (smasks.count(obj.getObjGen())) continue;
      QPDFObjectHandle d = obj.getDict();
      ImageCensusEntry e;
      e.name = name_of(d.getKey("/Name"));
      e.width = int_key(d, "/Width");
      e.height = int_key(d, "/Height");
      e.bits = int_key(d, "/BitsPerComponent");
      e.color_space = name_of(d.getKey("/ColorSpace"));
      e.filter = name_of(d.getKey("/Filter"));
      e.raw_bytes = raw_length(obj);
      e.adobe_marker = e.filter == "DCTDecode" && has_adobe_marker(obj);
      try {
        const std::string samples = stream_bytes(obj);
        e.decoded_hash = fnv1a_hex(std::span(reinterpret_cast<const std::uint8_t*>(samples.data()),
                                             samples.size()));
      } catch (const std::exception&) {
      }
      if (QPDFObjectHandle sm = d.getKey("/SMask"); sm.isStream()) {
        e.has_smask = true;
        e.smask_width = int_key(sm.getDict(), "/Width");
        e.smask_height = int_key(sm.getDict(), "/Height");
        e.smask_bits = int_key(sm.getDict(), "/BitsPerComponent");
        e.smask_filter = name_of(sm.getDict().getKey("/Filter"));
      }
      out.push_back(std::move(e));
    }
    return out;
  } catch (const std::exception& e) {
    const std::string text = e.what();
    if (is_password_error(text)) return make_error(ErrorCode::kPasswordRequired, text);
    return make_error(ErrorCode::kJobFailed, text);
  }
}

}  // namespace onpdf::engine
