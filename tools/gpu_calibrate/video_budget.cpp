#include "video_budget.h"

#define NOMINMAX
#include <windows.h>
#include <d3d11.h>
#include <dxgi1_2.h>

#include <cstdio>
#include <vector>

namespace gvb {
namespace {

template <typename T> void rel(T *&p) {
    if (p) {
        p->Release();
        p = nullptr;
    }
}

std::string hrText(const char *what, HRESULT hr) {
    char b[96];
    std::snprintf(b, sizeof b, "%s hr=0x%08lx", what, (unsigned long)hr);
    return b;
}

constexpr wchar_t kClass[] = L"gpu_calibrate_video_budget";
constexpr int kRoundsPerObject = 4; /* the removal shows on the first Present */

HWND hiddenWindow(int x, int y) {
    static ATOM atom = 0;
    HINSTANCE inst = GetModuleHandleW(nullptr);
    if (!atom) {
        WNDCLASSW wc = {};
        wc.lpfnWndProc = DefWindowProcW;
        wc.hInstance = inst;
        wc.lpszClassName = kClass;
        atom = RegisterClassW(&wc);
    }
    /* Never shown, so the field machine sees nothing on screen. Its position
     * still decides which GPU scans out its swap chain (measured): placed just
     * inside the chosen monitor's top-left corner. */
    return CreateWindowW(kClass, L"gpu_calibrate", WS_OVERLAPPEDWINDOW, x + 16, y + 16, 64, 64,
                         nullptr, nullptr, inst, nullptr);
}

void pump() {
    MSG m;
    while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE))
        DispatchMessageW(&m);
}

}  // namespace

std::vector<Monitor> monitors() {
    std::vector<Monitor> out;
    IDXGIFactory1 *f = nullptr;
    if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&f))))
        return out;
    IDXGIAdapter1 *a = nullptr;
    for (UINT i = 0; f->EnumAdapters1(i, &a) != DXGI_ERROR_NOT_FOUND; ++i) {
        DXGI_ADAPTER_DESC1 ad = {};
        a->GetDesc1(&ad);
        IDXGIOutput *o = nullptr;
        for (UINT k = 0; a->EnumOutputs(k, &o) != DXGI_ERROR_NOT_FOUND; ++k) {
            DXGI_OUTPUT_DESC od = {};
            if (SUCCEEDED(o->GetDesc(&od)) && od.AttachedToDesktop) {
                Monitor m;
                m.x = od.DesktopCoordinates.left;
                m.y = od.DesktopCoordinates.top;
                m.luidLow = ad.AdapterLuid.LowPart;
                m.luidHigh = ad.AdapterLuid.HighPart;
                out.push_back(m);
            }
            o->Release();
        }
        a->Release();
    }
    f->Release();
    return out;
}

Result measure(IDXGIAdapter1 *adapter, Placement placement, const std::vector<Monitor> &mons,
               int maxObjects) {
    Result r;
    ID3D11Device *dev = nullptr;
    ID3D11DeviceContext *ctx = nullptr;
    ID3D11VideoDevice *vdev = nullptr;
    IDXGIFactory2 *factory = nullptr;
    IDXGISwapChain1 *chain = nullptr;
    std::vector<ID3D11VideoProcessorEnumerator *> enums;
    std::vector<ID3D11VideoProcessor *> procs;
    HWND wnd = nullptr;
    do {
        if (!adapter || maxObjects < 1) {
            r.error = "no adapter";
            break;
        }
        DXGI_ADAPTER_DESC1 ad = {};
        adapter->GetDesc1(&ad);
        const Spot spot = pickSpot(mons, ad.AdapterLuid.LowPart, ad.AdapterLuid.HighPart, placement);
        if (!spot.found) {
            r.noMonitor = true;
            break;
        }
        HRESULT hr = D3D11CreateDevice(adapter, D3D_DRIVER_TYPE_UNKNOWN, nullptr,
                                       D3D11_CREATE_DEVICE_VIDEO_SUPPORT |
                                           D3D11_CREATE_DEVICE_BGRA_SUPPORT,
                                       nullptr, 0, D3D11_SDK_VERSION, &dev, nullptr, &ctx);
        if (FAILED(hr)) {
            r.error = hrText("D3D11CreateDevice", hr);
            break;
        }
        if (FAILED(hr = dev->QueryInterface(IID_PPV_ARGS(&vdev)))) {
            r.error = hrText("no ID3D11VideoDevice", hr);
            break;
        }
        if (!(wnd = hiddenWindow(spot.x, spot.y))) {
            r.error = "CreateWindow failed";
            break;
        }
        if (FAILED(hr = adapter->GetParent(IID_PPV_ARGS(&factory)))) {
            r.error = hrText("IDXGIFactory2", hr);
            break;
        }
        DXGI_SWAP_CHAIN_DESC1 sd = {};
        sd.Width = 64;
        sd.Height = 64;
        sd.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        sd.SampleDesc.Count = 1;
        sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        sd.BufferCount = 2;
        sd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
        if (FAILED(hr = factory->CreateSwapChainForHwnd(dev, wnd, &sd, nullptr, nullptr, &chain))) {
            r.error = hrText("CreateSwapChainForHwnd", hr);
            break;
        }
        r.ran = true;
        D3D11_VIDEO_PROCESSOR_CONTENT_DESC cd = {};
        cd.InputFrameFormat = D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE;
        cd.InputWidth = 1920;
        cd.InputHeight = 1080;
        cd.OutputWidth = 480;
        cd.OutputHeight = 270;
        cd.Usage = D3D11_VIDEO_USAGE_PLAYBACK_NORMAL;
        for (int n = 1; n <= maxObjects; ++n) {
            ID3D11VideoProcessorEnumerator *en = nullptr;
            ID3D11VideoProcessor *vp = nullptr;
            hr = vdev->CreateVideoProcessorEnumerator(&cd, &en);
            if (SUCCEEDED(hr))
                hr = vdev->CreateVideoProcessor(en, 0, &vp);
            if (FAILED(hr)) {
                /* Refused up front (e.g. out of memory): not the silent removal. */
                rel(en);
                r.stop = hrText("video processor creation refused", hr);
                break;
            }
            enums.push_back(en);
            procs.push_back(vp);
            HRESULT removed = S_OK;
            for (int k = 0; k < kRoundsPerObject && SUCCEEDED(removed); ++k) {
                HRESULT p = chain->Present(0, 0);
                removed = dev->GetDeviceRemovedReason();
                if (FAILED(p) && SUCCEEDED(removed))
                    removed = p;
                pump();
            }
            if (FAILED(removed)) {
                r.removedAt = n;
                r.hr = (unsigned long)removed;
                break;
            }
            r.tested = n;
        }
    } while (false);
    for (auto *&p : procs)
        rel(p);
    for (auto *&e : enums)
        rel(e);
    rel(chain);
    rel(factory);
    rel(vdev);
    rel(ctx);
    rel(dev);
    if (wnd)
        DestroyWindow(wnd);
    return r;
}

}  // namespace gvb
