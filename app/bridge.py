"""Cầu nối Python → QML.

Dùng signal của một QObject thay vì QMetaObject.invokeMethod: QML nối vào signal
bằng Connections là cách chính thống, và không phụ thuộc việc PySide6 có tra
được hàm JS do QML định nghĩa hay không.
"""

from __future__ import annotations

from PySide6.QtCore import QObject, Signal


class GridBridge(QObject):
    camerasDropped = Signal(list)
    clearRequested = Signal()
    focusedAudioChanged = Signal(bool, bool, int, str)
    setFocusedAudioActive = Signal(bool)
    setFocusedVolume = Signal(int)
    switchFocusedSource = Signal(str, "QVariantMap")
    seekFocusedRelative = Signal(float)
    reopenFocusedSource = Signal()
