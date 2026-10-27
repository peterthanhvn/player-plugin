#include "runtime/processstartup.h"
#include <player.h>
#include <QCoreApplication>
#include <QGuiApplication>
#include <QMetaObject>
#include <QQuickWindow>
#include <QThread>
#include <QWindow>
#include <QDebug>

namespace {

// True once Qt has (or may have) created its render device: a QQuickWindow
// with a QRhi (QQuickWindow/QQuickView, and QQuickWidget's offscreen window
// after QQuickRenderControl::initialize), or a created top-level window whose
// surface is a GPU surface (a widget tree holding a QQuickWidget flushes
// through its own QRhi, made in QWidgetPrivate::create).
bool renderDeviceExists() {
  if(!qobject_cast<QGuiApplication *>(QCoreApplication::instance()))return false;
  const auto windows=QGuiApplication::allWindows();
  for(QWindow *window : windows) {
    if(auto *quick=qobject_cast<QQuickWindow *>(window); quick && quick->rhi())return true;
    if(window->handle() && window->surfaceType()!=QSurface::RasterSurface)return true;
  }
  return false;
}

void startupRoutine() { ProcessStartup::run(); }

// Not Q_COREAPP_STARTUP_FUNCTION: with an existing QCoreApplication,
// qAddPreRoutine calls the routine at once, i.e. inside DllMain under the
// loader lock, where DXGI/D3DKMT probing and LoadLibrary must not run.
void registerStartup() {
  if(!QCoreApplication::instance()) {
    qAddPreRoutine(startupRoutine);
    return;
  }
  QMetaObject::invokeMethod(QCoreApplication::instance(), startupRoutine, Qt::QueuedConnection);
}
Q_CONSTRUCTOR_FUNCTION(registerStartup)

}

namespace ProcessStartup {
int run() {
  auto *app=QCoreApplication::instance();
  if(app && QThread::currentThread()!=app->thread())return -1;
  PlayerRenderAdapterStatus status;
  if(player_render_adapter_status(&status)!=0) {
    const bool late=renderDeviceExists();
    player_render_adapter_set_in_time(late ? 0 : 1);
  }
  const int rc=player_global_init();
  if(rc<0)qWarning()<<"[render-adapter] player_global_init failed, result="<<rc;
  return rc;
}
}

extern "C" Q_DECL_EXPORT int player_plugin_process_startup() {
  return ProcessStartup::run();
}
