#include "onpdf/core/engine/new_document.h"

#include "onpdf/core/engine/pdfium_document.h"
#include "onpdf/core/engine/qpdf_tools.h"

#include <cmath>
#include <string>
#include <utility>

namespace onpdf::engine {
namespace {

constexpr double kMaxPageSide = 14400.0;  // insert_blank_pages 와 같다
constexpr double kSizeTolerance = 0.01;

bool size_ok(PageSize size) {
  return size.width >= 1.0 && size.width <= kMaxPageSide && size.height >= 1.0 &&
         size.height <= kMaxPageSide;
}

Error page_error(int index, const Error& error) {
  return Error{error.code, "page " + std::to_string(index + 1) + ": " + error.message};
}

}  // namespace

Result<SaveResult> create_document_safely(const std::filesystem::path& target,
                                          std::vector<NewPageSpec> pages,
                                          const NewDocumentProgress& progress) {
  const int total = static_cast<int>(pages.size());
  if (total < 1 || total > kMaxNewPages)
    return make_error(ErrorCode::kInvalidArgument, "new document: page count out of range");
  for (const NewPageSpec& page : pages) {
    if (!size_ok(page.size))
      return make_error(ErrorCode::kInvalidArgument, "new document: page size out of range");
  }
  // 기대값은 소스를 놓기 전에 적어 둔다
  std::vector<PageSize> sizes;
  sizes.reserve(pages.size());
  for (const NewPageSpec& page : pages) sizes.push_back(page.size);

  auto doc = PdfiumDocument::create_blank(pages.front().size);
  if (!doc) return std::unexpected(doc.error());
  for (int k = 0; k < total; ++k) {
    NewPageSpec& page = pages[static_cast<std::size_t>(k)];
    if (k > 0) {
      if (auto blank = doc->insert_blank_pages(k, page.size, 1); !blank)
        return std::unexpected(page_error(k, blank.error()));
    }
    if (page.image) {
      auto added = doc->add_image_object(k, ImageSpec{std::move(*page.image), page.image_rect, {}});
      page.image.reset();  // 쪽에 들어갔다 — 사진 여러 장이면 수백 MB 다
      if (!added) return std::unexpected(page_error(k, added.error()));
    }
    if (progress) progress(k + 1, total);
  }

  SafeWriteHooks hooks;
  hooks.write = [&](const std::vector<std::filesystem::path>& temps) -> Result<void> {
    return doc->save_to(temps.front(), false);
  };
  hooks.verify = [&](std::size_t, const std::filesystem::path&,
                     const std::filesystem::path& temp) -> Result<void> {
    auto reopened = PdfiumDocument::open(temp);
    if (!reopened) return std::unexpected(reopened.error());
    if (reopened->page_count() != total)
      return make_error(ErrorCode::kSaveVerifyFailed, "new document: page count differs");
    for (int k = 0; k < total; ++k) {
      auto size = reopened->page_size(k);
      if (!size) return std::unexpected(size.error());
      const PageSize want = sizes[static_cast<std::size_t>(k)];
      if (std::abs(size->width - want.width) > kSizeTolerance ||
          std::abs(size->height - want.height) > kSizeTolerance)
        return make_error(ErrorCode::kSaveVerifyFailed, "new document: page size differs");
    }
    auto checked = QpdfTools::check(temp);
    if (!checked)
      return make_error(ErrorCode::kSaveVerifyFailed,
                        "new document: structure check failed: " + checked.error().message);
    // 처음부터 만든 파일은 경고도 없어야 한다 (복구 저장 #281 과 같은 기준)
    if (!checked->warnings.empty())
      return make_error(ErrorCode::kSaveVerifyFailed,
                        "new document: qpdf warnings: " + checked->warnings.front());
    return {};
  };
  auto results = write_files_safely({target}, hooks);
  if (!results) return std::unexpected(results.error());
  return results->front();
}

}  // namespace onpdf::engine
