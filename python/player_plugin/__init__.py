"""Bootstrap the native Player QML extension for PySide6 applications."""

from .bootstrap import (
    PlayerRuntime,
    configure_engine,
    install,
    install_shutdown_handler,
    qml_import_path,
    request_quit,
)

__all__ = [
    "PlayerRuntime",
    "configure_engine",
    "install",
    "install_shutdown_handler",
    "qml_import_path",
    "request_quit",
]
