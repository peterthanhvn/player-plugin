"""
Harness tối giản: nạp plugin QML C++ vào tiến trình PySide6.

Mục đích của Task 1 là trả lời đúng một câu hỏi: plugin build bằng Qt SDK 6.7.3
có nạp được vào tiến trình dùng Qt của PySide6 6.7.3 không?

Chỉ được nạp Qt DLL CỦA PySide6. Không bao giờ thêm C:/Qt vào PATH — hai bộ
Qt6Core.dll trong một tiến trình sẽ crash dù cùng version.

Sửa danh sách URLS ngay bên dưới rồi chạy:

    python app/harness.py
"""

import os
import sys
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
PLAYER_PLUGIN_DIR = ROOT.parent / "player-plugin"
SDK_PYTHON_DIR = PLAYER_PLUGIN_DIR / "python"
if not SDK_PYTHON_DIR.is_dir():
    raise RuntimeError(
        f"Player SDK is not installed at {PLAYER_PLUGIN_DIR}. "
        "Copy/install the complete player-plugin package next to player-sample."
    )
sys.path.insert(0, str(SDK_PYTHON_DIR))

from PySide6.QtCore import QTimer, QUrl
from PySide6.QtQuickWidgets import QQuickWidget
from PySide6.QtWidgets import QApplication, QMainWindow

from player_plugin import configure_engine, prepare, render_adapter
from qmlsupport import configure_diagnostics
from player_types import PlayerSourceType, URLSourceType

# ============================================================================
# DANH SÁCH CAMERA — sửa ngay tại đây.
#
# Một URL  → hiển thị đơn (Harness.qml).
# Nhiều URL → lưới tự co giãn ceil(sqrt(N)) (Grid.qml).
# Có thể là file cục bộ hoặc rtsp://.
# ============================================================================

URLS = [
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
    # # "rtsp://admin:abcd1234@14.182.216.130:554/cam/realmonitor?channel=4&subtype=0", 
    # "rtsp://admin:abcd1234@14.241.65.40:554/cam/realmonitor?channel=1&subtype=0&unicast=true&proto=Onvif", 
    # "rtsp://admin:abcd1234@14.241.1.40:554/cam/realmonitor?channel=1&subtype=0&unicast=true&proto=Onvif", 
    # "rtsp://admin:abcd1234@14.241.33.203:554/cam/realmonitor?channel=1&subtype=0&unicast=true&proto=Onvif", 
    # "rtsp://admin:abcd1234@14.241.65.165:554/cam/realmonitor?channel=1&subtype=0", 
    # "rtsp://admin:abcd1234@14.241.33.130:554/cam/realmonitor?channel=1&subtype=0&unicast=true&proto=Onvif", 
    # "rtsp://admin:abcd1234@14.241.80.110:554/cam/realmonitor?channel=2&subtype=0", 
    # "rtsp://admin:abcd1234@14.241.33.152:554/cam/realmonitor?channel=1&subtype=0&unicast=true&proto=Onvif", 
    # "rtsp://admin:abcd1234@14.241.1.118:554/cam/realmonitor?channel=1&subtype=0&unicast=true&proto=Onvif", 
    # "rtsp://admin:abcd1234@14.241.1.116:554/cam/realmonitor?channel=1&subtype=0&unicast=true&proto=Onvif", 
    # "rtsp://admin:abcd1234@14.241.65.147:554/cam/realmonitor?channel=1&subtype=0", 
    "rtsp://192.168.1.212:18554/timecode_4k_120s",
    "rtsp://192.168.1.212:18554/timecode_4k_120s",
    "rtsp://192.168.1.212:18554/timecode_4k_120s",
    "rtsp://192.168.1.212:18554/timecode_4k_120s",
    "rtsp://192.168.1.212:18554/timecode_4k_120s",
]

# Trần nhịp render mỗi cell. Decode vẫn chạy đủ tốc độ nguồn; đây chỉ giới hạn
# số lần upload lên GPU, nên hạ xuống giúp nhẹ máy khi mở nhiều camera.
MAX_RENDER_FPS = 20

# Đặt đường dẫn PNG để chụp cửa sổ rồi thoát; None = mở cửa sổ bình thường.
SHOT = None
SHOT_DELAY_MS = 1500

# Đặt số giây để đo CPU/RAM rồi in tổng kết và thoát; None = không đo.
MEASURE_SECONDS = None

QML_FILE = Path(__file__).resolve().parent / "qml" / "Harness.qml"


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


def main() -> int:
    urls = [u for u in URLS if u.strip()]
    if not urls:
        print("URLS đang rỗng — mở app/harness.py và thêm ít nhất một URL.",
              file=sys.stderr)
        return 2

    configure_diagnostics()

    app = QApplication(sys.argv[:1])
    report_render_adapter()

    win = QMainWindow()
    win.setWindowTitle("VideoItem harness")
    win.resize(960, 540)

    view = QQuickWidget()
    configure_engine(view.engine())
    view.setResizeMode(QQuickWidget.ResizeMode.SizeRootObjectToView)
    qml_file = QML_FILE.parent / ("Grid.qml" if len(urls) > 1 else "Harness.qml")
    view.setSource(QUrl.fromLocalFile(str(qml_file)))

    if view.status() == QQuickWidget.Status.Error:
        for err in view.errors():
            print(f"QML error: {err.toString()}", file=sys.stderr)
        return 1

    root = view.rootObject()
    if len(urls) > 1:
        root.setProperty("maxRenderFps", MAX_RENDER_FPS)
        root.setProperty("urls", urls)
    else:
        root.setProperty("sourceConfig", {
            "url": urls[0],
            "seekTime": 0.0,
            "source": int(PlayerSourceType.PLAYER_SOURCE_AVFORMAT),
            "urlSource": int(URLSourceType.URL_SOURCE_AUTO),
        })

    win.setCentralWidget(view)
    win.show()

    if SHOT:
        # grabFramebuffer() trả về đúng những gì scene graph đã vẽ, nên ảnh này
        # là bằng chứng khách quan rằng plugin C++ render được — không phải
        # "trông có vẻ chạy".
        def shoot():
            img = view.grabFramebuffer()
            ok = img.save(SHOT)
            print(f"{'wrote' if ok else 'FAILED to write'} {SHOT} "
                  f"({img.width()}x{img.height()})")
            app.exit(0 if ok else 1)

        QTimer.singleShot(SHOT_DELAY_MS, shoot)

    if MEASURE_SECONDS:
        _start_measuring(app, MEASURE_SECONDS, len(urls))

    return app.exec()


if __name__ == "__main__":
    sys.exit(main())
