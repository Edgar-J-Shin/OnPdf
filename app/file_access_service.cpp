#include "file_access_service.h"

#include "onpdf/core/platform/file_access.h"
#include "onpdf/core/platform/path.h"
#include "settings.h"

#include <QFileInfo>
#include <span>

namespace onpdf::app {
namespace {

class PlatformBookmarks : public BookmarkProvider {
 public:
  std::optional<QByteArray> create(const QString& path) override {
    auto data = platform::create_bookmark(path_from_utf8(path.toStdString()));
    if (!data || data->empty()) return std::nullopt;
    return QByteArray(reinterpret_cast<const char*>(data->data()),
                      static_cast<qsizetype>(data->size()));
  }

  std::optional<Access> open(const QByteArray& bookmark, Failure* failure) override {
    auto access = platform::open_bookmark(std::span<const std::uint8_t>(
        reinterpret_cast<const std::uint8_t*>(bookmark.constData()),
        static_cast<std::size_t>(bookmark.size())));
    if (!access) {
      if (failure != nullptr)
        *failure =
            access.error().code == ErrorCode::kPermissionDenied ? Failure::kDenied
                                                                : Failure::kMissing;
      return std::nullopt;
    }
    Access out;
    out.path = QString::fromStdString(path_to_utf8(access->path()));
    out.stale = access->stale();
    out.lease = std::make_shared<platform::ScopedFileAccess>(std::move(*access));
    return out;
  }
};

std::unique_ptr<BookmarkProvider> (*g_factory)() = nullptr;
std::optional<bool> g_enabled;

}  // namespace

void FileAccessService::set_provider_factory_for_testing(
    std::unique_ptr<BookmarkProvider> (*factory)()) {
  g_factory = factory;
}

void FileAccessService::set_enabled_for_testing(std::optional<bool> enabled) {
  g_enabled = enabled;
}

FileAccessService::FileAccessService(Settings& settings)
    : settings_(settings),
      provider_(g_factory != nullptr ? g_factory() : std::make_unique<PlatformBookmarks>()),
      enabled_(g_enabled.value_or(platform::is_sandboxed())) {}

FileAccessService::~FileAccessService() = default;

bool FileAccessService::enabled() const {
  return enabled_;
}

void FileAccessService::remember(const QString& path) {
  if (!enabled_ || path.isEmpty()) return;
  const QString absolute = QFileInfo(path).absoluteFilePath();
  if (auto data = provider_->create(absolute)) settings_.set_bookmark(absolute, *data);
  // 만들지 못하면 이전 북마크를 둔다 (다음 실행에 경로로만 시도하는 것보다 낫다)
}

std::optional<FileAccessService::Reopened> FileAccessService::reopen(
    const QString& path, BookmarkProvider::Failure* failure) {
  const QString absolute = QFileInfo(path).absoluteFilePath();
  const QByteArray bookmark = enabled_ ? settings_.bookmark(absolute) : QByteArray();
  if (bookmark.isEmpty()) {
    if (enabled_ && !QFileInfo::exists(absolute)) {
      if (failure != nullptr) *failure = BookmarkProvider::Failure::kMissing;
      return std::nullopt;
    }
    return Reopened{absolute, nullptr};
  }
  auto access = provider_->open(bookmark, failure);
  if (!access) return std::nullopt;
  const QString resolved = QFileInfo(access->path).absoluteFilePath();
  if (resolved != absolute) settings_.rename_document(absolute, resolved);  // 옮긴 파일
  if (access->stale) {
    if (auto fresh = provider_->create(resolved)) settings_.set_bookmark(resolved, *fresh);
  }
  return Reopened{resolved, std::move(access->lease)};
}

}  // namespace onpdf::app
