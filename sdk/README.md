# Player QML plugin for PySide6

This directory is a relocatable Windows x64 SDK. Copy the whole directory to
the consuming project; do not copy only `playerqml.dll`.

## Requirements

- Windows x64.
- PySide6 whose Qt version exactly matches `qtVersion` in
  `player-plugin.json`.
- The application must use the Release plugin with the normal PySide6 wheel.

## QQuickWidget application

See `examples/quick_widget`. From that directory run:

```powershell
python main.py
```

The essential integration is:

```python
import sys
from pathlib import Path

SDK = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(SDK / "python"))

from PySide6.QtCore import QUrl
from PySide6.QtWidgets import QApplication
from PySide6.QtQuickWidgets import QQuickWidget
from player_plugin import configure_engine

app = QApplication(sys.argv)
view = QQuickWidget()
configure_engine(view.engine())
view.setSource(QUrl.fromLocalFile(str(qml_file)))
```

## QQmlApplicationEngine application

See `examples/qml_application`. Integration is the same:

```python
engine = QQmlApplicationEngine()
configure_engine(engine)
engine.load(qml_file)
```

Call `configure_engine()` before loading QML that contains `import Player`.
The helper checks platform and Qt ABI, configures Windows DLL lookup, preloads
the native plugin, and adds the SDK's `qml` directory to the engine.

## VideoItem configuration

```qml
import Player 1.0

VideoItem {
    sourceConfig: ({
        url: "rtsp://user:password@camera/stream",
        seekTime: 0.0,
        source: 1,
        urlSource: 0,
        decodeMode: "AUTO",
        softwareCodecThreadCount: 1
    })
}
```

Replace the example URL before testing. Empty URL leaves the item idle and is
useful for verifying installation without accessing a camera.

## Common errors

- `Player QML module is incomplete`: the SDK was copied partially.
- `requires Qt X, but PySide6 provides Qt Y`: install the exact matching
  PySide6 version; this plugin uses Qt GUI private APIs.
- `Cannot load native library`: check the reported loader error, runtime DLLs
  and binary compatibility. Deploy the complete matching SDK.
- `module Player is not installed`: call `configure_engine()` before
  `engine.load()` or `QQuickWidget.setSource()`.


## Application shutdown

The first PlayerHandle installs the native Qt quit coordinator automatically.
Use normal Qt close/quit behavior; Python does not need to call
install_shutdown_handler() or request_quit(). Those APIs remain for compatibility.
The plugin does not change quitOnLastWindowClosed, so tray applications remain
running when their last window closes if that is the host policy.

The coordinator drains Players and workers, stops CPU/GPU monitoring, then
allows Qt to quit. Keep engine and rendering resources alive during the drain;
explicit early deletion of QML engines is not protected by a quit-event hook.
Direct exit(), forced process termination and fatal interpreter errors bypass it.
Removing all cameras does not currently shut down the shared runtime.

## Native logging

Use the SDK API rather than loading player.dll from application code:

```python
from player_plugin import logging as player_logging

player_logging.set_console_enabled(False)
player_logging.start_export("player.log", detailed=False,
                            max_bytes=200 * 1024 * 1024)
# To end a capture while the app is still running:
player_logging.stop_export()
player_logging.wait_for_stop(3000)
```

Normal native shutdown also drains the log writer. The application chooses file
paths and logging policy; the SDK owns native loading and function signatures.
