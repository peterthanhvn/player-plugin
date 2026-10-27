"""Python integration for the native Player QML module."""
from ._package import RuntimeInfo, PlayerRuntime, qml_import_path
from .bootstrap import prepare, install, configure_engine
from .lifecycle import install_shutdown_handler, request_quit
from . import render_adapter
from .render_adapter import graphics_device_for

__all__ = [
    "RuntimeInfo", "PlayerRuntime", "prepare", "install", "configure_engine",
    "qml_import_path", "install_shutdown_handler", "request_quit", "render_adapter",
    "graphics_device_for",
]
