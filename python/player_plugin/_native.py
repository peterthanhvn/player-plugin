"""Native library loading and cached C ABI binding for this SDK."""
import ctypes
import os
from pathlib import Path
import PySide6

_DIRECTORY_HANDLES = []
_LIBRARIES = {}
_FUNCTIONS = {}


def _load(path):
    try:
        loader = ctypes.WinDLL if os.name == "nt" else ctypes.CDLL
        return loader(str(path))
    except OSError as exc:
        raise RuntimeError(
            f"Cannot load native library {path}; check dependencies and binary compatibility: {exc}"
        ) from exc


def load_plugin(path, module):
    if "plugin" in _LIBRARIES:
        return _LIBRARIES["plugin"]
    if os.name == "nt":
        if not _DIRECTORY_HANDLES:
            handles = []
            try:
                for directory in (Path(PySide6.__file__).resolve().parent, module):
                    handles.append(os.add_dll_directory(str(directory)))
            except Exception:
                for handle in handles:
                    handle.close()
                raise
            _DIRECTORY_HANDLES.extend(handles)
    else:
        # Load the host's Qt libraries before resolving the plugin dependencies.
        from PySide6 import QtGui, QtMultimedia, QtQuick  # noqa: F401
    library = _load(path)
    _LIBRARIES["plugin"] = library
    return library


def bind(name, argtypes=(), restype=ctypes.c_int, *, library="plugin"):
    from .bootstrap import prepare
    runtime = prepare()
    key = (library, name)
    if key not in _FUNCTIONS:
        if library == "core" and library not in _LIBRARIES:
            filename = "player.dll" if os.name == "nt" else "libplayer.so"
            _LIBRARIES[library] = _load(runtime.module_path / filename)
        try:
            function = getattr(_LIBRARIES[library], name)
        except AttributeError as exc:
            raise RuntimeError(
                f"Player SDK is missing {name}; install the complete matching native package"
            ) from exc
        function.argtypes = list(argtypes)
        function.restype = restype
        _FUNCTIONS[key] = function
    return _FUNCTIONS[key]
