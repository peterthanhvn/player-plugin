"""Integration: actual installed DLL, PySide, QML and five decoding Players.
Usage: python test_qml_shutdown.py <sdk-root> <h264-file> [close-after-ms] [request|auto] [widgets]
"""
import faulthandler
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
    from player_plugin._native import bind
    from player_plugin import logging as player_logging
    widgets = "widgets" in sys.argv
    if widgets:
        from PySide6.QtWidgets import QApplication, QMainWindow, QWidget
        from PySide6.QtQuickWidgets import QQuickWidget
        from PySide6.QtQml import QQmlComponent
        app=QApplication([])
    else:
        app=QGuiApplication([])
    if "auto" not in sys.argv:
        install_shutdown_handler()
    player_logging.set_console_enabled(True)
    if widgets:
        class MainWindow(QMainWindow):
            def closeEvent(self, event):
                event.accept()
                QTimer.singleShot(0, app.quit)
        window = MainWindow()
        view = QQuickWidget(window)
        window.setCentralWidget(view)
        engine = view.engine()
        other_window = QWidget()
        other_window.show()
    else:
        engine=QQmlApplicationEngine()
    configure_engine(engine)
    engine.rootContext().setContextProperty("fixturePath",str(Path(sys.argv[2]).resolve()).replace("\\","/"))
    qml=b"""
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
    """
    if widgets:
        qml=qml.replace(b"Window {", b"Item {")
        component=QQmlComponent(engine)
        component.setData(qml, QUrl("file:///shutdown-test.qml"))
        root=component.create()
        assert root is not None, component.errors()
        view.setContent(QUrl("file:///shutdown-test.qml"), component, root)
        window.resize(320, 240)
        window.show()
    else:
        engine.loadData(qml,QUrl("file:///shutdown-test.qml"))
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
    status=bind("player_plugin_shutdown_state")
    assert rc==0 and status()==3, (rc,status())

    print(f"QML shutdown PASS close-to-exit={elapsed:.3f}s",flush=True)


if __name__ == "__main__":
    main()
