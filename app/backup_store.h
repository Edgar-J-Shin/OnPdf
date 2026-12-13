#pragma once

// 원본 백업 (UX 계획 6단계, #315): 열린 파일에 처음 덮어써 저장하기 직전에 디스크의 원래 파일을
// 앱 데이터 폴더에 한 벌 복사해 둔다. "원본으로 되돌리기" 는 그 복사본을 원래 자리에 되돌린다.
// 파일마다 최신 한 벌만 둔다 (경로의 해시로 폴더를 나눈다). 위젯을 모른다

#include <QDateTime>
#include <QString>

namespace onpdf::app::backup {

// 백업을 두는 폴더. 설정 파일 경로를 따로 정했으면(테스트) 그 옆의 backups, 아니면 앱 데이터 폴더
[[nodiscard]] QString root();
// original 의 백업 파일 경로 (있든 없든)
[[nodiscard]] QString path_for(const QString& original);
[[nodiscard]] bool exists_for(const QString& original);
// 백업을 만든 때 (없으면 무효)
[[nodiscard]] QDateTime time_for(const QString& original);
// original 을 백업으로 복사한다 (이전 백업은 바꾼다). 임시 파일에 쓴 뒤 교체한다
bool make(const QString& original);
// 백업을 original 자리에 되돌린다. 임시 파일을 거쳐 원자적으로 교체하고, 백업은 남긴다
bool restore(const QString& original);

}  // namespace onpdf::app::backup
