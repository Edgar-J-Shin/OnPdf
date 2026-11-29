#include "sfnt_name.h"

#include <algorithm>
#include <tuple>

namespace onpdf::edit::detail {
namespace {

std::uint16_t read_u16(std::span<const std::uint8_t> data, std::size_t at) {
  return static_cast<std::uint16_t>((data[at] << 8) | data[at + 1]);
}

void write_u16(std::vector<std::uint8_t>& out, std::uint32_t value) {
  out.push_back(static_cast<std::uint8_t>((value >> 8) & 0xFF));
  out.push_back(static_cast<std::uint8_t>(value & 0xFF));
}

constexpr std::size_t kRecordSize = 12;

std::vector<std::uint8_t> encode(std::uint16_t platform, std::string_view ascii) {
  std::vector<std::uint8_t> out;
  const bool utf16 = platform == 0 || platform == 3;
  for (char c : ascii) {
    if (utf16) out.push_back(0);
    out.push_back(static_cast<std::uint8_t>(c));
  }
  return out;
}

bool allowed_postscript_char(char c) {
  if (c < 33 || c > 126) return false;
  // `#` 은 PostScript 에서는 쓸 수 있지만 PDF 이름의 이스케이프 문자라 쓰는 쪽(PDFium·qpdf)이 `#23`
  // 으로 바꿔 글꼴 파일 이름과 사전 이름이 달라진다 — 뺀다
  return std::string_view("[](){}<>/%#").find(c) == std::string_view::npos;
}

}  // namespace

std::string NameRecord::ascii() const {
  std::string out;
  const bool utf16 = platform == 0 || platform == 3;
  for (std::size_t i = 0; i < bytes.size(); i += utf16 ? 2 : 1) {
    unsigned code = bytes[i];
    if (utf16) code = i + 1 < bytes.size() ? (code << 8) | bytes[i + 1] : 0xFFFF;
    out.push_back(code < 0x80 ? static_cast<char>(code) : '?');
  }
  return out;
}

std::optional<std::vector<NameRecord>> parse_name_table(std::span<const std::uint8_t> table) {
  if (table.size() < 6) return std::nullopt;
  const std::uint16_t format = read_u16(table, 0);
  const std::uint16_t count = read_u16(table, 2);
  const std::size_t storage = read_u16(table, 4);
  if (format > 1 || 6 + count * kRecordSize > table.size() || storage > table.size())
    return std::nullopt;
  std::vector<NameRecord> records;
  records.reserve(count);
  for (std::size_t i = 0; i < count; ++i) {
    const std::size_t at = 6 + i * kRecordSize;
    NameRecord record;
    record.platform = read_u16(table, at);
    record.encoding = read_u16(table, at + 2);
    record.language = read_u16(table, at + 4);
    record.name_id = read_u16(table, at + 6);
    const std::size_t length = read_u16(table, at + 8);
    const std::size_t offset = storage + read_u16(table, at + 10);
    if (offset + length > table.size()) return std::nullopt;
    if (format == 1 && record.language >= 0x8000) continue;  // 언어 태그 레코드
    record.bytes.assign(table.begin() + static_cast<std::ptrdiff_t>(offset),
                        table.begin() + static_cast<std::ptrdiff_t>(offset + length));
    records.push_back(std::move(record));
  }
  return records;
}

std::vector<std::uint8_t> build_name_table(std::vector<NameRecord> records) {
  std::sort(records.begin(), records.end(), [](const NameRecord& a, const NameRecord& b) {
    return std::tie(a.platform, a.encoding, a.language, a.name_id) <
           std::tie(b.platform, b.encoding, b.language, b.name_id);
  });
  std::vector<std::uint8_t> out;
  write_u16(out, 0);
  write_u16(out, static_cast<std::uint32_t>(records.size()));
  write_u16(out, static_cast<std::uint32_t>(6 + records.size() * kRecordSize));
  std::vector<std::uint8_t> strings;
  for (const NameRecord& r : records) {
    // 문자열 하나는 0xFFFF 바이트 이하, 저장 영역 오프셋도 16비트 — 넘치면 빈 문자열로
    const bool fits = r.bytes.size() <= 0xFFFF && strings.size() + r.bytes.size() <= 0xFFFF;
    write_u16(out, r.platform);
    write_u16(out, r.encoding);
    write_u16(out, r.language);
    write_u16(out, r.name_id);
    write_u16(out, fits ? static_cast<std::uint32_t>(r.bytes.size()) : 0);
    write_u16(out, fits ? static_cast<std::uint32_t>(strings.size()) : 0);
    if (fits) strings.insert(strings.end(), r.bytes.begin(), r.bytes.end());
  }
  out.insert(out.end(), strings.begin(), strings.end());
  return out;
}

std::vector<std::uint8_t> rename_postscript(std::span<const std::uint8_t> table,
                                            std::string_view ps_name) {
  std::vector<NameRecord> records = parse_name_table(table).value_or(std::vector<NameRecord>{});
  bool windows_english = false;
  for (NameRecord& r : records) {
    if (r.name_id != kPostScriptNameId) continue;
    r.bytes = encode(r.platform, ps_name);
    if (r.platform == 3 && r.encoding == 1 && r.language == 0x409) windows_english = true;
  }
  if (!windows_english) records.push_back({3, 1, 0x409, kPostScriptNameId, encode(3, ps_name)});
  return build_name_table(std::move(records));
}

std::string sanitize_postscript_name(std::string_view name, std::size_t max_length) {
  std::string out;
  for (char c : name) {
    if (out.size() >= max_length) break;
    if (allowed_postscript_char(c)) out.push_back(c);
  }
  return out;
}

std::string instance_postscript_name(std::string_view prefix, std::string_view subfamily) {
  const std::string head = sanitize_postscript_name(prefix);
  if (head.empty()) return {};
  const std::string tail = sanitize_postscript_name(subfamily);
  return tail.empty() ? head : head + "-" + tail;
}

}  // namespace onpdf::edit::detail
