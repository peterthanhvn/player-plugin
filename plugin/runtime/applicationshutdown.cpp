#include "runtime/applicationshutdown.h"
#include "runtime/playermanager.h"
#include <QCoreApplication>
#include <QGuiApplication>
#include <QThread>
#include <QEvent>

ApplicationShutdown *ApplicationShutdown::instance() {
  static auto *coordinator=new ApplicationShutdown;
  return coordinator;
}
ApplicationShutdown::ApplicationShutdown() {
  Q_ASSERT(qApp && QThread::currentThread()==qApp->thread());
  connect(PlayerManager::instance(), &PlayerManager::shutdownFinished, this, [this] {
    if(m_quitRequested)QCoreApplication::quit();
  });
}
void ApplicationShutdown::requestQuit() {
  m_quitRequested=true;
  auto *manager=PlayerManager::instance();
  if(manager->shutdownComplete())QCoreApplication::quit();
  else manager->beginShutdown();
}
void ApplicationShutdown::installQuitHandler() {
  if(m_installed)return;
  m_installed=true;
  qApp->installEventFilter(this);

}
bool ApplicationShutdown::eventFilter(QObject *watched,QEvent *event) {
  if(watched==qApp && event->type()==QEvent::Quit &&
     !PlayerManager::instance()->shutdownComplete()) {
    requestQuit();
    return true;
  }
  return QObject::eventFilter(watched,event);
}
