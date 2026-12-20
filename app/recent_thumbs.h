#pragma once

// 최근 문서 첫 쪽 썸네일 캐시 (#338). 시작 화면은 최근 파일을 열지 않는다 — 문서를 OnPdf 에서
// 열거나 저장했을 때 그린 첫 쪽을 PNG 로 남겨 두고 카드에 보인다. 암호 문서는 남기지 않는다
// (MainWindow 가 판단). 뿌리는 backup_store 와 같은 규칙: Settings::default_path() 가 있으면
// (테스트·--self-test) 그 옆, 아니면 AppLocalDataLocation.

#include <QImage>
#include <QString>
#include <QStringList>

namespace onpdf::app::recent_thumbs {

inline constexpr int kWidth = 248;  // 카드 썸네일 124pt × 2배

[[nodiscard]] QString root();
[[nodiscard]] QString path_for(const QString& original);  // sha256(절대 경로) 앞 16자 + .png
[[nodiscard]] QImage load(const QString& original);       // 없거나 깨졌으면 null
bool save(const QString& original, const QImage& image);  // QSaveFile — 실패면 false (무시해도 됨)
void remove(const QString& original);
void prune(const QStringList& keep);  // keep 에 없는 원본의 썸네일을 지운다

}  // namespace onpdf::app::recent_thumbs
