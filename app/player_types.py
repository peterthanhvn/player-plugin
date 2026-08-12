"""Python mirrors of the public enum ABI in core/player/include/player.h."""

from enum import IntEnum


class PlayerState(IntEnum):
    PLAYER_STATE_IDLE = 0
    PLAYER_STATE_OPENING = 1
    PLAYER_STATE_SWITCHING = 2
    PLAYER_STATE_PLAYING = 3
    PLAYER_STATE_PAUSED = 4
    PLAYER_STATE_STOPPED = 5
    PLAYER_STATE_NODATA = 6
    PLAYER_STATE_ERROR = 7
    PLAYER_STATE_EOF = 8


class PlayerSourceType(IntEnum):
    PLAYER_SOURCE_AUTO = 0
    PLAYER_SOURCE_AVFORMAT = 1
    PLAYER_SOURCE_CLIENT = 2


class URLSourceType(IntEnum):
    URL_SOURCE_AUTO = 0
    URL_SOURCE_LIVE = 1
    URL_SOURCE_VIDEOPLAYBACK = 2


class PlayerDecodeMode(IntEnum):
    PLAYER_DECODE_MODE_AUTO = 0
    PLAYER_DECODE_MODE_HARDWARE_ONLY = 1
    PLAYER_DECODE_MODE_SOFTWARE_ONLY = 2


def enum_value(enum_type: type[IntEnum], value, default: IntEnum) -> int:
    """Validate an external integer and return a QVariant-friendly int."""
    try:
        if isinstance(value, str):
            return int(enum_type[value])
        return int(enum_type(value))
    except (KeyError, TypeError, ValueError):
        print(f"invalid {enum_type.__name__} value {value!r}; using {default.name}")
        return int(default)
