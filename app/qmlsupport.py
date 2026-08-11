"""
Những thứ mọi app PySide6 trong repo này đều cần trước khi chạm tới QML.

Gom vào một chỗ vì cả hai điều dưới đây đều thuộc loại "không làm thì hỏng, mà
hỏng thì không có thông báo nào dùng được".
"""

from __future__ import annotations

import ctypes
import os
import sys
from pathlib import Path

from PySide6.QtCore import QtMsgType, qInstallMessageHandler
import PySide6

ROOT = Path(__file__).resolve().parent.parent
QML_IMPORT_DIR = ROOT / "build" / "qml"
PLUGIN_DIR = QML_IMPORT_DIR / "Player"
_DLL_DIR_HANDLES = []

_MSG_PREFIX = {
    QtMsgType.QtDebugMsg:    "qt.debug",
    QtMsgType.QtInfoMsg:     "qt.info",
    QtMsgType.QtWarningMsg:  "qt.warning",
    QtMsgType.QtCriticalMsg: "qt.critical",
    QtMsgType.QtFatalMsg:    "qt.fatal",
}


def force_utf8_output() -> None:
    """Ép stdout/stderr sang UTF-8.

    Console Windows mặc định là cp1252; in một tên camera tiếng Việt ra đó sẽ ném
    UnicodeEncodeError và làm sập app ở đúng chỗ đang cố báo lỗi cho người dùng.
    errors="replace" để cùng lắm mất dấu chứ không bao giờ mất cả tiến trình.
    """
    for stream in (sys.stdout, sys.stderr):
        if hasattr(stream, "reconfigure"):
            stream.reconfigure(encoding="utf-8", errors="replace")


def install_message_handler() -> None:
    """In thông điệp của Qt ra stderr của Python.

    Trên Windows, handler mặc định của Qt đẩy sang OutputDebugString khi không
    nhận ra console — chạy từ terminal là MỌI cảnh báo biến mất không dấu vết.
    Với scene graph, mất cảnh báo nghĩa là shader hỏng chỉ hiện ra dưới dạng
    khung hình trống, không manh mối.
    """
    def handler(mode, ctx, message):
        print(f"[{_MSG_PREFIX.get(mode, 'qt')}] {message}", file=sys.stderr)

    qInstallMessageHandler(handler)


def add_dll_directories() -> None:
    # FFmpeg 7 is the sibling submodule used by the iVMS checkout. Its DLLs
    # are copied next to the QML plugin at build time, while dependencies such
    # as OpenSSL and libxml2 remain in the MSYS2 runtime directory.
    sibling_ffmpeg_bin = ROOT.parent / "ffmpeg" / "install" / "bin"
    configured_runtime = os.environ.get("FFMPEG_BIN")
    runtime_bin = (Path(configured_runtime) if configured_runtime
                   else Path(r"C:\msys64\mingw64\bin"))

    pyside_dir = Path(PySide6.__file__).resolve().parent
    for d in (ROOT / "build" / "Release", PLUGIN_DIR, pyside_dir,
              sibling_ffmpeg_bin, runtime_bin):
        if d.is_dir():
            _DLL_DIR_HANDLES.append(os.add_dll_directory(str(d)))


def preload_plugin() -> None:
    """Nạp sẵn plugin QML bằng ctypes trước khi QML engine chạm tới.

    Hai cơ chế đá nhau và không sửa được từ phía nào khác:

    - Từ Python 3.8, trình thông dịch gọi SetDefaultDllDirectories, loại PATH
      khỏi thứ tự tìm DLL của toàn tiến trình.
    - Qt nạp plugin QML bằng LOAD_WITH_ALTERED_SEARCH_PATH, cơ chế lại không tra
      danh sách thư mục mà os.add_dll_directory đăng ký.

    Nên Qt không có lối nào thấy được phụ thuộc bắc cầu của plugin, và chỉ báo
    "The specified module could not be found" mà không cho biết thiếu gì. ctypes
    dùng LOAD_LIBRARY_SEARCH_DEFAULT_DIRS nên tôn trọng add_dll_directory; nạp
    trước xong thì Qt chỉ việc dùng lại module đã có trong tiến trình.
    """
    dll = PLUGIN_DIR / "playerqml.dll"
    if not dll.exists():
        print(f"chua build plugin: khong thay {dll}", file=sys.stderr)
        return
    try:
        ctypes.WinDLL(str(dll))
    except OSError as exc:
        print(f"preload {dll.name} failed: {exc}", file=sys.stderr)


def bootstrap() -> None:
    """Gọi đúng một lần, TRƯỚC khi tạo QApplication.

    Thứ tự quan trọng: add_dll_directories phải chạy trước preload_plugin, vì đó
    là điều kiện để ctypes tìm được FFmpeg mà player.dll cần.
    """
    force_utf8_output()
    install_message_handler()
    add_dll_directories()
    preload_plugin()
