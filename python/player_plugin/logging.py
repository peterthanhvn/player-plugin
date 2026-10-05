"""Native logging API. Paths and log policy are chosen by the host application."""
import ctypes
import os
from ._native import bind


def set_console_enabled(enabled: bool) -> None:
    bind("player_log_set_console_enabled", (ctypes.c_int,), None, library="core")(int(enabled))


def is_available() -> bool:
    return bool(bind("player_log_is_available", library="core")())


def start_export(path, *, detailed=False, max_bytes=200 * 1024 * 1024) -> None:
    result = bind("player_global_init", library="core")()
    if result < 0:
        raise RuntimeError(f"Cannot initialize player logging: {result}")
    result = bind("player_log_start_export",
                  (ctypes.c_char_p, ctypes.c_int, ctypes.c_uint64),
                  library="core")(os.fspath(path).encode("utf-8"), 48 if detailed else 32, max_bytes)
    if result < 0:
        raise RuntimeError(f"Cannot start player log export: {result}")


def stop_export() -> None:
    bind("player_log_stop_export", restype=None, library="core")()


def wait_for_stop(timeout_ms: int) -> int:
    return bind("player_log_wait_for_stop", (ctypes.c_uint32,), library="core")(timeout_ms)


def state() -> int:
    return bind("player_log_get_state", library="core")()


def dropped_count() -> int:
    return bind("player_log_dropped_count", restype=ctypes.c_uint64, library="core")()
