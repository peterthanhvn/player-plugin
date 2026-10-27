"""List DXGI adapters (index, vendor, LUID, name) with ctypes.

DXGI enumeration order follows the primary display, so the bench never
hard-codes an adapter index or a LUID: run.ps1 asks this module which index
belongs to a vendor right before each run, and bench.py maps PDH counter
instances (keyed by LUID) back to vendors with it.

    python adapters.py            -> one line per adapter
    python adapters.py intel      -> prints the DXGI index of that vendor
"""
from __future__ import annotations
import ctypes
import ctypes.wintypes as wt
import sys

VENDORS = {0x8086: "intel", 0x10DE: "nvidia", 0x1002: "amd", 0x1414: "microsoft"}
DXGI_ADAPTER_FLAG_SOFTWARE = 2
DXGI_ERROR_NOT_FOUND = 0x887A0002


class GUID(ctypes.Structure):
    _fields_ = [("d1", wt.DWORD), ("d2", wt.WORD), ("d3", wt.WORD), ("d4", ctypes.c_ubyte * 8)]


class LUID(ctypes.Structure):
    _fields_ = [("LowPart", wt.DWORD), ("HighPart", wt.LONG)]


class DXGI_OUTPUT_DESC(ctypes.Structure):
    _fields_ = [("DeviceName", wt.WCHAR * 32), ("DesktopCoordinates", wt.RECT), ("AttachedToDesktop", wt.BOOL),
                ("Rotation", wt.UINT), ("Monitor", wt.HMONITOR)]

class DXGI_ADAPTER_DESC1(ctypes.Structure):
    _fields_ = [("Description", wt.WCHAR * 128), ("VendorId", wt.UINT), ("DeviceId", wt.UINT),
                ("SubSysId", wt.UINT), ("Revision", wt.UINT),
                ("DedicatedVideoMemory", ctypes.c_size_t), ("DedicatedSystemMemory", ctypes.c_size_t),
                ("SharedSystemMemory", ctypes.c_size_t), ("AdapterLuid", LUID), ("Flags", wt.UINT)]


IID_IDXGIFactory1 = GUID(0x770AAE78, 0xF26F, 0x4DBA, (ctypes.c_ubyte * 8)(0xA8, 0x29, 0x25, 0x3C, 0x83, 0xD1, 0xB3, 0x87))


def _method(obj, index, restype, *argtypes):
    vtbl = ctypes.cast(obj, ctypes.POINTER(ctypes.POINTER(ctypes.c_void_p))).contents
    return ctypes.WINFUNCTYPE(restype, ctypes.c_void_p, *argtypes)(vtbl[index])


def _release(obj):
    _method(obj, 2, wt.ULONG)(obj)


def _outputs(adapter) -> list[dict]:
    # IDXGIAdapter::EnumOutputs (vtable 7) -> IDXGIOutput::GetDesc (vtable 7): the monitors this
    # adapter scans out, with their desktop rectangle (virtual-desktop coordinates, physical px).
    out = []
    enum = _method(adapter, 7, ctypes.c_long, wt.UINT, ctypes.POINTER(ctypes.c_void_p))
    j = 0
    while True:
        output = ctypes.c_void_p()
        if enum(adapter, j, ctypes.byref(output)) != 0:
            break
        d = DXGI_OUTPUT_DESC()
        _method(output, 7, ctypes.c_long, ctypes.POINTER(DXGI_OUTPUT_DESC))(output, ctypes.byref(d))
        _release(output)
        r = d.DesktopCoordinates
        out.append(dict(device=d.DeviceName, rect=[r.left, r.top, r.right, r.bottom],
                        attached=bool(d.AttachedToDesktop)))
        j += 1
    return out

def output_rect(vendor: str) -> list[int]:
    """Desktop rectangle of the first monitor driven by this vendor's adapter."""
    for a in list_adapters():
        if a["vendor"] == vendor.lower() and a["outputs"]:
            return a["outputs"][0]["rect"]
    raise LookupError(f"no monitor on a {vendor!r} adapter")

def list_adapters(include_software: bool = False) -> list[dict]:
    factory = ctypes.c_void_p()
    hr = ctypes.windll.dxgi.CreateDXGIFactory1(ctypes.byref(IID_IDXGIFactory1), ctypes.byref(factory))
    if hr != 0:
        raise OSError(f"CreateDXGIFactory1 failed hr=0x{hr & 0xFFFFFFFF:08x}")
    out = []
    try:
        enum1 = _method(factory, 12, ctypes.c_long, wt.UINT, ctypes.POINTER(ctypes.c_void_p))
        i = 0
        while True:
            adapter = ctypes.c_void_p()
            hr = enum1(factory, i, ctypes.byref(adapter))
            if (hr & 0xFFFFFFFF) == DXGI_ERROR_NOT_FOUND:
                break
            if hr != 0:
                raise OSError(f"EnumAdapters1({i}) hr=0x{hr & 0xFFFFFFFF:08x}")
            desc = DXGI_ADAPTER_DESC1()
            _method(adapter, 10, ctypes.c_long, ctypes.POINTER(DXGI_ADAPTER_DESC1))(adapter, ctypes.byref(desc))
            outputs = _outputs(adapter)
            _release(adapter)
            if include_software or not (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE):
                luid = desc.AdapterLuid
                out.append(dict(index=i, vendor=VENDORS.get(desc.VendorId, f"0x{desc.VendorId:04x}"),
                                vendor_id=desc.VendorId, name=desc.Description,
                                luid_high=luid.HighPart & 0xFFFFFFFF, luid_low=luid.LowPart,
                                # PDH instance names spell the LUID as luid_0xHHHHHHHH_0xLLLLLLLL
                                pdh_luid=f"0x{luid.HighPart & 0xFFFFFFFF:08x}_0x{luid.LowPart:08x}",
                                dedicated_mb=desc.DedicatedVideoMemory // 1048576, outputs=outputs))
            i += 1
    finally:
        _release(factory)
    return out


def index_of(vendor: str) -> int:
    for a in list_adapters():
        if a["vendor"] == vendor.lower():
            return a["index"]
    raise LookupError(f"no DXGI adapter from vendor {vendor!r}")


def vendor_by_pdh_luid() -> dict[str, str]:
    return {a["pdh_luid"]: a["vendor"] for a in list_adapters()}


if __name__ == "__main__":
    if len(sys.argv) > 1:
        print(index_of(sys.argv[1]))
    else:
        for a in list_adapters():
            print(f"{a['index']} {a['vendor']} luid={a['pdh_luid']} dedicated={a['dedicated_mb']}MiB {a['name']} "
                  + " ".join(f"{o['device']}{o['rect']}" for o in a["outputs"]))
