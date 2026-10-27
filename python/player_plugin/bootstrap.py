"""Prepare the SDK and configure QML engines without changing quit policy."""
from __future__ import annotations
import ctypes
import os
import platform
from pathlib import Path
from PySide6.QtCore import qVersion
from ._package import RuntimeInfo, PlayerRuntime, _package_root, _metadata, qml_import_path
from ._native import load_plugin

_RUNTIME: RuntimeInfo | None = None

def prepare() -> RuntimeInfo:
    """Prepare the native module before a QML engine imports ``Player``."""
    global _RUNTIME
    if _RUNTIME is not None:
        return _RUNTIME
    if platform.machine().lower() not in {"amd64", "x86_64"}:
        raise RuntimeError("Player QML plugin supports x86_64 only")

    is_windows = os.name == "nt"
    root = _package_root()
    module = root / "qml" / "Player"
    plugin = module / ("playerqml.dll" if is_windows else "libplayerqml.so")
    if not plugin.is_file() or not (module / "qmldir").is_file():
        raise RuntimeError(
            f"Player QML module is incomplete under {module}; run cmake --install first"
        )

    metadata = _metadata(root)
    expected_qt = str(metadata.get("qtVersion", ""))
    actual_qt = qVersion()
    if expected_qt and actual_qt != expected_qt:
        raise RuntimeError(
            f"Player plugin requires Qt {expected_qt}, but PySide6 provides Qt "
            f"{actual_qt}. Install the matching PySide6 build."
        )

    library = load_plugin(plugin, module)
    _process_startup(library)

    _RUNTIME = RuntimeInfo(root, root / "qml", module,
                             str(metadata.get("packageVersion", "unknown")),
                             expected_qt or actual_qt)
    return _RUNTIME


def _process_startup(library) -> None:
    """Run the plugin's process init now (player_global_init, which picks Qt's
    render GPU). The plugin also schedules it itself; calling it here makes it
    happen before prepare() returns, i.e. before the host creates a window.
    An older plugin without the export is not an error."""
    startup = getattr(library, "player_plugin_process_startup", None)
    if startup is None:
        return
    startup.argtypes = []
    startup.restype = ctypes.c_int
    startup()

def install() -> RuntimeInfo:
    """Compatibility alias for prepare()."""
    return prepare()


def configure_engine(engine: object) -> PlayerRuntime:
    """Install the plugin and add its import root to a QML engine.

    Works with ``QQmlEngine``, ``QQmlApplicationEngine`` and the engine
    returned by ``QQuickWidget.engine()``.
    """
    add_import_path = getattr(engine, "addImportPath", None)
    if not callable(add_import_path):
        raise TypeError("engine must provide addImportPath(path)")
    runtime = install()
    path = str(runtime.qml_import_path)
    import_path_list = getattr(engine, "importPathList", None)
    normalized_path = os.path.normcase(os.path.normpath(path))
    configured_paths = (
        {os.path.normcase(os.path.normpath(str(item))) for item in import_path_list()}
        if callable(import_path_list) else set()
    )
    if normalized_path not in configured_paths:
        add_import_path(path)
    return runtime



# Compatibility imports: lifecycle helpers now live outside bootstrap.
from .lifecycle import install_shutdown_handler, request_quit
