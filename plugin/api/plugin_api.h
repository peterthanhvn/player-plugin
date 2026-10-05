#pragma once
#include <QtCore/qglobal.h>

// Return -1 for calls outside the QApplication thread.
// Shutdown states: 0 running, 1 stopping, 2 finalizing, 3 stopped.
extern "C" {
Q_DECL_EXPORT int player_plugin_install_shutdown_handler();
Q_DECL_EXPORT int player_plugin_request_quit();
Q_DECL_EXPORT int player_plugin_begin_shutdown();
Q_DECL_EXPORT int player_plugin_shutdown_state();
}
