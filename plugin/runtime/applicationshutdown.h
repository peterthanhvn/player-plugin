#pragma once
#include <QObject>

class ApplicationShutdown : public QObject {
public:
  static ApplicationShutdown *instance();
  void installQuitHandler();
  void requestQuit();
protected:
  bool eventFilter(QObject *watched, QEvent *event) override;
private:
  ApplicationShutdown();
  bool m_quitRequested=false;
  bool m_installed=false;
};
