"""
Demo multi-camera: TreeView bên trái, lưới QML bên phải, kéo thả giữa hai bên.

    python app/main.py

Sửa danh sách camera trong app/cameras.json.
"""

from __future__ import annotations

import json
import os
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
PLAYER_PLUGIN_DIR = Path(os.environ.get("PLAYER_PLUGIN_ROOT", str(ROOT.parent / "player-plugin")))
SDK_PYTHON_DIR = PLAYER_PLUGIN_DIR / "python"
if not SDK_PYTHON_DIR.is_dir():
    raise RuntimeError(
        f"Player SDK is not installed at {PLAYER_PLUGIN_DIR}. "
        "Copy/install the complete player-plugin package next to player-sample."
    )
sys.path.insert(0, str(SDK_PYTHON_DIR))

from PySide6.QtCore import Qt, QTimer, QUrl
from PySide6.QtGui import QAction
from PySide6.QtQuickWidgets import QQuickWidget
from PySide6.QtWidgets import (
    QApplication,
    QComboBox,
    QLabel,
    QMainWindow,
    QMessageBox,
    QSplitter,
    QSlider,
    QSpinBox,
    QToolBar,
    QToolButton,
)

from bridge import GridBridge
from camera_tree import CAMERA_MIME, CameraTree, load_cameras
from player_plugin import configure_engine, prepare, render_adapter
from player_plugin import logging as player_logging
from qmlsupport import configure_diagnostics

QML_FILE = ROOT / "app" / "qml" / "Grid.qml"
CAMERAS_FILE = ROOT / "app" / "cameras.json"


def report_render_adapter() -> None:
    """Nạp plugin (prepare) ngay sau QApplication, như VMS.py, rồi in GPU mà
    core đã chọn cho Qt. Plugin tự chọn lúc nạp — app không cần gọi gì."""
    prepare()
    st = render_adapter.status()
    if st is None:
        print("render adapter: chua co trang thai", file=sys.stderr)
        return
    luid = (f"0x{st.luid[1] & 0xFFFFFFFF:08x}:0x{st.luid[0]:08x}" if st.luid else "-")
    print(f"render adapter luid={luid} index={st.dxgi_index} reason={st.reason} "
          f"in_time={'?' if st.in_time is None else int(st.in_time)} applied={int(st.applied)} "
          f"QT_D3D_ADAPTER_INDEX={os.environ.get('QT_D3D_ADAPTER_INDEX', '-')}",
          file=sys.stderr)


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
    def closeEvent(self, event):
        event.accept()
        QTimer.singleShot(0, QApplication.instance().quit)

    def __init__(self, cameras: list[dict]):
        super().__init__()
        self.setWindowTitle("Multi-Camera Demo")
        self.resize(1280, 760)

        self.bridge = GridBridge()
        self._switch_sources = [c for c in cameras if c.get("sourceConfig", {}).get("url")]
        self._switch_cursor = -1
        self._switch_timer = QTimer(self)
        self._switch_timer.timeout.connect(self._switch_to_next_source)

        self.tree = CameraTree(cameras)
        self.tree.setMinimumWidth(200)
        self.tree.itemDoubleClicked.connect(self._on_tree_double_click)

        self.view = GridView(self.bridge)
        # setContextProperty phải chạy TRƯỚC setSource, vì Grid.qml tham chiếu
        # `bridge` ngay lúc dựng cây đối tượng.
        self.view.rootContext().setContextProperty("bridge", self.bridge)
        configure_engine(self.view.engine())
        if os.environ.get("PLAYER_PLUGIN_ROOT"):
            player_logging.set_console_enabled(True)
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
        self.bridge.focusedAudioChanged.connect(self._sync_audio_controls)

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

        bar.addSeparator()

        self.audio_button = QToolButton(self)
        self.audio_button.setText("Audio off")
        self.audio_button.setCheckable(True)
        self.audio_button.setEnabled(False)
        self.audio_button.toggled.connect(
            self.bridge.setFocusedAudioActive.emit
        )
        bar.addWidget(self.audio_button)

        self.volume_slider = QSlider(Qt.Orientation.Horizontal, self)
        self.volume_slider.setRange(0, 100)
        self.volume_slider.setValue(50)
        self.volume_slider.setSingleStep(5)
        self.volume_slider.setPageStep(10)
        self.volume_slider.setFixedWidth(180)
        self.volume_slider.setEnabled(False)
        self.volume_slider.setToolTip("Volume camera đang focus")
        self.volume_slider.valueChanged.connect(
            self.bridge.setFocusedVolume.emit
        )
        bar.addWidget(self.volume_slider)

        self.audio_label = QLabel("Chưa chọn camera", self)
        self.audio_label.setMinimumWidth(180)
        bar.addWidget(self.audio_label)

        bar.addSeparator()
        bar.addWidget(QLabel("Runtime source:", self))
        self.source_combo = QComboBox(self)
        self.source_combo.setMinimumWidth(180)
        for camera in self._switch_sources:
            self.source_combo.addItem(camera["name"])
        bar.addWidget(self.source_combo)

        switch = QAction("Switch", self)
        switch.triggered.connect(self._switch_selected_source)
        switch.setEnabled(bool(self._switch_sources))
        bar.addAction(switch)

        seek_forward = QAction("Seek +30s", self)
        seek_forward.setToolTip(
            "Giữ nguyên URL/Player và kiểm tra player_open fast seek"
        )
        seek_forward.triggered.connect(
            lambda: self.bridge.seekFocusedRelative.emit(30.0)
        )
        bar.addAction(seek_forward)

        reopen_same = QAction("Same URL", self)
        reopen_same.setToolTip(
            "Kiểm tra duplicate live skip hoặc duplicate playback seek"
        )
        reopen_same.triggered.connect(self.bridge.reopenFocusedSource.emit)
        bar.addAction(reopen_same)

        self.switch_interval = QSpinBox(self)
        self.switch_interval.setRange(1, 60)
        self.switch_interval.setValue(5)
        self.switch_interval.setSuffix(" s")
        self.switch_interval.setToolTip("Khoảng thời gian tự đổi source")
        bar.addWidget(self.switch_interval)

        self.auto_switch = QToolButton(self)
        self.auto_switch.setText("Auto switch")
        self.auto_switch.setCheckable(True)
        self.auto_switch.setEnabled(bool(self._switch_sources))
        self.auto_switch.toggled.connect(self._set_auto_switch)
        bar.addWidget(self.auto_switch)

    def _emit_source_switch(self, index: int) -> None:
        if not self._switch_sources:
            return
        index %= len(self._switch_sources)
        self._switch_cursor = index
        self.source_combo.setCurrentIndex(index)
        camera = self._switch_sources[index]
        self.bridge.switchFocusedSource.emit(
            camera["name"], dict(camera["sourceConfig"])
        )

    def _switch_selected_source(self) -> None:
        self._emit_source_switch(self.source_combo.currentIndex())

    def _switch_to_next_source(self) -> None:
        self._emit_source_switch(self._switch_cursor + 1)

    def _set_auto_switch(self, enabled: bool) -> None:
        if enabled:
            self._switch_timer.start(self.switch_interval.value() * 1000)
            self._switch_to_next_source()
        else:
            self._switch_timer.stop()

    def _sync_audio_controls(
        self, has_audio: bool, active: bool, volume: int, camera_name: str
    ) -> None:
        self.audio_button.blockSignals(True)
        self.volume_slider.blockSignals(True)
        self.audio_button.setEnabled(has_audio)
        self.volume_slider.setEnabled(has_audio)
        self.audio_button.setChecked(active if has_audio else False)
        self.audio_button.setText("Audio on" if active and has_audio else "Audio off")
        self.volume_slider.setValue(volume if has_audio else 0)
        self.audio_label.setText(
            f"{camera_name} — {volume}%" if has_audio else
            (f"{camera_name} — không có audio" if camera_name else "Chưa chọn camera")
        )
        self.volume_slider.blockSignals(False)
        self.audio_button.blockSignals(False)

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
    configure_diagnostics()
    app = QApplication(sys.argv[:1])
    report_render_adapter()

    cameras = load_cameras(CAMERAS_FILE)
    if not cameras:
        print(f"khong co camera nao trong {CAMERAS_FILE}", file=sys.stderr)

    win = MainWindow(cameras)
    win.show()
    return app.exec()


if __name__ == "__main__":
    sys.exit(main())
