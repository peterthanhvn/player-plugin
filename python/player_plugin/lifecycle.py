"""Explicit lifecycle compatibility API; all native calls require the GUI thread."""
from ._native import bind


def install_shutdown_handler() -> None:
    """Install the quit handshake explicitly; PlayerHandle also installs it automatically."""
    if bind("player_plugin_install_shutdown_handler")() != 0:
        raise RuntimeError("Install Player shutdown handler on the QApplication thread")


def request_quit() -> None:
    """Drain native work while host windows/devices remain alive, then quit Qt."""
    if bind("player_plugin_request_quit")() != 0:
        raise RuntimeError("Request Player shutdown on the QApplication thread")
