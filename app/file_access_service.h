#pragma once

// 기억한 파일 다시 열기 (#360 — Mac App Store 샌드박스). 샌드박스에서는 다시 실행한 뒤 경로만으로는
// 파일을 열 수 없다: 열기·저장할 때(권한이 있을 때) 보안 범위 북마크를 만들어 Settings 에 두고,
// 최근 문서·고정·충돌 뒤 다시 열기는 그 북마크로 접근을 얻는다. 샌드박스가 아니면 북마크를 만들지
// 않고 경로를 그대로 쓴다(DMG·Windows 동작 불변). 메인 스레드 전용

#include <QByteArray>
#include <QString>
#include <memory>
#include <optional>

namespace onpdf::app {

class Settings;

// 북마크를 실제로 만들고 여는 쪽 (기본 = core platform::, 테스트 = 가짜)
class BookmarkProvider {
 public:
  struct Access {
    QString path;                 // resolve 한 실제 경로 (옮긴 파일이면 새 경로)
    bool stale = false;           // 다시 만들어 저장해야 한다
    std::shared_ptr<void> lease;  // 살아 있는 동안 접근 권한 유지
  };
  enum class Failure { kMissing, kDenied };

  virtual ~BookmarkProvider() = default;
  [[nodiscard]] virtual std::optional<QByteArray> create(const QString& path) = 0;
  [[nodiscard]] virtual std::optional<Access> open(const QByteArray& bookmark,
                                                   Failure* failure) = 0;
};

class FileAccessService {
 public:
  explicit FileAccessService(Settings& settings);
  ~FileAccessService();

  // 북마크를 쓰는가 (샌드박스, 또는 테스트가 켬)
  [[nodiscard]] bool enabled() const;

  // 지금 권한이 있는 파일의 북마크를 만들어 둔다 (열기·저장 성공 때). 쓰지 않으면 아무것도 안 한다
  void remember(const QString& path);

  struct Reopened {
    QString path;                 // 열 경로
    std::shared_ptr<void> lease;  // 문서가 열린 동안 쥔다 (북마크가 없으면 null)
  };
  // 기억한 파일을 다시 열 준비. 북마크가 없으면 경로 그대로. 옮긴 파일이면 Settings 의 경로를
  // 바꾼다. 실패면 nullopt + failure
  [[nodiscard]] std::optional<Reopened> reopen(const QString& path,
                                               BookmarkProvider::Failure* failure = nullptr);

  // 테스트: 공급자·사용 여부를 바꾼다 (프로세스 전역, 다음에 만드는 서비스부터). nullptr·nullopt 면
  // 기본
  static void set_provider_factory_for_testing(std::unique_ptr<BookmarkProvider> (*factory)());
  static void set_enabled_for_testing(std::optional<bool> enabled);

 private:
  Settings& settings_;
  std::unique_ptr<BookmarkProvider> provider_;
  bool enabled_ = false;
};

}  // namespace onpdf::app
