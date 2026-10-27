#pragma once

// Process-wide native init (player_global_init) as early as the plugin can
// run it, so the core picks Qt's render GPU (QT_D3D_ADAPTER_INDEX) before any
// QRhi exists. Qt reads that variable in QRhiD3D11::create, i.e. when the
// first QQuickWindow / QQuickWidget initialises, not at QApplication time.
//
// Triggers, all on the GUI thread, first one wins (core init is once-only):
//  - plugin loaded before QCoreApplication: a pre-routine runs it from the
//    QCoreApplication constructor;
//  - plugin loaded after it: the load (DllMain, loader lock held) only posts
//    a queued call; hosts that load the DLL themselves (the Python SDK's
//    prepare()) call player_plugin_process_startup() right after loading.
namespace ProcessStartup {
// Returns player_global_init()'s result (0 when already initialised).
int run();
}
