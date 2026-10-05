#include "api/plugin_api.h"
#include "runtime/applicationshutdown.h"
#include "runtime/playermanager.h"
#include <QCoreApplication>
#include <QThread>

extern "C" {
Q_DECL_EXPORT int player_plugin_install_shutdown_handler() {
  if(!qApp || QThread::currentThread()!=qApp->thread())return -1;
  ApplicationShutdown::instance()->installQuitHandler();
  return 0;
}
Q_DECL_EXPORT int player_plugin_request_quit() {
  if(!qApp || QThread::currentThread()!=qApp->thread())return -1;
  ApplicationShutdown::instance()->requestQuit();
  return 0;
}
Q_DECL_EXPORT int player_plugin_begin_shutdown() {
  if(!qApp || QThread::currentThread()!=qApp->thread())return -1;
  PlayerManager::instance()->beginShutdown();
  return 0;
}
Q_DECL_EXPORT int player_plugin_shutdown_state() {
  if(!qApp || QThread::currentThread()!=qApp->thread())return -1;
  return PlayerManager::instance()->state();
}
}
