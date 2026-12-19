#pragma once
#include <QAbstractSpinBox>
#include <QComboBox>
#include <QCoreApplication>
#include <QEvent>
#include <QScrollArea>
#include <QScrollBar>

// Scrolling a page must not silently change whatever combo or spin box happens
// to pass under the cursor; with this those only take the wheel once focused.
// Create it when the page is complete.
class WheelGuard : public QObject {
public:
  explicit WheelGuard(QScrollArea *page)
      : QObject(page), m_scrollBar(page->verticalScrollBar()) {
    const auto inputs = page->widget()->findChildren<QWidget *>();
    for (QWidget *w : inputs) {
      if (qobject_cast<QComboBox *>(w) || qobject_cast<QAbstractSpinBox *>(w)) {
        w->setFocusPolicy(Qt::StrongFocus);
        w->installEventFilter(this);
      }
    }
  }

  bool eventFilter(QObject *obj, QEvent *e) override {
    if (e->type() != QEvent::Wheel || static_cast<QWidget *>(obj)->hasFocus())
      return false;
    QCoreApplication::sendEvent(m_scrollBar, e);
    return true;
  }

private:
  QScrollBar *m_scrollBar;
};
