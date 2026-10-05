#define COBJMACROS
#include <windows.h>
#include <d3d11.h>
#include <dxgi1_4.h>
#include <pdh.h>
#include <pdhmsg.h>
#include <stdlib.h>
#include <stdio.h>
#include <wchar.h>
#include <math.h>
#include <wctype.h>
#include <libavutil/log.h>
#include <libavutil/time.h>
#include "gpu_probe.h"
#include "load_control_config.h"

typedef struct Probe {
    IDXGIAdapter3 *adapter;
    LUID luid;
    GpuSample sample;
} Probe;
static SRWLOCK lock = SRWLOCK_INIT;
static Probe probes[LOAD_GPU_MAX_ADAPTERS];
static int count, baseline;
static PDH_HQUERY query;
static PDH_HCOUNTER counter;
int gpu_probe_attach(void *device) {
    IDXGIDevice *dxgi = NULL;
    IDXGIAdapter *adapter = NULL;
    IDXGIAdapter3 *a3 = NULL;
    DXGI_ADAPTER_DESC desc;
    int found = -1;
    if (!device) return -1;
    if (FAILED(ID3D11Device_QueryInterface((ID3D11Device *)device,
            &IID_IDXGIDevice, (void **)&dxgi))) return -1;
    if (SUCCEEDED(IDXGIDevice_GetAdapter(dxgi, &adapter)) &&
        SUCCEEDED(IDXGIAdapter_GetDesc(adapter, &desc)) &&
        SUCCEEDED(IDXGIAdapter_QueryInterface(adapter, &IID_IDXGIAdapter3,
                                               (void **)&a3))) {
        AcquireSRWLockExclusive(&lock);
        for (int i = 0; i < count; ++i)
            if (probes[i].luid.HighPart == desc.AdapterLuid.HighPart &&
                probes[i].luid.LowPart == desc.AdapterLuid.LowPart) found = i;
        if (found < 0 && count < LOAD_GPU_MAX_ADAPTERS) {
            found = count++;
            probes[found].adapter = a3; a3 = NULL;
            probes[found].luid = desc.AdapterLuid;
        }
        ReleaseSRWLockExclusive(&lock);
    }
    if (a3) IDXGIAdapter3_Release(a3);
    if (adapter) IDXGIAdapter_Release(adapter);
    IDXGIDevice_Release(dxgi);
    return found;
}
void gpu_probe_poll(void) {
    AcquireSRWLockExclusive(&lock);
    int64_t now = (int64_t)GetTickCount64();
    if (!query) {
        if (PdhOpenQueryW(NULL, 0, &query) != ERROR_SUCCESS) query = NULL;
        if (query && PdhAddEnglishCounterW(query,
            L"\\GPU Engine(*)\\Utilization Percentage", 0, &counter) != ERROR_SUCCESS) {
            PdhCloseQuery(query); query = NULL;
        }
        baseline = 0;
    }
    PDH_FMT_COUNTERVALUE_ITEM_W *items = NULL;
    DWORD bytes = 0, n = 0;
    int have = 0;
    if (query && PdhCollectQueryData(query) == ERROR_SUCCESS) {
        if (baseline && PdhGetFormattedCounterArrayW(counter, PDH_FMT_DOUBLE,
                &bytes, &n, NULL) == PDH_MORE_DATA && bytes) {
            items = malloc(bytes);
            if (items && PdhGetFormattedCounterArrayW(counter, PDH_FMT_DOUBLE,
                    &bytes, &n, items) == ERROR_SUCCESS) have = 1;
        }
        baseline = 1;
    } else baseline = 0;
    for (int a = 0; a < count; ++a) {
        GpuSample s = {0};
        s.at_ms = now;
        /* Sum process instances ONLY within the same physical engine.
         * Keep the busiest relevant engine, never sum unrelated engines. */
        double decode[1024] = {0}, render[1024] = {0};
        int seen = 0, malformed = 0, matched = 0;
        wchar_t tag[80];
        swprintf(tag, 80, L"_luid_0x%08x_0x%08x_",
                 (unsigned)probes[a].luid.HighPart, probes[a].luid.LowPart);
        for (DWORD i = 0; have && i < n; ++i) {
            /* Windows counter instance casing differs between providers. */
            for (wchar_t *c = items[i].szName; *c; ++c) *c = towlower(*c);
            if (!wcsstr(items[i].szName, tag)) continue;
            ++matched;
            const wchar_t *engine = wcsstr(items[i].szName, L"_eng_");
            unsigned id;
            if (!engine || swscanf(engine, L"_eng_%u", &id) != 1 || id >= 256) {
                malformed = 1; continue;
            }
            unsigned physical = 0;
            const wchar_t *phys = wcsstr(items[i].szName, L"_phys_");
            if (!phys || swscanf(phys, L"_phys_%u", &physical) != 1 || physical >= 4) {
                malformed = 1; continue;
            }
            id += physical * 256;
            PDH_FMT_COUNTERVALUE v = items[i].FmtValue;
            if (v.CStatus != PDH_CSTATUS_VALID_DATA &&
                v.CStatus != PDH_CSTATUS_NEW_DATA) continue;
            if (!isfinite(v.doubleValue) || v.doubleValue < 0) continue;
            seen = 1;
            if (wcsstr(items[i].szName, L"engtype_videodecode"))
                decode[id] += v.doubleValue;
            else if (wcsstr(items[i].szName, L"engtype_3d") ||
                     wcsstr(items[i].szName, L"engtype_videoprocessing") ||
                     wcsstr(items[i].szName, L"engtype_copy") ||
                     wcsstr(items[i].szName, L"engtype_compute"))
                render[id] += v.doubleValue;
        }
        for (int e = 0; e < 1024; ++e) {
            if (decode[e] > s.decode_pct) s.decode_pct = decode[e];
            if (render[e] > s.render_pct) s.render_pct = render[e];
        }
        DXGI_QUERY_VIDEO_MEMORY_INFO mem;
        if (SUCCEEDED(IDXGIAdapter3_QueryVideoMemoryInfo(probes[a].adapter, 0,
                  DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &mem))) {
            s.used_mib = mem.CurrentUsage / 1048576.0;
            s.budget_mib = mem.Budget / 1048576.0;
            s.valid = have && seen && !malformed && mem.Budget > 0;
        }
        if (s.valid != probes[a].sample.valid || !probes[a].sample.at_ms)
            av_log(NULL, AV_LOG_INFO, "[load-control] PROBE adapter=%d valid=%d have=%d instances=%lu matched=%d seen=%d malformed=%d\n",
                   a, s.valid, have, (unsigned long)n, matched, seen, malformed);
        probes[a].sample = s;
    }
    free(items);
    ReleaseSRWLockExclusive(&lock);
}
int gpu_probe_get(int adapter, GpuSample *out) {
    int ok = 0;
    AcquireSRWLockShared(&lock);
    if (adapter >= 0 && adapter < count) {
        *out = probes[adapter].sample; ok = 1;
    }
    ReleaseSRWLockShared(&lock);
    return ok;
}
void gpu_probe_shutdown(void) {
    AcquireSRWLockExclusive(&lock);
    if (query) PdhCloseQuery(query);
    query = NULL; counter = NULL; baseline = 0;
    for (int i = 0; i < count; ++i) IDXGIAdapter3_Release(probes[i].adapter);
    count = 0;
    ReleaseSRWLockExclusive(&lock);
}
