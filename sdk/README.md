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

## Choosing the render GPU (multi-GPU machines)

On a machine with two or more GPUs the plugin puts Qt's D3D11 device on the
GPU with the most video-decode engines, so the streams placed on Qt's GPU (its
capacity first, then the other GPUs, then the CPU, decided once per open) and the
renderer share the strongest decoder. **No host call is needed**: the choice is
made once per process inside `player_global_init`, which runs when
`prepare()` (or `configure_engine()`) loads the plugin. Call `prepare()` after
`QApplication` and before showing any Qt Quick window or `QQuickWidget`, which
is the usual order:

```python
app = QApplication(sys.argv)
prepare()                    # also picks Qt's GPU (QT_D3D_ADAPTER_INDEX)
print(render_adapter.status())
```

Qt reads `QT_D3D_ADAPTER_INDEX` when the first Qt Quick window creates its
render device (`QRhiD3D11::create`), not when `QApplication` is constructed.
A C++ host that loads the plugin before `QCoreApplication` gets the same
selection from the `QCoreApplication` constructor.

- The core sets `QT_D3D_ADAPTER_INDEX` to the adapter's current DXGI index, in
  the C runtime environment that Qt reads and in the process environment
  block. Python's `os.environ` is a copy taken at start-up and does not show
  it; use `render_adapter.status()`. The DXGI order follows the primary
  display and changes between sessions, so the index is resolved on every
  start. **Never persist `QT_D3D_ADAPTER_INDEX`** (settings, shortcuts,
  launcher scripts): a stale index points Qt at the wrong GPU and also
  disables Qt's own fallback to the software adapter. Child processes started
  with the inherited environment (`subprocess` with `env=None`, the default)
  get it; remove it there before spawning one that must resolve its own
  index. `env=os.environ.copy()` does **not** carry it, because `os.environ`
  never saw it.
- It only matters for Qt's D3D11 and D3D12 RHI backends (the Windows default).
  With OpenGL, Vulkan or the software scene graph the variable is ignored.
- If `QT_D3D_ADAPTER_INDEX` is already set, nothing changes (`reason=preset`).
- `PLAYER_RENDER_ADAPTER=off` disables the selection;
  `PLAYER_RENDER_ADAPTER=0x<high>:0x<low>` forces a LUID (the format printed in
  the `[gpu-probe]` log line). Windows assigns LUIDs per boot, so the
  override is valid **only for the current boot**. An unparsable value, or a
  LUID not present this boot, logs a warning and falls back to the recommended
  adapter.
- On a single-GPU machine nothing changes (`reason=single-gpu`); a
  `PLAYER_RENDER_ADAPTER` value is then ignored with a warning.
- The choice is logged once, in the native log and its export:
  `[render-adapter] chosen=<name> luid=0x<high>:<low> index=N reason=<r> in_time=0|1|? applied=0|1`.
- `in_time=?` (`status().in_time is None`): the selection ran before the
  plugin could check for an existing Qt render device. That happens when a
  `Player` was created first, or with a host that uses `player.dll` without
  the QML plugin. The variable is still set as a best effort, so
  `applied=1` there is **not** a guarantee that Qt renders on that adapter.
- **"too late"**: if a Qt Quick window already had its render device when the
  plugin was loaded, setting the variable would have no effect. The core
  then leaves it alone and logs
  `[render-adapter] too late: Qt render device already created`
  (`in_time=0`). Load the plugin earlier (call `prepare()` before showing
  windows) to fix it.
- `render_adapter.status()` returns `RenderAdapterStatus(luid, dxgi_index,
  reason, in_time, applied)`, or `None` before the selection ran. `reason` is
  one of `none`, `preset`, `off`, `override`, `recommended`, `single-gpu`,
  `error` (the chosen LUID had no DXGI index).
- Nothing here raises: if the native library cannot be loaded (Qt version
  mismatch, incomplete package, older `player.dll`) the functions log a
  warning and return `None`, and Qt keeps its default adapter.

The environment variable is the only route that reaches `QQuickWidget`, which
renders through its top-level window and ignores
`QQuickGraphicsDevice.fromAdapter`. Applications built on `QQuickWindow` or
`QQuickView` can instead pass `graphics_device_for(luid)` to
`setGraphicsDevice()` before the window is shown. **However, Qt gives
`QT_D3D_ADAPTER_INDEX` precedence over the LUID passed to `fromAdapter`**
(`QRhiD3D11::create`), and the core sets that variable when the plugin loads.
A host that chooses its device with `fromAdapter` / `graphics_device_for`
must set `PLAYER_RENDER_ADAPTER=off` (or `PLAYER_RENDER_ADAPTER` to the same
LUID) before the plugin loads. Otherwise its LUID is silently ignored;
`graphics_device_for()` logs a warning when the core applied a different
adapter.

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

The coordinator drains Players and workers, stops the CPU sampler, then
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
