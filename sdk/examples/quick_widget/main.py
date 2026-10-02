from __future__ import annotations

import sys
from pathlib import Path

from PySide6.QtCore import QUrl
from PySide6.QtQuickWidgets import QQuickWidget
from PySide6.QtWidgets import QApplication

SDK_ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(SDK_ROOT / "python"))

from player_plugin import configure_engine, install_shutdown_handler


def main() -> int:
    app = QApplication(sys.argv)
    install_shutdown_handler()
    view = QQuickWidget()
    configure_engine(view.engine())
    view.setResizeMode(QQuickWidget.ResizeMode.SizeRootObjectToView)
    view.setSource(QUrl.fromLocalFile(str(Path(__file__).with_name("Main.qml"))))
    if view.status() == QQuickWidget.Status.Error:
        for error in view.errors():
            print(error.toString(), file=sys.stderr)
        return 1
    view.resize(960, 540)
    view.show()
    return app.exec()


if __name__ == "__main__":
    raise SystemExit(main())
