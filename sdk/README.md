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

from player_plugin import configure_engine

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
        softwareDecodeBudgetUnits: 32,
        hardwareDecodeBudgetMPixelsPerSecond: 1000,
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
- `Cannot load playerqml.dll`: one of the runtime DLLs next to the plugin is
  missing. Copy the complete SDK again.
- `module Player is not installed`: call `configure_engine()` before
  `engine.load()` or `QQuickWidget.setSource()`.
