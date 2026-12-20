#pragma once

// 명령 팔레트의 "최근 사용" 목록 (#328). 동작의 objectName 만 다룬다 — 문서 이름·경로처럼 바뀌는
// 글은 들어오지 않는다(이름 없는 동작은 빈 id 라 무시된다).

#include <QString>
#include <QStringList>

namespace onpdf::app {

inline constexpr int kMaxRecentCommands = 8;

// id 를 맨 앞으로 (중복 제거, limit 개까지). 빈 id 면 목록을 그대로 돌려준다
[[nodiscard]] QStringList push_recent(QStringList list, const QString& id,
                                      int limit = kMaxRecentCommands);

}  // namespace onpdf::app
