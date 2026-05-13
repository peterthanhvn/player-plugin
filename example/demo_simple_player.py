"""
Simple Player Demo — PySide6 + player.dll (ctypes)

Usage:
    python demo_simple_player.py

Pipeline:
    player.dll (C)               Python (PySide6)
    ┌──────────────────┐        ┌──────────────────────────┐
    │ Decode Thread     │  ───► │ frame_ready signal        │
    │ sws_scale → RGB  │        │ → store _latest_frame     │
    │ (widget-scaled)  │        │ → QTimer render() → paint │
    └──────────────────┘        └──────────────────────────┘
"""

import ctypes
import os
import sys
from ctypes import (
    POINTER,
    c_char_p,
    c_double,
    c_int,
    c_void_p,
)

from PySide6.QtCore import Qt, Signal, QTimer
from PySide6.QtGui import QImage, QPainter, QPixmap
from PySide6.QtWidgets import (
    QApplication,
    QHBoxLayout,
    QLabel,
    QLineEdit,
    QMainWindow,
    QPushButton,
    QVBoxLayout,
    QWidget,
)

# ============================================================================
# LOAD player.dll via ctypes
# ============================================================================

SCRIPT_DIR = os.path.dirname(os.path.abspath(__file__))
DLL_DIR = os.path.normpath(os.path.join(SCRIPT_DIR, "..", "build"))

dll_dirs = [DLL_DIR]

ffmpeg_bin = os.environ.get("FFMPEG_BIN") or r"C:\ffmpeg\bin"
if os.path.isdir(ffmpeg_bin):
    dll_dirs.append(ffmpeg_bin)

mingw_candidates = [
    os.environ.get("MINGW_BIN"),
    r"C:\Qt\Tools\mingw1310_64\bin",
    r"C:\Qt\Tools\mingw1120_64\bin",
]
for p in mingw_candidates:
    if p and os.path.isdir(p):
        dll_dirs.append(p)
        break

for d in dll_dirs:
    if os.path.isdir(d):
        os.add_dll_directory(d)
        print(f"DLL dir: {d}")

dll_path = None
for name in ["libplayer.dll", "player.dll"]:
    candidate = os.path.join(DLL_DIR, name)
    if os.path.exists(candidate):
        dll_path = candidate
        break

if not dll_path:
    print(f"ERROR: player DLL not found in {DLL_DIR}")
    print("Build the library first: cmake --build build")
    sys.exit(1)

print(f"Loading: {dll_path}")
lib = ctypes.CDLL(dll_path, winmode=0)

lib.player_create.restype = c_void_p
lib.player_create.argtypes = []
lib.player_destroy.restype = None
lib.player_destroy.argtypes = [c_void_p]
lib.player_open.restype = c_int
lib.player_open.argtypes = [c_void_p, c_char_p, c_char_p, c_int]
lib.player_close.restype = None
lib.player_close.argtypes = [c_void_p]
lib.player_get_frame.restype = c_int
lib.player_get_frame.argtypes = [
    c_void_p,
    ctypes.c_char_p,
    c_int,
    POINTER(c_int),
    POINTER(c_int),
]
lib.player_get_frame_size.restype = c_int
lib.player_get_frame_size.argtypes = [c_void_p]
lib.player_get_width.restype = c_int
lib.player_get_width.argtypes = [c_void_p]
lib.player_get_height.restype = c_int
lib.player_get_height.argtypes = [c_void_p]
lib.player_get_fps.restype = c_double
lib.player_get_fps.argtypes = [c_void_p]
lib.player_is_running.restype = c_int
lib.player_is_running.argtypes = [c_void_p]
lib.player_set_display_size.restype = None
lib.player_set_display_size.argtypes = [c_void_p, c_int, c_int]
lib.player_get_src_width.restype = c_int
lib.player_get_src_width.argtypes = [c_void_p]
lib.player_get_src_height.restype = c_int
lib.player_get_src_height.argtypes = [c_void_p]

FRAME_CALLBACK = ctypes.CFUNCTYPE(None, c_void_p, POINTER(ctypes.c_ubyte), c_int, c_int, c_int)

lib.player_set_frame_callback.restype = None
lib.player_set_frame_callback.argtypes = [c_void_p, FRAME_CALLBACK, c_void_p]


# ============================================================================
# VIDEO WIDGET — draws a pre-built pixmap, no per-paint work
# ============================================================================

class VideoWidget(QWidget):
    def __init__(self, parent=None):
        super().__init__(parent)
        self._pixmap = QPixmap()
        self.setMinimumSize(320, 240)
        self.setStyleSheet("background-color: #000;")

    def set_frame(self, pixmap: QPixmap):
        self._pixmap = pixmap
        self.update()

    def paintEvent(self, event):
        if self._pixmap.isNull():
            return
        painter = QPainter(self)
        x = (self.width() - self._pixmap.width()) // 2
        y = (self.height() - self._pixmap.height()) // 2
        painter.drawPixmap(x, y, self._pixmap)


# ============================================================================
# MAIN WINDOW
# ============================================================================

class MainWindow(QMainWindow):
    frame_ready = Signal(bytes, int, int)

    def __init__(self):
        super().__init__()
        self.setWindowTitle("Simple Player Demo")
        self.resize(900, 600)

        self._player = lib.player_create()
        self._playing = False
        self._frame_pending = False
        self._frame_count = 0
        self._latest_frame = None   # (raw_bytes, w, h) — set by signal, read by render()

        central = QWidget()
        self.setCentralWidget(central)
        layout = QVBoxLayout(central)
        layout.setContentsMargins(8, 8, 8, 8)

        toolbar = QHBoxLayout()
        self.url_input = QLineEdit()
        self.url_input.setPlaceholderText("Enter RTSP/RTMP/file URL...")
        toolbar.addWidget(self.url_input, stretch=1)

        toolbar.addWidget(QLabel("ID:"))
        self.id_input = QLineEdit()
        self.id_input.setFixedWidth(50)
        self.id_input.setText("2")
        toolbar.addWidget(self.id_input)

        toolbar.addWidget(QLabel("Index:"))
        self.index_input = QLineEdit()
        self.index_input.setFixedWidth(50)
        self.index_input.setText("0")
        toolbar.addWidget(self.index_input)

        self.btn_play = QPushButton("▶ Play")
        self.btn_play.clicked.connect(self.toggle_play)
        toolbar.addWidget(self.btn_play)

        layout.addLayout(toolbar)

        self.video_widget = VideoWidget()
        layout.addWidget(self.video_widget, stretch=1)

        self.info_label = QLabel("Ready")
        self.info_label.setStyleSheet("color: #888; font-size: 12px;")
        layout.addWidget(self.info_label)

        self.frame_ready.connect(self._store_frame)

        self._callback = FRAME_CALLBACK(self._c_callback)
        lib.player_set_frame_callback(self._player, self._callback, None)

        # 30 fps render timer
        self._render_timer = QTimer(self)
        self._render_timer.setInterval(33)
        self._render_timer.timeout.connect(self._render)
        self._render_timer.start()

    # ------------------------------------------------------------------
    # C callback → signal → store
    # ------------------------------------------------------------------

    def _c_callback(self, user_data, data, size, w, h):
        """Called from C decode thread. Drop if GUI hasn't consumed last."""
        if self._frame_pending:
            return
        self._frame_pending = True
        try:
            self.frame_ready.emit(ctypes.string_at(data, size), w, h)
        except Exception as e:
            self._frame_pending = False
            print(f"Callback error: {e}")

    def _store_frame(self, raw: bytes, w: int, h: int):
        """Queued signal handler — runs in GUI thread. Just cache the frame."""
        self._frame_pending = False
        self._latest_frame = (raw, w, h)

        self._frame_count += 1
        if self._frame_count % 30 == 0:
            fps = lib.player_get_fps(self._player)
            src_w = lib.player_get_src_width(self._player)
            src_h = lib.player_get_src_height(self._player)
            self.info_label.setText(
                f"Playing: {src_w}x{src_h} @ {fps:.1f} fps | frames: {self._frame_count}"
            )

        if not lib.player_is_running(self._player) and self._playing:
            self._stop()
            self.info_label.setText("Stream ended")

    # ------------------------------------------------------------------
    # Timer-driven render
    # ------------------------------------------------------------------

    def _render(self):
        """Convert cached frame → QPixmap and push to VideoWidget."""
        frame = self._latest_frame
        if frame is None:
            return
        self._latest_frame = None

        raw, w, h = frame
        if w <= 0 or h <= 0:
            return

        # C already scaled to video_widget size — wrap bytes directly.
        img = QImage(raw, w, h, w * 3, QImage.Format.Format_RGB888)
        self.video_widget.set_frame(QPixmap.fromImage(img))

    # ------------------------------------------------------------------
    # Resize — keep C output in sync with widget size
    # ------------------------------------------------------------------

    def resizeEvent(self, event):
        super().resizeEvent(event)
        vw = self.video_widget
        if self._playing and vw.width() > 0 and vw.height() > 0:
            lib.player_set_display_size(self._player, vw.width(), vw.height())

    # ------------------------------------------------------------------
    # Playback control
    # ------------------------------------------------------------------

    def toggle_play(self):
        if self._playing:
            self._stop()
        else:
            self._start()

    def _start(self):
        url = self.url_input.text().strip()
        client_id = self.id_input.text().strip()
        try:
            index = int(self.index_input.text().strip())
        except ValueError:
            index = 0

        if not url:
            return

        # Pre-apply display size before open so C scales from the first frame.
        vw = self.video_widget
        if vw.width() > 0 and vw.height() > 0:
            lib.player_set_display_size(self._player, vw.width(), vw.height())

        self.info_label.setText(f"Opening: {url}")
        ret = lib.player_open(
            self._player,
            url.encode("utf-8"),
            client_id.encode("utf-8"),
            index,
        )
        if ret < 0:
            self.info_label.setText(f"Failed to open (error {ret})")
            return

        w = lib.player_get_width(self._player)
        h = lib.player_get_height(self._player)
        fps = lib.player_get_fps(self._player)

        self.info_label.setText(f"Playing: {w}x{h} @ {fps:.1f} fps")
        self._playing = True
        self._frame_count = 0
        self._latest_frame = None
        self.btn_play.setText("⏹ Stop")

    def _stop(self):
        lib.player_close(self._player)
        self._playing = False
        self._frame_pending = False
        self._latest_frame = None
        self.btn_play.setText("▶ Play")
        self.video_widget.set_frame(QPixmap())
        self.info_label.setText("Stopped")

    def closeEvent(self, event):
        self._render_timer.stop()
        self._stop()
        lib.player_destroy(self._player)
        self._player = None
        event.accept()


# ============================================================================
# MAIN
# ============================================================================

if __name__ == "__main__":
    app = QApplication(sys.argv)
    app.setStyle("Fusion")

    window = MainWindow()
    window.show()

    sys.exit(app.exec())
