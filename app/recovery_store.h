#pragma once

// 저장하지 않은 편집의 복구 파일 (#379): 편집 뒤 지금 문서를 앱 데이터 폴더에 한 벌 써 두고, 비정상
// 종료 뒤 다음 실행이 되살린다. 원본 파일은 건드리지 않는다. 파일마다 최신 한 벌만 두고(경로의
// 해시로 폴더를 나눈다), 폴더는 소유자만 읽는다. 위젯을 모른다. 메인 스레드 전용 — 문서 바이트만
// 워커의 안전 저장이 쓴다

#include <QDateTime>
#include <QLockFile>
#include <QString>
#include <QtGlobal>
#include <memory>
#include <optional>
#include <vector>

namespace onpdf::app::recovery {

struct Entry {
  QString original;           // 편집하던 파일 (절대 경로)
  QString file;               // 복구 파일
  QDateTime saved_at;         // 복구 파일을 쓴 때
  qint64 original_size = -1;  // 그때 디스크의 원본. 그 뒤 바뀌었는지 비교한다
  qint64 original_mtime_ms = -1;  // (없었으면 둘 다 -1)
  // 복구 파일을 쓴 뒤 원본이 바뀌었거나 사라졌다
  [[nodiscard]] bool original_changed() const;
};

// 복구 폴더. 설정 파일 경로를 따로 정했으면(테스트) 그 옆의 recovery, 아니면 앱 데이터 폴더
[[nodiscard]] QString root();
// 지난 실행이 남긴 복구 파일, 최신 먼저. 지금 다른 OnPdf 가 쓰는 것은 뺀다
[[nodiscard]] std::vector<Entry> pending();
// 복구 파일을 지운다
void remove(const Entry& entry);

// 열린 문서 하나의 복구 파일. 잡고 있는 동안 잠금 파일로 다른 실행이 가져가지 못하게 한다.
// 소멸은 파일을 지우지 않는다 — 지우는 것은 discard 뿐이다(저장·버리기·정상 종료)
class Slot {
 public:
  // original 의 복구 파일을 쓸 준비 (폴더·잠금). 쓸 경로를 돌려준다. 폴더를 못 만들거나 다른 실행이
  // 같은 파일을 잡고 있으면 빈 문자열. 다른 문서를 잡고 있었으면 그것은 지운다
  QString prepare(const QString& original);
  // 바이트를 다 쓴 뒤 정보를 적는다. 이것이 있어야 pending 에 나온다
  bool commit();
  // 되살린 항목을 이어서 맡는다
  bool adopt(const Entry& entry);
  void discard();
  [[nodiscard]] bool active() const noexcept { return lock_ != nullptr; }

 private:
  QString original_;
  QString dir_;
  std::unique_ptr<QLockFile> lock_;
};

}  // namespace onpdf::app::recovery
