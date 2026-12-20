#pragma once

// 앱 테스트 공용: Qt Test 모듈 없이 마우스·키 이벤트를 보낸다 (#323·#326). 이벤트 루프 대기는
// dialog_helpers.h.

#include <QApplication>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QPointF>
#include <QWidget>

namespace onpdf::test {

// Qt Test 모듈 없이: 위젯 가운데를 왼쪽 단추로 누르고 뗀다 / 키를 보낸다
inline void click(QWidget* w) {
  const QPointF pos(w->width() / 2.0, w->height() / 2.0);
  const QPointF global = w->mapToGlobal(pos);
  QMouseEvent press(QEvent::MouseButtonPress, pos, global, Qt::LeftButton, Qt::LeftButton,
                    Qt::NoModifier);
  QApplication::sendEvent(w, &press);
  QMouseEvent release(QEvent::MouseButtonRelease, pos, global, Qt::LeftButton, Qt::NoButton,
                      Qt::NoModifier);
  QApplication::sendEvent(w, &release);
}
inline void key(QWidget* w, QEvent::Type type, Qt::Key k,
                Qt::KeyboardModifiers mods = Qt::NoModifier) {
  QKeyEvent ev(type, k, mods);
  QApplication::sendEvent(w, &ev);
}
inline void key_click(QWidget* w, Qt::Key k) {
  key(w, QEvent::KeyPress, k);
  key(w, QEvent::KeyRelease, k);
}

}  // namespace onpdf::test
