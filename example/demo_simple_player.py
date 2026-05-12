"""
Simple Player Demo — PySide6 + player.dll (ctypes)

Usage:
    python demo_simple_player.py

Pipeline:
    player.dll (C)          Python (PySide6)
    ┌──────────────┐       ┌─────────────────────┐
    │ Read Thread   │       │ QTimer (30fps)       │
    │ Decode Thread │  ───► │ player_get_frame()   │
    │ Double Buffer │       │ → QImage → QWidget   │
    └──────────────┘       └─────────────────────┘
"""

import ctypes
import os
import sys
from ctypes import (
    POINTER,
    byref,
    c_char_p,
    c_double,
    c_int,
    c_void_p,
)

from PySide6.QtCore import Qt, QTimer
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

# Resolve DLL search directories
#   - libplayer.dll lives in ../build/
#   - FFmpeg DLLs come from system install (override with FFMPEG_BIN env var)
#   - libwinpthread-1.dll comes from MinGW runtime (override with MINGW_BIN env var)
SCRIPT_DIR = os.path.dirname(os.path.abspath(__file__))
DLL_DIR = os.path.normpath(os.path.join(SCRIPT_DIR, "..", "build"))

dll_dirs = [DLL_DIR]

# FFmpeg
ffmpeg_bin = os.environ.get("FFMPEG_BIN") or r"C:\ffmpeg\bin"
if os.path.isdir(ffmpeg_bin):
    dll_dirs.append(ffmpeg_bin)

# MinGW runtime (libwinpthread-1.dll) — auto-detect Qt's MinGW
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

# Find player DLL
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

# ---- Define function signatures ----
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
    ctypes.c_char_p,  # uint8_t* out_buf (caller-owned buffer)
    c_int,            # int buf_size
    POINTER(c_int),   # int* width
    POINTER(c_int),   # int* height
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


# ============================================================================
# VIDEO WIDGET — displays frames
# ============================================================================

class VideoWidget(QWidget):
    """Simple widget that paints a QPixmap scaled to fit."""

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
        painter.setRenderHint(QPainter.RenderHint.SmoothPixmapTransform)

        # Scale to fit, keep aspect ratio
        scaled = self._pixmap.scaled(
            self.size(),
            Qt.AspectRatioMode.KeepAspectRatio,
            Qt.TransformationMode.SmoothTransformation,
        )
        x = (self.width() - scaled.width()) // 2
        y = (self.height() - scaled.height()) // 2
        painter.drawPixmap(x, y, scaled)


# ============================================================================
# MAIN WINDOW
# ============================================================================

class MainWindow(QMainWindow):
    def __init__(self):
        super().__init__()
        self.setWindowTitle("Simple Player Demo")
        self.resize(900, 600)

        # ---- Player handle ----
        self._player = lib.player_create()
        self._playing = False

        # ---- UI ----
        central = QWidget()
        self.setCentralWidget(central)
        layout = QVBoxLayout(central)
        layout.setContentsMargins(8, 8, 8, 8)

        # Toolbar
        toolbar = QHBoxLayout()
        self.url_input = QLineEdit()
        self.url_input.setPlaceholderText("Enter RTSP/RTMP/file URL...")
        self.url_input.setText(
            "rtsp://admin:abcd1234@14.241.58.106:554/cam/realmonitor?channel=1&subtype=1&unicast=true&proto=Onvif"
        )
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

        # Video display
        self.video_widget = VideoWidget()
        layout.addWidget(self.video_widget, stretch=1)

        # Info label
        self.info_label = QLabel("Ready")
        self.info_label.setStyleSheet("color: #888; font-size: 12px;")
        layout.addWidget(self.info_label)

        # ---- Frame timer ----
        self._timer = QTimer()
        self._timer.timeout.connect(self._poll_frame)
        self._frame_count = 0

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

        self.info_label.setText(f"Opening: {url}")
        ret = lib.player_open(
            self._player, 
            url.encode("utf-8"), 
            client_id.encode("utf-8"), 
            index
        )
        if ret < 0:
            self.info_label.setText(f"Failed to open (error {ret})")
            return

        w = lib.player_get_width(self._player)
        h = lib.player_get_height(self._player)
        fps = lib.player_get_fps(self._player)

        self.info_label.setText(f"Playing: {w}x{h} @ {fps:.1f} fps")
        self._playing = True
        self.btn_play.setText("⏹ Stop")
        self._frame_count = 0

        # Allocate Python-owned frame buffer (will be resized if needed)
        self._frame_buf = None
        self._frame_buf_size = 0

        # Poll at ~30fps (or match stream fps)
        interval = max(16, int(1000 / min(fps, 30)))
        self._timer.start(interval)

    def _stop(self):
        self._timer.stop()
        lib.player_close(self._player)
        self._playing = False
        self.btn_play.setText("▶ Play")
        self.video_widget.set_frame(QPixmap())
        self.info_label.setText("Stopped")
        self._frame_buf = None

    def _poll_frame(self):
        """Called by QTimer — fetch latest frame from C library."""
        # Ensure we have a buffer large enough
        needed = lib.player_get_frame_size(self._player)
        if needed <= 0:
            return
        if self._frame_buf is None or self._frame_buf_size < needed:
            self._frame_buf = ctypes.create_string_buffer(needed)
            self._frame_buf_size = needed

        width = c_int()
        height = c_int()

        ret = lib.player_get_frame(
            self._player, self._frame_buf, needed,
            byref(width), byref(height),
        )

        if ret == 1:
            # Create QImage from our Python-owned buffer (safe, no race)
            w, h = width.value, height.value
            bytes_per_line = w * 3

            img = QImage(
                self._frame_buf, w, h,
                bytes_per_line,
                QImage.Format.Format_RGB888,
            )

            self.video_widget.set_frame(QPixmap.fromImage(img))

            self._frame_count += 1
            if self._frame_count % 30 == 0:
                fps = lib.player_get_fps(self._player)
                self.info_label.setText(
                    f"Playing: {w}x{h} @ {fps:.1f} fps | frames: {self._frame_count}"
                )

        # Check if player stopped unexpectedly
        if not lib.player_is_running(self._player) and self._playing:
            self._stop()
            self.info_label.setText("Stream ended")

    def closeEvent(self, event):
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
