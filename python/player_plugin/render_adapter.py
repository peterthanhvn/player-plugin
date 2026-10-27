"""Qt's render GPU on multi-GPU machines.

The native core chooses it once per process during player_global_init: on two
or more GPUs it sets QT_D3D_ADAPTER_INDEX to the adapter with the most
video-decode engines, unless QT_D3D_ADAPTER_INDEX is already set or
PLAYER_RENDER_ADAPTER says "off" / names a LUID ("0x<high>:0x<low>"). The QML
plugin runs that init when prepare() loads it (or, for C++ hosts, from the
QCoreApplication constructor), before Qt creates its render device, so hosts
need no call.

status() reports what was chosen. Nothing here raises.
"""
import ctypes
import logging
from typing import NamedTuple
from ._native import bind

_log = logging.getLogger(__name__)
# What bind/prepare raise when the SDK cannot load: Qt ABI mismatch, incomplete
# package, unsupported CPU (RuntimeError), player.dll load failure (OSError),
# an older player.dll without the export (AttributeError/RuntimeError).
_NATIVE_ERRORS = (OSError, RuntimeError, AttributeError)

# PlayerRenderAdapterReason order (player_types.h).
REASONS = ("none", "preset", "off", "override", "recommended", "single-gpu", "error")

class _Status(ctypes.Structure):
    _fields_ = [("luid_low", ctypes.c_uint32), ("luid_high", ctypes.c_int32),
                ("dxgi_index", ctypes.c_int), ("reason", ctypes.c_int),
                ("in_time", ctypes.c_int), ("applied", ctypes.c_int)]

class RenderAdapterStatus(NamedTuple):
    luid: tuple[int, int] | None   # (luid_low, luid_high); None when nothing was chosen
    dxgi_index: int                # QT_D3D_ADAPTER_INDEX in effect, -1 if none
    reason: str                    # one of REASONS
    in_time: bool | None           # False: Qt had already created its render device;
                                   # None: not checked (init ran without the plugin's check)
    applied: bool                  # True: this process set QT_D3D_ADAPTER_INDEX (with
                                   # in_time None this is best effort, not a guarantee)

def status() -> RenderAdapterStatus | None:
    """What the core chose, or None before player_global_init / on failure."""
    try:
        raw = _Status()
        result = bind("player_render_adapter_status", (ctypes.POINTER(_Status),),
                      library="core")(ctypes.byref(raw))
    except _NATIVE_ERRORS as exc:
        _log.warning("render adapter: native status unavailable: %s", exc)
        return None
    if result != 0:
        return None
    luid = (raw.luid_low, raw.luid_high) if raw.luid_low or raw.luid_high else None
    reason = REASONS[raw.reason] if 0 <= raw.reason < len(REASONS) else str(raw.reason)
    in_time = None if raw.in_time < 0 else bool(raw.in_time)
    return RenderAdapterStatus(luid, raw.dxgi_index, reason, in_time, bool(raw.applied))

def graphics_device_for(luid: tuple[int, int]):
    """QQuickGraphicsDevice for QQuickWindow/QQuickView users. Has no effect on
    QQuickWidget, which only follows QT_D3D_ADAPTER_INDEX. None on failure.

    Qt gives QT_D3D_ADAPTER_INDEX precedence over the adapter LUID passed to
    fromAdapter (QRhiD3D11::create), and the core sets that variable when the
    plugin loads. A host that picks its device here must therefore set
    PLAYER_RENDER_ADAPTER=off, or PLAYER_RENDER_ADAPTER to this same LUID,
    before the plugin loads; otherwise the LUID is silently ignored. A
    warning is logged when the core applied a different adapter."""
    try:
        from PySide6.QtQuick import QQuickGraphicsDevice
        device = QQuickGraphicsDevice.fromAdapter(luid[0], luid[1])
    except (ImportError,) + _NATIVE_ERRORS as exc:
        _log.warning("render adapter: no graphics device for %s: %s", luid, exc)
        return None
    current = status()
    if current and current.applied and current.luid != tuple(luid):
        _log.warning(
            "render adapter: QT_D3D_ADAPTER_INDEX=%d (luid %s) takes precedence over "
            "fromAdapter(%s); set PLAYER_RENDER_ADAPTER=off or to this LUID before "
            "the plugin loads", current.dxgi_index, current.luid, tuple(luid))
    return device
