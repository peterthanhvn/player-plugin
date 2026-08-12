"""Console diagnostics shared by the local PySide6 demos."""

from __future__ import annotations

import sys
from PySide6.QtCore import QtMsgType, qInstallMessageHandler

_MSG_PREFIX = {
    QtMsgType.QtDebugMsg: "qt.debug",
    QtMsgType.QtInfoMsg: "qt.info",
    QtMsgType.QtWarningMsg: "qt.warning",
    QtMsgType.QtCriticalMsg: "qt.critical",
    QtMsgType.QtFatalMsg: "qt.fatal",
}


def force_utf8_output() -> None:
    for stream in (sys.stdout, sys.stderr):
        if hasattr(stream, "reconfigure"):
            stream.reconfigure(encoding="utf-8", errors="replace")


def install_message_handler() -> None:
    def handler(mode, _context, message):
        print(f"[{_MSG_PREFIX.get(mode, 'qt')}] {message}", file=sys.stderr)

    qInstallMessageHandler(handler)


def configure_diagnostics() -> None:
    """Keep local demo output readable; this is not required by the SDK."""
    force_utf8_output()
    install_message_handler()
