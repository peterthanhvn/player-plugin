# App PySide6 — TreeView + lưới kéo thả (Plan 3/3)

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** App demo hoàn chỉnh — cửa sổ QWidget với TreeView danh sách camera bên trái, lưới QML bên phải; kéo thả một hoặc nhiều camera vào lưới, mỗi ô có nút đóng và click để phóng to.

**Architecture:** `QMainWindow` chứa `QSplitter`: trái là `QTreeWidget` đọc `cameras.json`, phải là `QQuickWidget` nạp `Grid.qml`. Kéo thả đi qua ranh giới QWidget → QML bằng mime `application/x-camera-list`; Python nhận drop và đẩy sang QML qua một `QObject` bridge có signal. Lưới là `ListModel` + `Repeater`, mỗi cell tự tính vị trí từ `index` nên thêm/bớt camera là các ô trượt mượt về chỗ mới.

**Tech Stack:** PySide6 6.7.3, QML, module `Player 1.0` từ Plan 2.

**Spec:** [2026-07-31-multi-camera-qml-demo-design.md](../specs/2026-07-31-multi-camera-qml-demo-design.md) — phần "Component 3".
**Plan trước:** [Plan 1 core](2026-07-31-multi-camera-core-avframe.md) và [Plan 2 plugin](2026-08-03-multi-camera-qml-plugin.md), cả hai đã xong.

---

## Điều kiện tiên quyết (đã có)

`VideoItem` nhận `url` và tự lo toàn bộ phần còn lại: mở/đóng bất đồng bộ, state, render. Tầng app chỉ cần quyết định **cell nào giữ url nào** — không đụng gì tới player, tới texture, tới thread.

`app/harness.py` giữ nguyên làm công cụ chẩn đoán tầng dưới. Plan này thêm `app/main.py` bên cạnh chứ không thay thế.

## Hai điều bắt buộc mang theo từ Plan 2

1. **Nạp sẵn plugin bằng `ctypes`** trước khi QML engine chạm tới (`_preload_plugin` trong `harness.py`). Không có nó thì `import Player 1.0` thất bại với thông báo vô dụng. Tách hàm này ra `app/qmlsupport.py` để cả `harness.py` lẫn `main.py` dùng chung.
2. **Cài `qInstallMessageHandler`** in log Qt ra stderr Python, nếu không mọi cảnh báo biến mất.

## File Structure

| File | Trách nhiệm |
|---|---|
| `app/qmlsupport.py` | nạp DLL, preload plugin, message handler — dùng chung |
| `app/cameras.json` | danh sách camera: `{name, group, url}` |
| `app/camera_tree.py` | `QTreeWidget` gom nhóm, đa chọn, sinh mime khi kéo |
| `app/bridge.py` | `QObject` mang signal Python → QML |
| `app/main.py` | `QMainWindow` + `QSplitter`, nhận drop, ráp mọi thứ |
| `app/qml/Grid.qml` | `ListModel` + `Repeater`, lưới tự co giãn, phóng to |
| `app/qml/CameraCell.qml` | `VideoItem` + overlay + nút đóng + click phóng to |

`app/qml/Grid.qml` hiện đang là bản tối giản dùng cho đo mật độ ở Plan 2 — Task 3 thay thế nó.

---

## Task 1: Tách phần dùng chung ra `app/qmlsupport.py`

**Files:**
- Create: `app/qmlsupport.py`
- Modify: `app/harness.py` (dùng module mới thay cho bản sao nội bộ)

- [ ] **Step 1: Viết `app/qmlsupport.py`**

```python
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

ROOT = Path(__file__).resolve().parent.parent
QML_IMPORT_DIR = ROOT / "build" / "qml"
PLUGIN_DIR = QML_IMPORT_DIR / "Player"

_MSG_PREFIX = {
    QtMsgType.QtDebugMsg:    "qt.debug",
    QtMsgType.QtInfoMsg:     "qt.info",
    QtMsgType.QtWarningMsg:  "qt.warning",
    QtMsgType.QtCriticalMsg: "qt.critical",
    QtMsgType.QtFatalMsg:    "qt.fatal",
}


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
    ffmpeg_bin = Path(os.environ.get("FFMPEG_BIN", r"C:\ffmpeg\bin"))
    for d in (ROOT / "build" / "Release", PLUGIN_DIR, ffmpeg_bin):
        if d.is_dir():
            os.add_dll_directory(str(d))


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
    """Gọi đúng một lần, TRƯỚC khi tạo QApplication."""
    install_message_handler()
    add_dll_directories()
    preload_plugin()
```

`add_dll_directories()` phải chạy trước `preload_plugin()` — thứ tự đó là điều kiện để ctypes tìm được FFmpeg.

- [ ] **Step 2: Sửa `app/harness.py` dùng module chung**

Xoá `_MSG_PREFIX`, `_qt_message_handler`, `_preload_plugin`, khối `add_dll_directory`, và các hằng `ROOT`/`QML_IMPORT_DIR` trùng lặp. Thay bằng:

```python
from qmlsupport import QML_IMPORT_DIR, bootstrap
```

rồi trong `main()`, thay hai lời gọi cũ bằng một:

```python
    bootstrap()
```

`harness.py` nằm cùng thư mục với `qmlsupport.py` nên import trực tiếp chạy được khi gọi `python app/harness.py`.

- [ ] **Step 3: Kiểm chứng harness vẫn chạy**

Đặt tạm một file mp4 vào `URLS`, đặt `SHOT` rồi chạy `python app/harness.py`.
Expected: ảnh PNG hiện video như trước khi tách. Trả `URLS`/`SHOT` về rỗng/None sau khi xong.

- [ ] **Step 4: Commit**

```bash
git add app/
git commit -m "refactor(app): extract shared QML bootstrap into qmlsupport"
```

---

## Task 2: Danh sách camera và TreeView

**Files:**
- Create: `app/cameras.json`
- Create: `app/camera_tree.py`

- [ ] **Step 1: Viết `app/cameras.json`**

```json
{
  "cameras": [
    { "name": "Cổng chính",   "group": "Tầng 1", "url": "rtsp://192.168.1.28:8554/live/cam1" },
    { "name": "Sảnh",         "group": "Tầng 1", "url": "rtsp://192.168.1.28:8554/live/cam2" },
    { "name": "Hành lang",    "group": "Tầng 2", "url": "rtsp://192.168.1.28:8554/live/cam3" },
    { "name": "Kho",          "group": "Tầng 2", "url": "rtsp://192.168.1.28:8554/live/cam4" }
  ]
}
```

Đây là dữ liệu mẫu để chạy được ngay; người dùng sửa theo hệ thống của mình.

- [ ] **Step 2: Viết `app/camera_tree.py`**

```python
"""TreeView danh sách camera, kéo được sang lưới."""

from __future__ import annotations

import json
from pathlib import Path

from PySide6.QtCore import QMimeData, Qt
from PySide6.QtWidgets import QTreeWidget, QTreeWidgetItem

CAMERA_MIME = "application/x-camera-list"

_ROLE_CAMERA = Qt.ItemDataRole.UserRole


def load_cameras(path: Path) -> list[dict]:
    """Đọc cameras.json. Trả danh sách rỗng nếu thiếu file hoặc sai định dạng —
    app vẫn mở được, chỉ là cây trống, dễ sửa hơn là crash lúc khởi động."""
    try:
        data = json.loads(path.read_text(encoding="utf-8"))
    except (OSError, json.JSONDecodeError) as exc:
        print(f"khong doc duoc {path}: {exc}")
        return []

    cams = []
    for entry in data.get("cameras", []):
        url = (entry.get("url") or "").strip()
        if not url:
            continue
        cams.append({
            "name": entry.get("name") or url,
            "group": entry.get("group") or "Khác",
            "url": url,
        })
    return cams


class CameraTree(QTreeWidget):
    """Cây camera gom theo nhóm, chọn được nhiều, kéo sang lưới được.

    Mime mang JSON của danh sách camera đang chọn, nên một lần kéo có thể thả
    nhiều camera cùng lúc.
    """

    def __init__(self, cameras: list[dict], parent=None):
        super().__init__(parent)
        self.setHeaderLabel("Camera")
        self.setSelectionMode(QTreeWidget.SelectionMode.ExtendedSelection)
        self.setDragEnabled(True)
        self.setDragDropMode(QTreeWidget.DragDropMode.DragOnly)
        self._populate(cameras)

    def _populate(self, cameras: list[dict]) -> None:
        groups: dict[str, QTreeWidgetItem] = {}
        for cam in cameras:
            parent = groups.get(cam["group"])
            if parent is None:
                parent = QTreeWidgetItem(self, [cam["group"]])
                parent.setFlags(parent.flags() & ~Qt.ItemFlag.ItemIsDragEnabled)
                parent.setExpanded(True)
                groups[cam["group"]] = parent

            item = QTreeWidgetItem(parent, [cam["name"]])
            item.setData(0, _ROLE_CAMERA, cam)
            item.setToolTip(0, cam["url"])
        self.expandAll()

    def selected_cameras(self) -> list[dict]:
        """Chỉ lấy item lá; node nhóm không mang dữ liệu camera."""
        out = []
        for item in self.selectedItems():
            cam = item.data(0, _ROLE_CAMERA)
            if cam:
                out.append(cam)
        return out

    def mimeData(self, items) -> QMimeData:
        cams = [i.data(0, _ROLE_CAMERA) for i in items]
        cams = [c for c in cams if c]

        mime = QMimeData()
        mime.setData(CAMERA_MIME, json.dumps(cams).encode("utf-8"))
        mime.setText("\n".join(c["url"] for c in cams))
        return mime
```

`setText` bổ sung để kéo ra ứng dụng khác (trình duyệt, editor) vẫn có nghĩa — rẻ và không hại gì.

- [ ] **Step 3: Kiểm chứng cây đọc được dữ liệu**

```
python -c "
import sys; sys.path.insert(0, 'app')
from pathlib import Path
from camera_tree import load_cameras
cams = load_cameras(Path('app/cameras.json'))
print(len(cams), 'camera'); print(cams[0] if cams else 'RONG')
"
```
Expected: `4 camera` và một dict có đủ `name`/`group`/`url`.

- [ ] **Step 4: Commit**

```bash
git add app/cameras.json app/camera_tree.py
git commit -m "feat(app): camera list model and draggable tree"
```

---

## Task 3: Lưới QML — cell, phóng to, nút đóng

**Files:**
- Create: `app/qml/CameraCell.qml`
- Modify: `app/qml/Grid.qml` (thay bản tối giản của Plan 2)

- [ ] **Step 1: Viết `app/qml/CameraCell.qml`**

```qml
import QtQuick
import Player 1.0

/*
 * Một ô camera: video + overlay tên/trạng thái + nút đóng + click để phóng to.
 *
 * Cell không tự biết vị trí của mình trong lưới — Grid.qml quyết định x/y/size.
 * Nhờ vậy hiệu ứng trượt khi thêm/bớt camera nằm gọn ở một chỗ.
 */
Rectangle {
    id: cell

    property string cameraName: ""
    property string url: ""
    property bool   zoomed: false

    signal closeRequested()
    signal zoomToggled()

    color: "#000"
    border.width: 1
    border.color: zoomed ? "#4a9" : "#333"

    VideoItem {
        id: video
        anchors.fill: parent
        anchors.margins: 1
        url: cell.url
    }

    // Nền mờ cho chữ, để overlay đọc được trên mọi nội dung video.
    Rectangle {
        anchors { left: parent.left; top: parent.top; margins: 4 }
        width: label.implicitWidth + 8
        height: label.implicitHeight + 4
        color: "#000"
        opacity: 0.55
        radius: 2
    }

    Text {
        id: label
        anchors { left: parent.left; top: parent.top; margins: 8 }
        color: "#eee"
        font.pixelSize: 11
        text: {
            switch (video.state) {
            case VideoItem.Opening: return cell.cameraName + " — đang kết nối…"
            case VideoItem.Playing: return cell.cameraName + "  " +
                                           video.sourceWidth + "x" + video.sourceHeight
            case VideoItem.Ended:   return cell.cameraName + " — hết luồng"
            case VideoItem.Error:   return cell.cameraName + " — MẤT TÍN HIỆU"
            default:                return cell.cameraName
            }
        }
    }

    MouseArea {
        anchors.fill: parent
        onClicked: cell.zoomToggled()
    }

    // Nút đóng đặt SAU MouseArea nên nằm trên, click vào nút không kích hoạt zoom.
    Rectangle {
        id: closeBtn
        anchors { right: parent.right; top: parent.top; margins: 4 }
        width: 18; height: 18
        radius: 2
        color: closeArea.containsMouse ? "#c33" : "#000"
        opacity: closeArea.containsMouse ? 0.9 : 0.5

        Text {
            anchors.centerIn: parent
            text: "✕"
            color: "#eee"
            font.pixelSize: 11
        }

        MouseArea {
            id: closeArea
            anchors.fill: parent
            hoverEnabled: true
            onClicked: cell.closeRequested()
        }
    }
}
```

- [ ] **Step 2: Thay `app/qml/Grid.qml`**

```qml
import QtQuick
import QtQuick.Controls

/*
 * Lưới camera tự co giãn: cols = ceil(sqrt(N)).
 *
 * Mỗi cell tự tính x/y/width/height từ index của nó và có Behavior trên cả bốn,
 * nên thêm hay bớt camera là mọi ô TRƯỢT về chỗ mới thay vì nhảy giật. Đây chính
 * là thứ QML cho không mà QGridLayout không có.
 */
Rectangle {
    id: root
    color: "#111"

    property int  maxRenderFps: 20
    property int  zoomedIndex: -1

    readonly property int count: cameras.count
    readonly property int cols: Math.max(1, Math.ceil(Math.sqrt(count)))
    readonly property int rows: Math.max(1, Math.ceil(count / cols))
    readonly property real cellW: width / cols
    readonly property real cellH: height / rows

    ListModel { id: cameras }

    /* Python gọi qua bridge. Nhận danh sách [{name, url}], nối vào cuối.
     * Cho phép TRÙNG: cùng một camera thả nhiều lần thì mỗi ô là một Player
     * riêng — hữu ích khi muốn vừa xem ô nhỏ vừa xem ô phóng to. */
    function addCameras(list) {
        for (var i = 0; i < list.length; ++i)
            cameras.append({ name: list[i].name, url: list[i].url })
    }

    function removeCamera(index) {
        if (index < 0 || index >= cameras.count)
            return
        if (root.zoomedIndex === index)
            root.zoomedIndex = -1
        else if (root.zoomedIndex > index)
            root.zoomedIndex -= 1   // các ô sau dồn lên, chỉ số phóng to trôi theo
        cameras.remove(index)
    }

    function clearAll() {
        root.zoomedIndex = -1
        cameras.clear()
    }

    Text {
        anchors.centerIn: parent
        visible: root.count === 0
        color: "#666"
        font.pixelSize: 15
        text: "Kéo camera từ danh sách bên trái vào đây"
    }

    Repeater {
        model: cameras

        CameraCell {
            cameraName: model.name
            url: model.url
            zoomed: root.zoomedIndex === index

            // Ô đang phóng to chiếm toàn khung và nằm trên cùng.
            z: zoomed ? 1 : 0
            x:      zoomed ? 0 : (index % root.cols) * root.cellW
            y:      zoomed ? 0 : Math.floor(index / root.cols) * root.cellH
            width:  zoomed ? root.width  : root.cellW
            height: zoomed ? root.height : root.cellH

            Behavior on x      { NumberAnimation { duration: 150; easing.type: Easing.OutCubic } }
            Behavior on y      { NumberAnimation { duration: 150; easing.type: Easing.OutCubic } }
            Behavior on width  { NumberAnimation { duration: 150; easing.type: Easing.OutCubic } }
            Behavior on height { NumberAnimation { duration: 150; easing.type: Easing.OutCubic } }

            onCloseRequested: root.removeCamera(index)
            onZoomToggled: root.zoomedIndex = (root.zoomedIndex === index ? -1 : index)
        }
    }

    // Viền sáng khi đang kéo camera vào — Python bật/tắt qua property này.
    property bool dragHighlight: false
    Rectangle {
        anchors.fill: parent
        visible: root.dragHighlight
        color: "transparent"
        border { width: 3; color: "#4a9" }
    }
}
```

- [ ] **Step 3: Kiểm chứng lưới bằng dữ liệu đặt sẵn**

Chưa có kéo thả, nên kiểm bằng cách gọi `addCameras` ngay sau khi nạp QML. Viết tạm một script:

```python
import sys
sys.path.insert(0, "app")
from PySide6.QtCore import QTimer, QUrl
from PySide6.QtQuickWidgets import QQuickWidget
from PySide6.QtWidgets import QApplication, QMainWindow
from qmlsupport import QML_IMPORT_DIR, ROOT, bootstrap

bootstrap()
app = QApplication(sys.argv[:1])
win = QMainWindow(); win.resize(1000, 620)
view = QQuickWidget()
view.engine().addImportPath(str(QML_IMPORT_DIR))
view.setResizeMode(QQuickWidget.ResizeMode.SizeRootObjectToView)
view.setSource(QUrl.fromLocalFile(str(ROOT / "app" / "qml" / "Grid.qml")))
win.setCentralWidget(view); win.show()

root = view.rootObject()
root.addCameras([{"name": f"Cam {i+1}", "url": sys.argv[1]} for i in range(5)])

QTimer.singleShot(2500, lambda: (view.grabFramebuffer().save("grid.png"), app.quit()))
sys.exit(app.exec())
```

Chạy với một file mp4. Expected: 5 ô xếp lưới 3 cột (`ceil(sqrt(5)) = 3`), ô thứ 5 nằm một mình ở hàng hai, mỗi ô có tên và nút ✕.

- [ ] **Step 4: Commit**

```bash
git add app/qml/
git commit -m "feat(app): auto-sizing camera grid with zoom and close"
```

---

## Task 4: Kéo thả và ráp app

**Files:**
- Create: `app/bridge.py`
- Create: `app/main.py`

- [ ] **Step 1: Viết `app/bridge.py`**

```python
"""Cầu nối Python → QML.

Dùng signal của một QObject thay vì QMetaObject.invokeMethod: QML nối vào signal
bằng Connections là cách chính thống và không phụ thuộc việc PySide6 có tra được
hàm JS do QML định nghĩa hay không.
"""

from __future__ import annotations

from PySide6.QtCore import QObject, Signal


class GridBridge(QObject):
    camerasDropped = Signal(list)
    clearRequested = Signal()
```

- [ ] **Step 2: Nối bridge vào `Grid.qml`**

Thêm vào trong `Rectangle` gốc của `Grid.qml`:

```qml
    Connections {
        target: bridge
        function onCamerasDropped(list) { root.addCameras(list) }
        function onClearRequested()     { root.clearAll() }
    }
```

`bridge` là context property do Python đặt trước khi `setSource`.

- [ ] **Step 3: Viết `app/main.py`**

```python
"""
Demo multi-camera: TreeView bên trái, lưới QML bên phải, kéo thả giữa hai bên.

    python app/main.py
"""

from __future__ import annotations

import json
import sys
from pathlib import Path

from PySide6.QtCore import QUrl, Qt
from PySide6.QtGui import QAction
from PySide6.QtQuickWidgets import QQuickWidget
from PySide6.QtWidgets import (
    QApplication, QMainWindow, QMessageBox, QSplitter, QToolBar,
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

        payload = [{"name": c["name"], "url": c["url"]} for c in cams if c.get("url")]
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
        self.view.engine().rootContext().setContextProperty("bridge", self.bridge)
        self.view.engine().addImportPath(str(QML_IMPORT_DIR))
        self.view.setResizeMode(QQuickWidget.ResizeMode.SizeRootObjectToView)
        self.view.setSource(QUrl.fromLocalFile(str(QML_FILE)))

        if self.view.status() == QQuickWidget.Status.Error:
            msg = "\n".join(e.toString() for e in self.view.errors())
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
                [{"name": c["name"], "url": c["url"]} for c in cams])

    def _on_tree_double_click(self, item, _column) -> None:
        cam = item.data(0, Qt.ItemDataRole.UserRole)
        if cam:
            self.bridge.camerasDropped.emit([{"name": cam["name"], "url": cam["url"]}])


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
```

Nút "Thêm đã chọn" và double-click là hai đường thêm camera không cần kéo thả — hữu ích khi kéo thả trục trặc, và tiện hơn khi thêm một camera.

- [ ] **Step 4: Chạy và thử bằng tay**

```
python app/main.py
```

Kiểm từng thứ:
1. Cây hiện đủ nhóm và camera, mở sẵn.
2. Kéo một camera vào lưới → viền sáng lúc kéo vào, thả ra thì xuất hiện một ô.
3. Chọn nhiều camera (Ctrl/Shift) rồi kéo một lần → tất cả cùng vào lưới.
4. Thêm camera thứ 2, 3, 5 → lưới đổi từ 1 cột sang 2 rồi 3, các ô **trượt** chứ không nhảy.
5. Click vào một ô → phóng to toàn khung, viền đổi màu; click lần nữa → thu lại.
6. Bấm ✕ → ô biến mất, các ô sau dồn lên mượt. Bấm ✕ khi đang phóng to → thoát phóng to đúng cách.
7. Kéo thanh chia giữa cây và lưới → lưới tính lại kích thước ô.
8. Đóng app khi đang phát → không treo, không crash.

- [ ] **Step 5: Commit**

```bash
git add app/
git commit -m "feat(app): drag-and-drop multi-camera window"
```

---

## Task 5: Tài liệu và dọn dẹp

- [ ] **Step 1: Cập nhật `README.md`**

Thêm mục chạy app đầy đủ, phân biệt với `harness.py`:

```markdown
## App demo

```powershell
python app/main.py
```

Sửa danh sách camera trong `app/cameras.json` (`name`, `group`, `url`). Kéo
camera từ cây bên trái vào lưới bên phải — chọn nhiều rồi kéo một lần cũng được.
Click vào ô để phóng to, bấm ✕ để đóng.

`app/harness.py` là công cụ chẩn đoán tầng dưới: một hoặc nhiều URL đặt thẳng
trong file, có chế độ chụp ảnh và đo CPU/RAM. Dùng nó khi cần tách bạch lỗi của
core hoặc plugin khỏi lỗi của app.
```

- [ ] **Step 2: Chạy lại toàn bộ test của core**

```
ctest --test-dir build -C Release --output-on-failure
```
Expected: 4/4. Plan này không đụng core nhưng xác nhận không có gì vỡ.

- [ ] **Step 3: Commit**

```bash
git add -A
git commit -m "docs: document the demo app"
```

---

## Hoàn thành Plan 3 khi

- [ ] `python app/main.py` mở được, cây hiện đủ camera từ `cameras.json`
- [ ] Kéo thả một và nhiều camera đều vào đúng lưới
- [ ] Lưới tự đổi số cột và các ô trượt mượt khi thêm/bớt
- [ ] Click phóng to / thu nhỏ chạy đúng, kể cả khi đóng ô đang phóng to
- [ ] Đóng app khi đang phát nhiều camera: không treo, không crash
- [ ] `ctest` vẫn 4/4

## Ngoài phạm vi (giữ nguyên từ spec)

Auto-reconnect, hardware decode, audio, ghi hình, kéo thả đổi chỗ giữa các ô, lưu và khôi phục layout.

## Việc còn treo từ Plan 2

`PlaneTexture` chưa bật mipmap, nên khi ô nhỏ đi (lưới dày) ảnh bị aliasing —
hàng rào, tán lá, chữ ở xa sẽ lăn tăn. Đã chứng minh bằng nguồn bàn cờ 2 pixel:
thu nhỏ 4× cho ra các khối moiré thay vì màu xám đều. Sửa gọn trong một file,
đổi lấy khoảng 33% VRAM mỗi texture. Không chặn Plan này.
