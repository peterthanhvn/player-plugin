from __future__ import annotations

import ctypes
import json
import os
import platform
from dataclasses import dataclass
from pathlib import Path

import PySide6
from PySide6.QtCore import qVersion

_DLL_DIRECTORY_HANDLES: list[object] = []
_PLUGIN_HANDLE: object | None = None
_RUNTIME: PlayerRuntime | None = None


@dataclass(frozen=True)
class PlayerRuntime:
    root: Path
    qml_import_path: Path
    module_path: Path
    package_version: str
    qt_version: str


def _package_root() -> Path:
    return Path(__file__).resolve().parents[2]


def qml_import_path() -> Path:
    return _package_root() / "qml"


def _metadata(root: Path) -> dict[str, str]:
    path = root / "player-plugin.json"
    if not path.is_file():
        raise RuntimeError(f"Player plugin metadata is missing: {path}")
    try:
        return json.loads(path.read_text(encoding="utf-8"))
    except (OSError, json.JSONDecodeError) as exc:
        raise RuntimeError(f"Invalid Player plugin metadata: {path}: {exc}") from exc


def install() -> PlayerRuntime:
    """Prepare the native module before a QML engine imports ``Player``."""
    global _PLUGIN_HANDLE, _RUNTIME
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

    if is_windows:
        # Windows only: from Python 3.8, SetDefaultDllDirectories strips PATH from
        # the process-wide DLL search order, and Qt loads plugins with
        # LOAD_WITH_ALTERED_SEARCH_PATH which ignores os.add_dll_directory's list
        # too — so the plugin's transitive DLL deps (player.dll, FFmpeg) must be
        # preloaded explicitly before the QML engine ever touches `import Player`.
        if not _DLL_DIRECTORY_HANDLES:
            pyside_runtime = Path(PySide6.__file__).resolve().parent
            _DLL_DIRECTORY_HANDLES.append(os.add_dll_directory(str(pyside_runtime)))
            _DLL_DIRECTORY_HANDLES.append(os.add_dll_directory(str(module)))
        if _PLUGIN_HANDLE is None:
            try:
                _PLUGIN_HANDLE = ctypes.WinDLL(str(plugin))
            except OSError as exc:
                raise RuntimeError(
                    f"Cannot load {plugin}. A non-Qt runtime dependency is missing "
                    f"from {module}: {exc}"
                ) from exc
    else:
        # Linux/macOS: no PATH-stripping quirk to work around — RPATH baked into
        # libplayerqml.so/libplayer.so at build time (see CMakeLists.txt) puts
        # $ORIGIN first, so libplayer.so and FFmpeg's bundled .so files always
        # resolve regardless of machine. Qt's own libs (Qt6Quick.so.6 etc.) are
        # deliberately NOT bundled or in RPATH — the plugin must bind to
        # PySide6's own Qt build, not some other copy (mixing two Qt6Core.so
        # instances in one process corrupts global state; same reasoning as the
        # Windows branch above). ld.so resolves an SONAME to whichever copy is
        # already resident in the process before consulting any search path, so
        # importing these PySide6 submodules first guarantees that: without it,
        # loading libplayerqml.so this early (before the caller happens to have
        # touched QtQuick/QtMultimedia itself) fails with "cannot open shared
        # object file" for a Qt lib that is, in fact, right there in the venv.
        # Do not use ``import PySide6.Qt...`` here: an import statement with a
        # dotted name binds ``PySide6`` in this function's local scope. That
        # makes the Windows branch above fail at ``PySide6.__file__`` with an
        # UnboundLocalError even though these imports only run on non-Windows.
        from PySide6 import QtGui, QtMultimedia, QtQuick  # noqa: F401
        if _PLUGIN_HANDLE is None:
            try:
                _PLUGIN_HANDLE = ctypes.CDLL(str(plugin))
            except OSError as exc:
                raise RuntimeError(
                    f"Cannot load {plugin}. A non-Qt runtime dependency is missing "
                    f"from {module}: {exc}"
                ) from exc

    _RUNTIME = PlayerRuntime(root, root / "qml", module,
                             str(metadata.get("packageVersion", "unknown")),
                             expected_qt or actual_qt)
    return _RUNTIME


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


def install_shutdown_handler() -> None:
    """Keep Qt's event loop alive until PlayerManager finishes native teardown.

    Call on the GUI thread after constructing QApplication. Covers last-window
    close and normal QCoreApplication.quit(); direct exit()/process termination
    bypasses this handshake. Native joins run on the manager's worker pool.
    """
    install()
    try:
        hook = _PLUGIN_HANDLE.player_plugin_install_shutdown_handler
    except AttributeError as exc:
        raise RuntimeError("Player SDK is outdated: install the complete rebuilt package") from exc
    hook.argtypes = []
    hook.restype = ctypes.c_int
    if hook() != 0:
        raise RuntimeError("Install Player shutdown handler on the QApplication thread")


def request_quit() -> None:
    """Request orderly app exit while host windows/devices are still alive.

    In a main-window closeEvent, ignore the close event and call this function.
    PlayerManager calls QApplication.quit after all managed native work ends.
    """
    install()
    hook = _PLUGIN_HANDLE.player_plugin_request_quit
    hook.argtypes = []
    hook.restype = ctypes.c_int
    if hook() != 0:
        raise RuntimeError("Request Player shutdown on the QApplication thread")
