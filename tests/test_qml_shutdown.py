"""Integration: actual installed DLL, PySide, QML and five decoding Players.
Usage: python test_qml_shutdown.py <sdk-root> <h264-file> [close-after-ms] [request]
"""
import faulthandler
import ctypes
import sys
import time
from pathlib import Path


def main() -> None:
    if len(sys.argv) < 3:
        raise SystemExit(__doc__)
    faulthandler.dump_traceback_later(12, repeat=True)
    sdk=Path(sys.argv[1]).resolve()
    sys.path.insert(0,str(sdk/"python"))
    from PySide6.QtCore import QTimer, QUrl
    from PySide6.QtGui import QGuiApplication
    from PySide6.QtQml import QQmlApplicationEngine
    from player_plugin import configure_engine, install_shutdown_handler, request_quit
    from player_plugin import bootstrap
    app=QGuiApplication([])
    install_shutdown_handler()
    native=ctypes.CDLL(str(sdk/"qml/Player/player.dll"))
    native.player_log_set_console_enabled.argtypes=[ctypes.c_int]
    native.player_log_set_console_enabled(1)
    native.player_set_log_level.argtypes=[ctypes.c_int]
    native.player_set_log_level(32)
    engine=QQmlApplicationEngine()
    configure_engine(engine)
    engine.rootContext().setContextProperty("fixturePath",str(Path(sys.argv[2]).resolve()).replace("\\","/"))
    engine.loadData(b"""
    import QtQuick
    import QtQuick.Window
    import Player 1.0
    Window {
        visible: true
        width: 320; height: 240
        Repeater {
            model: 5
            VideoItem {
                width: 64; height: 64; x: index * 64
                sourceConfig: ({url: fixturePath, decodeMode: "AUTO", softwareCodecThreadCount: 1})
            }
        }
    }
    """,QUrl("file:///shutdown-test.qml"))
    assert engine.rootObjects(), "QML load failed"
    window=engine.rootObjects()[0]
    closed_at=[0.0]
    def close():
        closed_at[0]=time.monotonic()
        if len(sys.argv)>4 and sys.argv[4]=='request':
            request_quit()
        else:
            window.close()
    QTimer.singleShot(int(sys.argv[3]) if len(sys.argv)>3 else 6500,close)
    QTimer.singleShot(20000,lambda:app.exit(2))
    rc=app.exec()
    faulthandler.cancel_dump_traceback_later()
    elapsed=time.monotonic()-closed_at[0] if closed_at[0] else -1
    status=bootstrap._PLUGIN_HANDLE.player_plugin_shutdown_state
    status.argtypes=[];status.restype=ctypes.c_int
    assert rc==0 and status()==3, (rc,status())

    print(f"QML shutdown PASS close-to-exit={elapsed:.3f}s",flush=True)


if __name__ == "__main__":
    main()
