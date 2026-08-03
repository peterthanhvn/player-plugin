"""
Harness tối giản: nạp plugin QML C++ vào tiến trình PySide6.

Mục đích của Task 1 là trả lời đúng một câu hỏi: plugin build bằng Qt SDK 6.7.3
có nạp được vào tiến trình dùng Qt của PySide6 6.7.3 không?

Chỉ được nạp Qt DLL CỦA PySide6. Không bao giờ thêm C:/Qt vào PATH — hai bộ
Qt6Core.dll trong một tiến trình sẽ crash dù cùng version.

Usage:
    python app/harness.py                      # mở cửa sổ
    python app/harness.py --shot out.png       # chụp rồi thoát (dùng để kiểm chứng)
"""

import argparse
import ctypes
import os
import sys
import time
from pathlib import Path

from PySide6.QtCore import QtMsgType, QTimer, QUrl, qInstallMessageHandler
from PySide6.QtQuickWidgets import QQuickWidget
from PySide6.QtWidgets import QApplication, QMainWindow

_MSG_PREFIX = {
    QtMsgType.QtDebugMsg:    "qt.debug",
    QtMsgType.QtInfoMsg:     "qt.info",
    QtMsgType.QtWarningMsg:  "qt.warning",
    QtMsgType.QtCriticalMsg: "qt.critical",
    QtMsgType.QtFatalMsg:    "qt.fatal",
}


def _qt_message_handler(mode, ctx, message):
    """In thông điệp của Qt ra stderr của Python.

    Trên Windows, handler mặc định của Qt đẩy sang OutputDebugString khi không
    nhận ra console — nên chạy từ terminal thì MỌI cảnh báo của Qt biến mất
    không dấu vết. Riêng với scene graph, mất cảnh báo nghĩa là một shader hỏng
    chỉ hiện ra dưới dạng khung hình trống, không manh mối.
    """
    print(f"[{_MSG_PREFIX.get(mode, 'qt')}] {message}", file=sys.stderr)

ROOT = Path(__file__).resolve().parent.parent
QML_IMPORT_DIR = ROOT / "build" / "qml"
QML_FILE = Path(__file__).resolve().parent / "qml" / "Harness.qml"

# player.dll và FFmpeg cần tìm được; Qt thì lấy từ PySide6 (đã nạp sẵn).
_FFMPEG_BIN = Path(os.environ.get("FFMPEG_BIN", r"C:\ffmpeg\bin"))

for _d in (ROOT / "build" / "Release", ROOT / "build" / "qml" / "Player", _FFMPEG_BIN):
    if _d.is_dir():
        os.add_dll_directory(str(_d))

def _preload_plugin() -> None:
    """Nạp sẵn plugin QML bằng ctypes trước khi QML engine chạm tới.

    Cần thiết vì hai cơ chế đá nhau, và không thể sửa từ phía nào khác:

    - Từ Python 3.8, trình thông dịch gọi SetDefaultDllDirectories, loại PATH
      khỏi thứ tự tìm DLL của toàn tiến trình. Đặt PATH không còn tác dụng.
    - Qt nạp plugin QML bằng LOAD_WITH_ALTERED_SEARCH_PATH, cơ chế lại không tra
      danh sách thư mục mà os.add_dll_directory đăng ký.

    Nghĩa là dưới Python, Qt không có cách nào thấy được phụ thuộc bắc cầu của
    plugin, và chỉ báo "The specified module could not be found" mà không cho
    biết thiếu gì. ctypes thì dùng LOAD_LIBRARY_SEARCH_DEFAULT_DIRS nên tôn
    trọng os.add_dll_directory. Nạp trước bằng ctypes xong, Qt chỉ việc dùng lại
    module đã có sẵn trong tiến trình — Windows phân giải theo tên.
    """
    dll = ROOT / "build" / "qml" / "Player" / "playerqml.dll"
    if not dll.exists():
        return
    try:
        ctypes.WinDLL(str(dll))
    except OSError as exc:
        print(f"preload {dll.name} failed: {exc}", file=sys.stderr)


def _start_measuring(app, seconds: int, stream_count: int) -> None:
    """Đo CPU/RAM của tiến trình trong một cửa sổ thời gian.

    Dùng hiệu của cpu_times() trên cả cửa sổ chứ không lấy mẫu cpu_percent định
    kỳ: khi máy bận, timer của Qt giật mạnh, hai lời gọi liên tiếp cách nhau gần
    như bằng 0 và cpu_percent trả về 0 — cho ra trung vị 0% bên cạnh đỉnh 600%,
    một kết quả vô nghĩa.

    Bỏ 2 giây đầu vì lúc đó tiến trình còn đang mở stream và dựng pipeline.
    """
    import psutil

    proc = psutil.Process()
    ncpu = psutil.cpu_count()
    state = {}

    def begin():
        t = proc.cpu_times()
        state["cpu"] = t.user + t.system
        state["wall"] = time.monotonic()

    def finish():
        t = proc.cpu_times()
        cpu_s = (t.user + t.system) - state["cpu"]
        wall_s = time.monotonic() - state["wall"]
        rss = proc.memory_info().rss / 2**20

        cores = cpu_s / wall_s if wall_s > 0 else 0.0
        print(f"streams={stream_count}  do trong {wall_s:.1f}s  ({ncpu} core)")
        print(f"  CPU  {cores:5.2f} core  ({cores / ncpu * 100:4.1f}% toan may)"
              f"  = {cores / stream_count:5.2f} core/stream")
        print(f"  RAM  {rss:6.1f} MB  = {rss / stream_count:5.1f} MB/stream")
        app.exit(0)

    QTimer.singleShot(2000, begin)
    QTimer.singleShot(2000 + seconds * 1000, finish)


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("urls", nargs="*", default=[],
                        help="một hoặc nhiều file / rtsp url")
    parser.add_argument("--shot", metavar="PNG",
                        help="chụp cửa sổ ra file PNG rồi thoát")
    parser.add_argument("--shot-delay", type=int, default=1500,
                        help="đợi bao nhiêu ms trước khi chụp")
    parser.add_argument("--measure", type=int, metavar="GIAY",
                        help="lấy mẫu CPU/RAM trong N giây rồi in tổng kết và thoát")
    parser.add_argument("--max-fps", type=int, default=20,
                        help="trần nhịp render mỗi cell")
    args = parser.parse_args()

    qInstallMessageHandler(_qt_message_handler)
    _preload_plugin()

    app = QApplication(sys.argv[:1])

    win = QMainWindow()
    win.setWindowTitle("VideoItem harness")
    win.resize(960, 540)

    view = QQuickWidget()
    view.engine().addImportPath(str(QML_IMPORT_DIR))
    view.setResizeMode(QQuickWidget.ResizeMode.SizeRootObjectToView)
    qml_file = QML_FILE.parent / ("Grid.qml" if len(args.urls) > 1 else "Harness.qml")
    view.setSource(QUrl.fromLocalFile(str(qml_file)))

    if view.status() == QQuickWidget.Status.Error:
        for err in view.errors():
            print(f"QML error: {err.toString()}", file=sys.stderr)
        return 1

    root = view.rootObject()
    if len(args.urls) > 1:
        root.setProperty("maxRenderFps", args.max_fps)
        root.setProperty("urls", args.urls)
    elif args.urls:
        root.setProperty("source", args.urls[0])

    win.setCentralWidget(view)
    win.show()

    if args.shot:
        # grabFramebuffer() trả về đúng những gì scene graph đã vẽ, nên ảnh này
        # là bằng chứng khách quan rằng plugin C++ render được — không phải
        # "trông có vẻ chạy".
        def shoot():
            img = view.grabFramebuffer()
            ok = img.save(args.shot)
            print(f"{'wrote' if ok else 'FAILED to write'} {args.shot} "
                  f"({img.width()}x{img.height()})")
            app.exit(0 if ok else 1)

        QTimer.singleShot(args.shot_delay, shoot)

    if args.measure:
        _start_measuring(app, args.measure, len(args.urls))

    return app.exec()


if __name__ == "__main__":
    sys.exit(main())
