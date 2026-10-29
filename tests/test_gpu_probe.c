/* Needs at least one hardware DXGI adapter; returns 77 (skip) otherwise. */
#define COBJMACROS
#include <windows.h>
#include <d3d11.h>
#include <dxgi1_4.h>
#include <stdio.h>
#include "gpu_probe.h"
static int failures;
#define CHECK(x) do { if(!(x)) { printf("FAIL %d: %s\n",__LINE__,#x); ++failures; } } while(0)

static IDXGIAdapter1 *first_hardware_adapter(void) {
    IDXGIFactory1 *f = NULL;
    IDXGIAdapter1 *a = NULL, *found = NULL;
    if (FAILED(CreateDXGIFactory1(&IID_IDXGIFactory1, (void **)&f))) return NULL;
    for (UINT i = 0; !found && IDXGIFactory1_EnumAdapters1(f, i, &a) == S_OK; ++i) {
        DXGI_ADAPTER_DESC1 d;
        if (SUCCEEDED(IDXGIAdapter1_GetDesc1(a, &d)) &&
            !(d.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) && d.VendorId != 0x1414) found = a;
        else IDXGIAdapter1_Release(a);
    }
    IDXGIFactory1_Release(f);
    return found;
}

int main(void) {
    IDXGIAdapter1 *hw = first_hardware_adapter();
    if (!hw) { printf("no hardware adapter: skip\n"); return 77; }
    DXGI_ADAPTER_DESC1 desc;
    IDXGIAdapter1_GetDesc1(hw, &desc);

    /* enumerates_without_attach */
    int n = gpu_probe_enumerate();
    CHECK(n >= 1);
    CHECK(gpu_probe_enumerate() == n); /* idempotent */
    for (int i = 0; i < n; ++i) {
        GpuAdapterInfo info;
        CHECK(gpu_probe_adapter_info(i, &info));
        CHECK(gpu_probe_adapter_present(i));
        CHECK(info.vendor_id != 0x1414);
        CHECK(gpu_probe_find_luid(info.luid_low, info.luid_high) == i);
        void *dx = NULL;
        CHECK(gpu_probe_adapter_dxgi(i, &dx) && dx);
        if (dx) IDXGIAdapter1_Release((IDXGIAdapter1 *)dx);
        printf("adapter %d: %s vendor=0x%04x igpu=%d vdec=%d outputs=%d dedicated=%.0f\n",
               i, info.name, info.vendor_id, info.integrated, info.decode_engines,
               info.outputs, info.dedicated_mib);
    }
    GpuAdapterInfo none;
    CHECK(!gpu_probe_adapter_info(n, &none));
    CHECK(!gpu_probe_adapter_present(n) && !gpu_probe_adapter_present(-1));
    CHECK(gpu_probe_find_luid(0xffffffffu, 0x7fffffff) == -1);

    /* attach_maps_to_enumerated_index */
    ID3D11Device *dev = NULL;
    HRESULT hr = D3D11CreateDevice((IDXGIAdapter *)hw, D3D_DRIVER_TYPE_UNKNOWN, NULL, 0,
                                   NULL, 0, D3D11_SDK_VERSION, &dev, NULL, NULL);
    CHECK(SUCCEEDED(hr));
    if (dev) {
        int idx = gpu_probe_attach(dev);
        CHECK(idx >= 0);
        CHECK(idx == gpu_probe_find_luid(desc.AdapterLuid.LowPart, desc.AdapterLuid.HighPart));
        CHECK(gpu_probe_attach(dev) == idx);
        CHECK(gpu_probe_enumerate() == n);
        ID3D11Device_Release(dev);
    }

    /* available_memory_reads: one DXGI read per adapter, no sampling. */
    for (int i = 0; i < n; ++i) {
        double mib = -1;
        GpuAdapterInfo info;
        gpu_probe_adapter_info(i, &info);
        CHECK(gpu_probe_available_mib(i, &mib));
        printf("adapter %d: available=%.0f MiB\n", i, mib);
        CHECK(mib > 0);
        /* igpu_budget_sane: the shared segment, not the tiny dedicated one */
        if (info.integrated) CHECK(mib > 512);
    }
    double absent = -1;
    CHECK(!gpu_probe_available_mib(n, &absent) && absent == 0);
    gpu_probe_shutdown();
    CHECK(gpu_probe_adapter_info(0, &none) == 0);
    CHECK(!gpu_probe_adapter_present(0));
    IDXGIAdapter1_Release(hw);
    printf("gpu probe failures=%d\n", failures);
    return failures ? 1 : 0;
}
