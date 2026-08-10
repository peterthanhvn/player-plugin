"""
Demo multi-camera: TreeView bên trái, lưới QML bên phải, kéo thả giữa hai bên.

    python app/main.py

Sửa danh sách camera trong app/cameras.json.
"""

from __future__ import annotations

import json
import sys

from PySide6.QtCore import Qt, QUrl
from PySide6.QtGui import QAction
from PySide6.QtQuickWidgets import QQuickWidget
from PySide6.QtWidgets import (
    QApplication,
    QMainWindow,
    QMessageBox,
    QSplitter,
    QToolBar,
)

from bridge import GridBridge
from camera_tree import CAMERA_MIME, CameraTree, load_cameras
from qmlsupport import QML_IMPORT_DIR, ROOT, bootstrap

QML_FILE = ROOT / "app" / "qml" / "Grid.qml"
CAMERAS_FILE = ROOT / "app" / "cameras.json"


class GridView(QQuickWidget):
    """QQuickWidget nhận drop và chuyển tiếp sang QML.

    Xử lý drop ở phía Python thay vì dùng DropArea của QML: việc QQuickWidget
    chuyển tiếp sự kiện kéo thả vào scene không ổn định qua các bản Qt, còn cách
    này chỉ vài chục dòng và chắc chắn chạy.
    """

    def __init__(self, bridge: GridBridge, parent=None):
        super().__init__(parent)
        self._bridge = bridge
        self.setAcceptDrops(True)

    def _highlight(self, on: bool) -> None:
        root = self.rootObject()
        if root:
            root.setProperty("dragHighlight", on)

    def dragEnterEvent(self, event):
        if event.mimeData().hasFormat(CAMERA_MIME):
            event.acceptProposedAction()
            self._highlight(True)
        else:
            event.ignore()

    def dragMoveEvent(self, event):
        if event.mimeData().hasFormat(CAMERA_MIME):
            event.acceptProposedAction()

    def dragLeaveEvent(self, event):
        self._highlight(False)
        super().dragLeaveEvent(event)

    def dropEvent(self, event):
        self._highlight(False)
        if not event.mimeData().hasFormat(CAMERA_MIME):
            event.ignore()
            return

        raw = bytes(event.mimeData().data(CAMERA_MIME)).decode("utf-8")
        try:
            cams = json.loads(raw)
        except json.JSONDecodeError:
            event.ignore()
            return

        payload = [{"name": c["name"], "sourceConfig": c["sourceConfig"],
                    "hardwareDecode": bool(c.get("hardwareDecode", False)),
                    "performanceLog": bool(c.get("performanceLog", False))}
                   for c in cams if c.get("sourceConfig", {}).get("url")]
        if payload:
            self._bridge.camerasDropped.emit(payload)
        event.acceptProposedAction()


class MainWindow(QMainWindow):
    def __init__(self, cameras: list[dict]):
        super().__init__()
        self.setWindowTitle("Multi-Camera Demo")
        self.resize(1280, 760)

        self.bridge = GridBridge()

        self.tree = CameraTree(cameras)
        self.tree.setMinimumWidth(200)
        self.tree.itemDoubleClicked.connect(self._on_tree_double_click)

        self.view = GridView(self.bridge)
        # setContextProperty phải chạy TRƯỚC setSource, vì Grid.qml tham chiếu
        # `bridge` ngay lúc dựng cây đối tượng.
        self.view.rootContext().setContextProperty("bridge", self.bridge)
        self.view.engine().addImportPath(str(QML_IMPORT_DIR))
        self.view.setResizeMode(QQuickWidget.ResizeMode.SizeRootObjectToView)
        self.view.setSource(QUrl.fromLocalFile(str(QML_FILE)))

        if self.view.status() == QQuickWidget.Status.Error:
            msg = "\n".join(e.toString() for e in self.view.errors())
            print(msg, file=sys.stderr)
            QMessageBox.critical(self, "Lỗi QML", msg)

        splitter = QSplitter(Qt.Orientation.Horizontal)
        splitter.addWidget(self.tree)
        splitter.addWidget(self.view)
        splitter.setStretchFactor(1, 1)
        splitter.setSizes([240, 1040])
        self.setCentralWidget(splitter)

        self._build_toolbar()

    def _build_toolbar(self) -> None:
        bar = QToolBar()
        bar.setMovable(False)
        self.addToolBar(bar)

        add = QAction("Thêm đã chọn", self)
        add.triggered.connect(self._add_selected)
        bar.addAction(add)

        clear = QAction("Xoá hết", self)
        clear.triggered.connect(self.bridge.clearRequested.emit)
        bar.addAction(clear)

    def _add_selected(self) -> None:
        cams = self.tree.selected_cameras()
        if cams:
            self.bridge.camerasDropped.emit(
                [{"name": c["name"], "sourceConfig": c["sourceConfig"],
                  "hardwareDecode": bool(c.get("hardwareDecode", False)),
                  "performanceLog": bool(c.get("performanceLog", False))}
                 for c in cams])

    def _on_tree_double_click(self, item, _column) -> None:
        cam = item.data(0, Qt.ItemDataRole.UserRole)
        if cam:
            self.bridge.camerasDropped.emit([{
                "name": cam["name"], "sourceConfig": cam["sourceConfig"],
                "hardwareDecode": bool(cam.get("hardwareDecode", False)),
                "performanceLog": bool(cam.get("performanceLog", False)),
            }])


def main() -> int:
    bootstrap()
    app = QApplication(sys.argv[:1])

    cameras = load_cameras(CAMERAS_FILE)
    if not cameras:
        print(f"khong co camera nao trong {CAMERAS_FILE}", file=sys.stderr)

    win = MainWindow(cameras)
    win.show()
    return app.exec()


if __name__ == "__main__":
    sys.exit(main())
