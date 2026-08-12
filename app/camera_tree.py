"""TreeView danh sách camera, kéo được sang lưới."""

from __future__ import annotations

import json
from pathlib import Path

from PySide6.QtCore import QMimeData, Qt
from PySide6.QtWidgets import QTreeWidget, QTreeWidgetItem

from player_types import PlayerDecodeMode, PlayerSourceType, URLSourceType, enum_value

CAMERA_MIME = "application/x-camera-list"

_ROLE_CAMERA = Qt.ItemDataRole.UserRole


def load_cameras(path: Path) -> list[dict]:
    """Đọc cameras.json.

    Trả danh sách rỗng nếu thiếu file hoặc sai định dạng — app vẫn mở được, chỉ
    là cây trống. Sửa một file JSON dễ hơn nhiều so với đoán vì sao app crash
    ngay lúc khởi động.
    """
    try:
        data = json.loads(path.read_text(encoding="utf-8"))
    except (OSError, json.JSONDecodeError) as exc:
        print(f"khong doc duoc {path}: {exc}")
        return []

    # Global default applies to every camera. A camera may override it locally.
    legacy_hw = bool(data.get("hardwareDecode", False))
    default_decode_mode = str(data.get(
        "decodeMode", "AUTO" if legacy_hw else "SOFTWARE_ONLY")).upper()
    if default_decode_mode not in {"AUTO", "HARDWARE_ONLY", "SOFTWARE_ONLY"}:
        default_decode_mode = "SOFTWARE_ONLY"
    scheduler = {
        "softwareDecodeBudgetUnits": max(0.25, float(data.get(
            "softwareDecodeBudgetUnits", data.get("softwareDecodeConcurrency", 32)))),
        "hardwareDecodeBudgetMPixelsPerSecond": max(
            0.0, float(data.get("hardwareDecodeBudgetMPixelsPerSecond", 1000))),
        "softwareCodecThreadCount": max(1, int(data.get("softwareCodecThreadCount", 1))),
    }
    default_performance_log = bool(data.get("performanceLog", False))
    cams = []
    for entry in data.get("cameras", []):
        source_config = entry.get("sourceConfig") or {}
        url = (source_config.get("url") or entry.get("url") or "").strip()
        if not url:
            continue
        cams.append({
            "name": entry.get("name") or url,
            "group": entry.get("group") or "Khác",
            "sourceConfig": {
                "url": url,
                "seekTime": float(source_config.get("seekTime", 0.0)),
                "source": enum_value(
                    PlayerSourceType,
                    source_config.get("source", PlayerSourceType.PLAYER_SOURCE_AVFORMAT),
                    PlayerSourceType.PLAYER_SOURCE_AVFORMAT),
                "urlSource": enum_value(
                    URLSourceType,
                    source_config.get("urlSource", URLSourceType.URL_SOURCE_AUTO),
                    URLSourceType.URL_SOURCE_AUTO),
                "decodeMode": PlayerDecodeMode(enum_value(
                    PlayerDecodeMode,
                    "PLAYER_DECODE_MODE_" + str(source_config.get(
                        "decodeMode", entry.get("decodeMode", default_decode_mode)))
                        .upper().removeprefix("PLAYER_DECODE_MODE_"),
                    PlayerDecodeMode.PLAYER_DECODE_MODE_SOFTWARE_ONLY)).name
                    .removeprefix("PLAYER_DECODE_MODE_"),
                **scheduler,
            },
            "hardwareDecode": bool(entry.get("hardwareDecode", legacy_hw)),
            "performanceLog": bool(entry.get(
                "performanceLog", default_performance_log)),
        })
    return cams


class CameraTree(QTreeWidget):
    """Cây camera gom theo nhóm, chọn được nhiều, kéo sang lưới được.

    Mime mang JSON của cả danh sách đang chọn, nên một lần kéo thả được nhiều
    camera cùng lúc.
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
                # Node nhóm không mang camera nào nên không cho kéo.
                parent.setFlags(parent.flags() & ~Qt.ItemFlag.ItemIsDragEnabled)
                groups[cam["group"]] = parent

            item = QTreeWidgetItem(parent, [cam["name"]])
            item.setData(0, _ROLE_CAMERA, cam)
            item.setToolTip(0, cam["sourceConfig"]["url"])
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
        # Kèm text để kéo ra ứng dụng khác (editor, trình duyệt) vẫn có nghĩa.
        mime.setText("\n".join(c["sourceConfig"]["url"] for c in cams))
        return mime
