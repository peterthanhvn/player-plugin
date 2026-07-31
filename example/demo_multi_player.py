"""
Multi-Player Grid Demo — PySide6 + player.dll (ctypes)

Usage:
    python demo_multi_player.py

Features:
    - Multi-grid display (1x1 … 10x10)
    - Direct RTSP/media open via FFmpeg (avformat_open_input)
    - C-side frame scaling: sws_scale outputs widget-sized RGB directly
    - Timer-based rendering at 30 fps (decoupled from decode rate)
    - Frame-drop flag prevents signal queue buildup under load
"""

import ctypes
import math
import os
import sys
import threading
from ctypes import (
    POINTER,
    c_char_p,
    c_double,
    c_int,
    c_void_p,
)

from PySide6.QtCore import Qt, Signal, QTimer
from PySide6.QtGui import QImage, QPainter, QPixmap, QColor, QFont
from PySide6.QtWidgets import (
    QApplication,
    QHBoxLayout,
    QLabel,
    QMainWindow,
    QPushButton,
    QVBoxLayout,
    QWidget,
    QGridLayout,
    QFrame,
)

# ============================================================================
# STREAM LIST — edit this list to control which streams are shown.
# The grid size is derived automatically from the number of URLs
# (e.g. 9 URLs -> 3x3, 5 URLs -> 3x3 with 4 empty cells).
# ============================================================================

URLS = [
    "rtsp://admin:abcd1234@14.241.65.40:554/cam/realmonitor?channel=1&subtype=0&unicast=true&proto=Onvif",
    # "rtsp://admin:abcd1234@14.241.65.91:554/cam/realmonitor?channel=1&subtype=0",
    # "rtsp://admin:abcd1234@14.241.58.106:554/cam/realmonitor?channel=1&subtype=0&unicast=true&proto=Onvif",
    # "rtsp://admin:abcd1234@14.241.65.47:554/cam/realmonitor?channel=1&subtype=0",
    # "rtsp://admin:abcd1234@14.241.33.151:554/cam/realmonitor?channel=1&subtype=0&unicast=true&proto=Onvif",
    # "rtsp://admin:abcd1234@14.241.65.179:554/cam/realmonitor?channel=1&subtype=0",
    # "rtsp://admin:abcd1234@14.241.1.68:554/cam/realmonitor?channel=1&subtype=0&unicast=true&proto=Onvif", 
    # "rtsp://admin:abcd1234@14.241.65.33:554/cam/realmonitor?channel=1&subtype=0", 
    # "rtsp://admin:abcd1234@14.241.86.25:554/cam/realmonitor?channel=1&subtype=0&unicast=true&proto=Onvif", 
    # "rtsp://admin:abcd1234@14.241.58.210:554/cam/realmonitor?channel=1&subtype=0&unicast=true&proto=Onvif", 
    # "rtsp://admin:abcd1234@14.241.37.178:554/cam/realmonitor?channel=1&subtype=0&unicast=true&proto=Onvif", 
    # "rtsp://admin:abcd1234@14.241.58.211:554/cam/realmonitor?channel=1&subtype=0&unicast=true&proto=Onvif", 
    # "rtsp://admin:abcd1234@14.241.58.97:554/cam/realmonitor?channel=1&subtype=0&unicast=true&proto=Onvif", 
    # "rtsp://admin:abcd1234@14.241.1.61:554/cam/realmonitor?channel=1&subtype=0", 
    # "rtsp://admin:abcd1234@14.241.58.22:554/cam/realmonitor?channel=1&subtype=0", 
    # "rtsp://admin:abcd1234@14.241.37.117:554/cam/realmonitor?channel=1&subtype=0&unicast=true&proto=Onvif", 
    # "rtsp://admin:abcd1234@14.241.58.220:554/cam/realmonitor?channel=1&subtype=0&unicast=true&proto=Onvif", 
    # "rtsp://admin:abcd1234@14.241.119.111:554/cam/realmonitor?channel=1&subtype=0", 
    # "rtsp://admin:abcd1234@14.241.33.78:554/cam/realmonitor?channel=1&subtype=0&unicast=true&proto=Onvif", 
    # "rtsp://admin:abcd1234@14.241.1.149:554/cam/realmonitor?channel=1&subtype=0&unicast=true&proto=Onvif", 
    # "rtsp://admingps:abcd1234@192.168.1.114:554/1/1?transmode=unicast&profile=vaom",
    # "rtsp://admin:GPSTech2024@192.168.1.114:554/1/1?transmode=unicast&profile=vaom",
    # "rtsp://admin:GPSTech2024@192.168.1.114:554/1/1?transmode=unicast&profile=vaom",
    # "rtsp://admin:GPSTech2024@192.168.1.114:554/1/1?transmode=unicast&profile=vaom",
    # "rtsp://admin:GPSTech2024@192.168.1.114:554/1/1?transmode=unicast&profile=vaom",
    # "rtsp://admin:GPSTech2024@192.168.1.114:554/1/1?transmode=unicast&profile=vaom",
    # "rtsp://localhost:8554/live/cam1",
    "rtsp://192.168.1.28:8554/live/cam1",
    "rtsp://192.168.1.28:8554/live/cam2",
    "rtsp://192.168.1.28:8554/live/cam3",
    # "rtsp://192.168.1.28:8554/live/cam1",
    # "rtsp://192.168.1.28:8554/live/cam1",
    # "rtsp://192.168.1.28:8554/live/cam1",
    # "rtsp://192.168.1.28:8554/live/cam1",
    # "rtsp://192.168.1.28:8554/live/cam1",
    # "rtsp://192.168.1.28:8554/live/cam1",
    # "rtsp://192.168.1.28:8554/live/cam1",
    # "rtsp://192.168.1.28:8554/live/cam1",
    # "rtsp://192.168.1.28:8554/live/cam1",
    # "rtsp://192.168.1.28:8554/live/cam1",
    # "rtsp://192.168.1.28:8554/live/cam1",
    # "rtsp://192.168.1.28:8554/live/cam1",
    # "rtsp://192.168.1.28:8554/live/cam1",
    # "rtsp://192.168.1.28:8554/live/cam1",
    # "rtsp://192.168.1.28:8554/live/cam1",
    # "rtsp://192.168.1.28:8554/live/cam1",
    # "rtsp://192.168.1.28:8554/live/cam1",
    # "rtsp://192.168.1.28:8554/live/cam1",
    # "rtsp://192.168.1.28:8554/live/cam1",
    # "rtsp://192.168.1.28:8554/live/cam1",
    # "rtsp://192.168.1.28:8554/live/cam1",
    # "rtsp://192.168.1.28:8554/live/cam1",
    # "rtsp://192.168.1.28:8554/live/cam1",
    # "rtsp://192.168.1.28:8554/live/cam1",
    # "rtsp://192.168.1.28:8554/live/cam1",
    # "rtsp://192.168.1.28:8554/live/cam1",
    # "rtsp://192.168.1.28:8554/live/cam1",
    # "rtsp://192.168.1.28:8554/live/cam1",
    # "rtsp://192.168.1.28:8554/live/cam1",
    # "rtsp://192.168.1.28:8554/live/cam1",
    # "rtsp://192.168.1.28:8554/live/cam1",
    # "rtsp://192.168.1.28:8554/live/cam1",
    # "rtsp://192.168.1.28:8554/live/cam1",
    # "rtsp://192.168.1.28:8554/live/cam1",
    # "rtsp://192.168.1.28:8554/live/cam1",
    # "rtsp://192.168.1.28:8554/live/cam1",
    # "rtsp://192.168.1.28:8554/live/cam1",
    # "rtsp://192.168.1.28:8554/live/cam1",
    # "rtsp://192.168.1.28:8554/live/cam1",
    # "rtsp://192.168.1.28:8554/live/cam1",
]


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

dll_path = None
for name in ["libplayer.dll", "player.dll"]:
    candidate = os.path.join(DLL_DIR, name)
    if os.path.exists(candidate):
        dll_path = candidate
        break

if not dll_path:
    print(f"ERROR: player DLL not found in {DLL_DIR}")
    sys.exit(1)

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
lib.player_get_frame.argtypes = [c_void_p, ctypes.c_char_p, c_int, POINTER(c_int), POINTER(c_int)]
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
# PLAYER WIDGET
# ============================================================================

class PlayerWidget(QFrame):
    # Carries pre-scaled frame bytes (C already scaled to widget size).
    frame_ready = Signal(bytes, int, int)

    def __init__(self, player_lib, index, url="", parent=None):
        super().__init__(parent)
        self.lib = player_lib
        self.index = index
        self.url = url
        self._player = self.lib.player_create()
        self._playing = False
        self._pixmap = QPixmap()
        self._frame_pending = False   # drop flag
        self._frame_count = 0
        self._latest_frame = None     # (raw_bytes, w, h) — updated by signal, read by render()

        self.setFrameStyle(QFrame.Shape.Panel | QFrame.Shadow.Sunken)
        self.setLineWidth(1)
        self.setStyleSheet("background-color: #000; border: 1px solid #333;")

        self.info_overlay = QLabel(f"#{index}", self)
        self.info_overlay.setStyleSheet(
            "color: #aaa; background: rgba(0,0,0,150); font-size: 10px; padding: 2px;"
        )
        self.info_overlay.setAlignment(Qt.AlignmentFlag.AlignLeft | Qt.AlignmentFlag.AlignTop)
        self.info_overlay.move(5, 5)
        self.info_overlay.adjustSize()

        self.frame_ready.connect(self._store_frame)
        self._on_frame_cb = FRAME_CALLBACK(self._c_callback)
        self.lib.player_set_frame_callback(self._player, self._on_frame_cb, None)

    # ------------------------------------------------------------------
    # C callback → signal → store (all lightweight, no QImage work here)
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
            print(f"[#{self.index}] callback error: {e}")

    def _store_frame(self, raw: bytes, w: int, h: int):
        """Queued signal handler — runs in GUI thread. Just cache the frame."""
        self._frame_pending = False
        self._latest_frame = (raw, w, h)

        self._frame_count += 1
        if self._frame_count % 30 == 0:
            fps = self.lib.player_get_fps(self._player)
            src_w = self.lib.player_get_src_width(self._player)
            src_h = self.lib.player_get_src_height(self._player)
            self.info_overlay.setText(f"#{self.index} | {src_w}x{src_h} | {fps:.1f} FPS")
            self.info_overlay.adjustSize()

    # ------------------------------------------------------------------
    # Timer-driven render — called by MainWindow at ~30 fps
    # ------------------------------------------------------------------

    def render(self):
        """Convert cached frame bytes → QPixmap and schedule a repaint."""
        frame = self._latest_frame
        if frame is None:
            return
        self._latest_frame = None

        raw, w, h = frame
        if w <= 0 or h <= 0:
            return

        # C already scaled to widget size — wrap bytes directly into QPixmap
        # (no Python-side scaling needed).
        img = QImage(raw, w, h, w * 3, QImage.Format.Format_RGB888)
        self._pixmap = QPixmap.fromImage(img)
        self.update()

    # ------------------------------------------------------------------
    # Resize — tell C to scale output to the new widget size
    # ------------------------------------------------------------------

    def resizeEvent(self, event):
        super().resizeEvent(event)
        self.info_overlay.adjustSize()
        if self._playing and self.width() > 0 and self.height() > 0:
            self.lib.player_set_display_size(self._player, self.width(), self.height())
        # _latest_frame will be rebuilt at the new size on the next decoded frame.

    # ------------------------------------------------------------------
    # Playback control
    # ------------------------------------------------------------------

    def play(self, url):
        self.stop()
        if not url:
            return False
        # Pre-apply display size so C scales from the very first frame.
        if self.width() > 0 and self.height() > 0:
            self.lib.player_set_display_size(self._player, self.width(), self.height())
        ret = self.lib.player_open(
            self._player,
            url.encode("utf-8"),
            b"",  # id  — ignored by player
            0,    # idx — ignored by player
        )
        if ret < 0:
            self.info_overlay.setText(f"#{self.index} Error: {ret}")
            self.info_overlay.adjustSize()
            return False
        self._playing = True
        self._frame_count = 0
        self._latest_frame = None
        self.info_overlay.setText(f"#{self.index} Loading...")
        self.info_overlay.adjustSize()
        return True

    def stop(self):
        if self._playing:
            self.lib.player_close(self._player)
            self._playing = False
            self._frame_pending = False
            self._latest_frame = None
            self._pixmap = QPixmap()
            self.update()
            self.info_overlay.setText(f"#{self.index} Stopped")
            self.info_overlay.adjustSize()

    # ------------------------------------------------------------------
    # Paint
    # ------------------------------------------------------------------

    def paintEvent(self, event):
        super().paintEvent(event)
        if self._pixmap.isNull():
            painter = QPainter(self)
            painter.setPen(QColor("#444"))
            painter.setFont(QFont("Arial", 10))
            painter.drawText(self.rect(), Qt.AlignmentFlag.AlignCenter, "NO SIGNAL")
            return
        painter = QPainter(self)
        x = (self.width() - self._pixmap.width()) // 2
        y = (self.height() - self._pixmap.height()) // 2
        painter.drawPixmap(x, y, self._pixmap)

    def close(self):
        self.stop()
        if self._player:
            self.lib.player_destroy(self._player)
            self._player = None
        super().close()


# ============================================================================
# MAIN WINDOW
# ============================================================================

class MainWindow(QMainWindow):
    def __init__(self, urls):
        super().__init__()
        self.setWindowTitle("Multi-Grid Player Demo")
        self.resize(1280, 720)
        self.setStyleSheet("QMainWindow { background-color: #222; }")

        self.urls = list(urls)
        self.players = []
        # Grid derived from the number of URLs: a square that fits them all.
        self.grid_cols = max(1, math.ceil(math.sqrt(len(self.urls))))
        self.grid_rows = max(1, math.ceil(len(self.urls) / self.grid_cols))

        central = QWidget()
        self.setCentralWidget(central)
        main_layout = QVBoxLayout(central)
        main_layout.setContentsMargins(5, 5, 5, 5)

        toolbar = QHBoxLayout()

        toolbar.addWidget(QLabel(
            f"{len(self.urls)} streams — grid {self.grid_rows}x{self.grid_cols}"
        ))
        toolbar.addStretch(1)

        self.btn_play_all = QPushButton("▶ Play All")
        self.btn_play_all.clicked.connect(self.play_all)
        self.btn_play_all.setStyleSheet("background-color: #2a2; color: white; font-weight: bold;")
        toolbar.addWidget(self.btn_play_all)

        self.btn_stop_all = QPushButton("⏹ Stop All")
        self.btn_stop_all.clicked.connect(self.stop_all)
        toolbar.addWidget(self.btn_stop_all)

        main_layout.addLayout(toolbar)

        self.grid_widget = QWidget()
        self.grid_layout = QGridLayout(self.grid_widget)
        self.grid_layout.setSpacing(2)
        self.grid_layout.setContentsMargins(0, 0, 0, 0)
        main_layout.addWidget(self.grid_widget, stretch=1)

        # Single shared render timer — drives all PlayerWidgets at 30 fps.
        self._render_timer = QTimer(self)
        self._render_timer.setInterval(33)  # ~30 fps
        self._render_timer.timeout.connect(self._render_all)
        self._render_timer.start()

        self.build_grid()

    def _render_all(self):
        for p in self.players:
            p.render()

    def build_grid(self):
        # One PlayerWidget per URL, laid out left-to-right, top-to-bottom.
        for i, url in enumerate(self.urls):
            p = PlayerWidget(lib, i + 1, url=url)
            self.players.append(p)
            self.grid_layout.addWidget(p, i // self.grid_cols, i % self.grid_cols)

    def play_all(self):
        threads = []
        for p in self.players:
            if not p.url:
                continue
            t = threading.Thread(target=p.play, args=(p.url,), daemon=True)
            threads.append(t)
        for t in threads:
            t.start()

    def stop_all(self):
        # player_close() joins C threads — run stops in parallel so the GUI
        # doesn't freeze waiting for each stream's network timeout.
        threads = [threading.Thread(target=p.stop, daemon=True) for p in self.players]
        for t in threads:
            t.start()
        for t in threads:
            t.join(timeout=10)

    def closeEvent(self, event):
        self._render_timer.stop()
        # Close all players in parallel (each close() joins C threads internally).
        threads = [threading.Thread(target=p.close, daemon=True) for p in self.players]
        for t in threads:
            t.start()
        for t in threads:
            t.join(timeout=10)
        event.accept()


if __name__ == "__main__":
    app = QApplication(sys.argv)
    app.setStyle("Fusion")

    palette = app.palette()
    palette.setColor(app.palette().ColorGroup.All, app.palette().ColorRole.Window, QColor("#222"))
    palette.setColor(app.palette().ColorGroup.All, app.palette().ColorRole.WindowText, Qt.GlobalColor.white)
    app.setPalette(palette)

    window = MainWindow(URLS)
    window.show()
    sys.exit(app.exec())
