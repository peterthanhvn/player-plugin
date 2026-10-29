#define COBJMACROS
#include <windows.h>
#include <winternl.h>
#include <d3d11.h>
#include <dxgi1_4.h>
#include <d3dkmthk.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <libavutil/log.h>
#include "gpu_probe.h"
#include "gpu_counters.h"
#include "load_control_config.h"

#define GPU_PROBE_IGPU_DEDICATED_MIB 512.0
#define GPU_PROBE_MAX_NODES 64

typedef struct Probe {
    IDXGIAdapter3 *adapter;  /* NULL once the adapter vanished (hot-unplug, driver gone) */
    LUID luid;
    GpuAdapterInfo info;
    int logged;
} Probe;
/* lock guards every static below. Exclusive for enumeration/shutdown,
 * shared for readers. DXGI/D3DKMT never call back into this file. */
static SRWLOCK lock = SRWLOCK_INIT;
static Probe probes[LOAD_GPU_MAX_ADAPTERS];
static int count;
static IDXGIFactory1 *factory;  /* factory of the last enumeration (IsCurrent check) */
static int stale;               /* a DXGI call failed: re-enumerate on next use */
static int overflow_logged;     /* more than LOAD_GPU_MAX_ADAPTERS adapters: logged once */
/* Negative cache for attach: LUIDs that enumeration does not list (WARP,
 * Microsoft Basic Render, software, overflow). Cleared with each factory
 * generation, so such a device costs one re-enumeration per generation
 * instead of one per attach. */
#define GPU_PROBE_IGNORED_MAX 8
static LUID ignored[GPU_PROBE_IGNORED_MAX];
static int ignored_count;

/* Number of VIDEO_DECODE nodes; any D3DKMT failure yields 0 (blocks nothing). */
static int count_decode_engines(LUID luid) {
    D3DKMT_OPENADAPTERFROMLUID open;
    int engines = 0;
    memset(&open, 0, sizeof(open));
    open.AdapterLuid = luid;
    if (D3DKMTOpenAdapterFromLuid(&open) != 0) return 0;
    for (UINT node = 0; node < GPU_PROBE_MAX_NODES; ++node) {
        D3DKMT_NODEMETADATA meta;
        D3DKMT_QUERYADAPTERINFO q;
        memset(&meta, 0, sizeof(meta));
        memset(&q, 0, sizeof(q));
        meta.NodeOrdinalAndAdapterIndex = node; /* high word 0: physical adapter 0 */
        q.hAdapter = open.hAdapter;
        q.Type = KMTQAITYPE_NODEMETADATA;
        q.pPrivateDriverData = &meta;
        q.PrivateDriverDataSize = sizeof(meta);
        if (D3DKMTQueryAdapterInfo(&q) != 0) break;
        if (meta.NodeData.EngineType == DXGK_ENGINE_TYPE_VIDEO_DECODE) ++engines;
    }
    D3DKMT_CLOSEADAPTER close;
    close.hAdapter = open.hAdapter;
    D3DKMTCloseAdapter(&close);
    return engines;
}

static int find_locked(LUID luid) {
    for (int i = 0; i < count; ++i)
        if (probes[i].luid.LowPart == luid.LowPart && probes[i].luid.HighPart == luid.HighPart)
            return i;
    return -1;
}

static void describe(IDXGIAdapter1 *a, const DXGI_ADAPTER_DESC1 *d, GpuAdapterInfo *info) {
    IDXGIOutput *out = NULL;
    memset(info, 0, sizeof(*info));
    info->luid_low = d->AdapterLuid.LowPart;
    info->luid_high = d->AdapterLuid.HighPart;
    info->vendor_id = d->VendorId;
    info->device_id = d->DeviceId;
    info->subsys_id = d->SubSysId;
    info->dedicated_mib = d->DedicatedVideoMemory / 1048576.0;
    info->shared_mib = d->SharedSystemMemory / 1048576.0;
    info->integrated = info->dedicated_mib < GPU_PROBE_IGPU_DEDICATED_MIB;
    info->decode_engines = count_decode_engines(d->AdapterLuid);
    while (info->outputs < 64 &&
           IDXGIAdapter1_EnumOutputs(a, (UINT)info->outputs, &out) == S_OK) {
        IDXGIOutput_Release(out);
        ++info->outputs;
    }
    if (!WideCharToMultiByte(CP_UTF8, 0, d->Description, -1, info->name,
                             (int)sizeof(info->name), NULL, NULL))
        info->name[0] = 0;
}

/* Caller holds the lock (shared is enough). bench.py and the SDK README parse
 * this exact format. */
static void log_probe(int idx) {
    const GpuAdapterInfo *i = &probes[idx].info;
    av_log(NULL, AV_LOG_INFO,
        "[gpu-probe] adapter=%d luid=0x%08x:%08x vendor=0x%04x igpu=%d vdec_engines=%d name=%s\n",
        idx, (unsigned)i->luid_high, i->luid_low, i->vendor_id,
        i->integrated, i->decode_engines, i->name);
}

/* Caller holds the exclusive lock. Existing indexes never move: a known LUID
 * gets a fresh IDXGIAdapter3 (old objects go stale after a driver reset), a
 * vanished LUID keeps its slot with adapter=NULL, a new LUID is appended. */
static int enumerate_locked(void) {
    IDXGIFactory1 *f = NULL;
    IDXGIAdapter1 *a = NULL;
    int present[LOAD_GPU_MAX_ADAPTERS] = {0};
    if (FAILED(CreateDXGIFactory1(&IID_IDXGIFactory1, (void **)&f))) {
        stale = 1;
        return count;
    }
    for (UINT i = 0; IDXGIFactory1_EnumAdapters1(f, i, &a) == S_OK; ++i) {
        DXGI_ADAPTER_DESC1 d;
        IDXGIAdapter3 *a3 = NULL;
        if (SUCCEEDED(IDXGIAdapter1_GetDesc1(a, &d)) &&
            !(d.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) && d.VendorId != 0x1414 &&
            SUCCEEDED(IDXGIAdapter1_QueryInterface(a, &IID_IDXGIAdapter3, (void **)&a3))) {
            int idx = find_locked(d.AdapterLuid);
            if (idx < 0 && count >= LOAD_GPU_MAX_ADAPTERS && !overflow_logged) {
                av_log(NULL, AV_LOG_WARNING,
                    "[gpu-probe] more than %d adapters; extra adapters are ignored\n",
                    LOAD_GPU_MAX_ADAPTERS);
                overflow_logged = 1;
            }
            if (idx < 0 && count < LOAD_GPU_MAX_ADAPTERS) {
                idx = count++;
                memset(&probes[idx], 0, sizeof(probes[idx]));
                probes[idx].luid = d.AdapterLuid;
            }
            if (idx >= 0) {
                Probe *p = &probes[idx];
                if (p->adapter) IDXGIAdapter3_Release(p->adapter);
                p->adapter = a3; a3 = NULL;
                describe(a, &d, &p->info);
                present[idx] = 1;
                if (!p->logged) {
                    log_probe(idx);
                    p->logged = 1;
                }
            }
            if (a3) IDXGIAdapter3_Release(a3);
        }
        IDXGIAdapter1_Release(a);
    }
    for (int i = 0; i < count; ++i)
        if (!present[i] && probes[i].adapter) {
            av_log(NULL, AV_LOG_WARNING, "[gpu-probe] adapter=%d removed\n", i);
            IDXGIAdapter3_Release(probes[i].adapter);
            probes[i].adapter = NULL;
            probes[i].logged = 0; /* print PROBE again if it comes back */
        }
    if (factory) IDXGIFactory1_Release(factory);
    factory = f;
    stale = 0;
    ignored_count = 0; /* new factory generation */
    return count;
}

static int needs_enumerate_locked(void) {
    return stale || !factory || !IDXGIFactory1_IsCurrent(factory);
}

int gpu_probe_enumerate(void) {
    int n;
    AcquireSRWLockExclusive(&lock);
    n = needs_enumerate_locked() ? enumerate_locked() : count;
    ReleaseSRWLockExclusive(&lock);
    return n;
}

int gpu_probe_adapter_info(int adapter, GpuAdapterInfo *out) {
    int ok = 0;
    AcquireSRWLockShared(&lock);
    if (adapter >= 0 && adapter < count && probes[adapter].adapter) {
        *out = probes[adapter].info; ok = 1;
    }
    ReleaseSRWLockShared(&lock);
    return ok;
}

int gpu_probe_adapter_present(int adapter) {
    int ok;
    AcquireSRWLockShared(&lock);
    ok = adapter >= 0 && adapter < count && probes[adapter].adapter != NULL;
    ReleaseSRWLockShared(&lock);
    return ok;
}

int gpu_probe_adapter_dxgi(int adapter, void **dxgi_adapter1) {
    int ok = 0;
    *dxgi_adapter1 = NULL;
    AcquireSRWLockShared(&lock);
    if (adapter >= 0 && adapter < count && probes[adapter].adapter) {
        IDXGIAdapter3_AddRef(probes[adapter].adapter);
        *dxgi_adapter1 = probes[adapter].adapter; /* IDXGIAdapter3 derives from IDXGIAdapter1 */
        ok = 1;
    }
    ReleaseSRWLockShared(&lock);
    return ok;
}

int gpu_probe_find_luid(uint32_t luid_low, int32_t luid_high) {
    LUID luid;
    int idx;
    luid.LowPart = luid_low; luid.HighPart = luid_high;
    AcquireSRWLockShared(&lock);
    idx = find_locked(luid);
    if (idx >= 0 && !probes[idx].adapter) idx = -1;
    ReleaseSRWLockShared(&lock);
    return idx;
}

int gpu_probe_attach(void *device) {
    IDXGIDevice *dxgi = NULL;
    IDXGIAdapter *adapter = NULL;
    DXGI_ADAPTER_DESC desc;
    int found = -1;
    if (!device) return -1;
    if (FAILED(ID3D11Device_QueryInterface((ID3D11Device *)device,
            &IID_IDXGIDevice, (void **)&dxgi))) return -1;
    if (SUCCEEDED(IDXGIDevice_GetAdapter(dxgi, &adapter)) &&
        SUCCEEDED(IDXGIAdapter_GetDesc(adapter, &desc))) {
        AcquireSRWLockExclusive(&lock);
        if (needs_enumerate_locked()) enumerate_locked();
        found = find_locked(desc.AdapterLuid);
        int skip = 0;
        for (int i = 0; found < 0 && i < ignored_count; ++i)
            skip |= ignored[i].LowPart == desc.AdapterLuid.LowPart &&
                    ignored[i].HighPart == desc.AdapterLuid.HighPart;
        if (found < 0 && !skip) { /* device on an adapter not seen yet (hot-plug) */
            enumerate_locked();
            found = find_locked(desc.AdapterLuid);
            if (found < 0 && ignored_count < GPU_PROBE_IGNORED_MAX)
                ignored[ignored_count++] = desc.AdapterLuid;
        }
        if (found >= 0 && !probes[found].adapter) found = -1;
        ReleaseSRWLockExclusive(&lock);
    }
    if (adapter) IDXGIAdapter_Release(adapter);
    IDXGIDevice_Release(dxgi);
    return found;
}

void gpu_probe_log_adapters(void) {
    AcquireSRWLockShared(&lock);
    for (int i = 0; i < count; ++i)
        if (probes[i].adapter) log_probe(i);
    ReleaseSRWLockShared(&lock);
}

int gpu_probe_available_mib(int adapter, double *mib) {
    int ok = 0;
    *mib = 0;
    AcquireSRWLockShared(&lock);
    if (adapter >= 0 && adapter < count && probes[adapter].adapter) {
        Probe *p = &probes[adapter];
        DXGI_QUERY_VIDEO_MEMORY_INFO local, non_local;
        if (SUCCEEDED(IDXGIAdapter3_QueryVideoMemoryInfo(p->adapter, 0,
                DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &local))) {
            GpuMemorySegment ls = {local.Budget, local.CurrentUsage};
            GpuMemorySegment ns = {0, 0};
            double used, budget;
            if (SUCCEEDED(IDXGIAdapter3_QueryVideoMemoryInfo(p->adapter, 0,
                    DXGI_MEMORY_SEGMENT_GROUP_NON_LOCAL, &non_local))) {
                ns.budget = non_local.Budget; ns.usage = non_local.CurrentUsage;
            }
            gpu_memory_pick(p->info.integrated, ls, ns, &used, &budget);
            *mib = budget > used ? budget - used : 0;
            ok = 1;
        }
    }
    ReleaseSRWLockShared(&lock);
    return ok;
}

int gpu_probe_dxgi_index(uint32_t luid_low, int32_t luid_high) {
    /* A fresh factory, independent of the probe state: Qt enumerates its own
     * factory with no filtering, so the software adapter counts here too. */
    IDXGIFactory1 *f = NULL;
    IDXGIAdapter1 *a = NULL;
    int found = -1;
    if (FAILED(CreateDXGIFactory1(&IID_IDXGIFactory1, (void **)&f))) return -1;
    for (UINT i = 0; found < 0 && IDXGIFactory1_EnumAdapters1(f, i, &a) == S_OK; ++i) {
        DXGI_ADAPTER_DESC1 d;
        if (SUCCEEDED(IDXGIAdapter1_GetDesc1(a, &d)) && d.AdapterLuid.LowPart == luid_low &&
            d.AdapterLuid.HighPart == luid_high)
            found = (int)i;
        IDXGIAdapter1_Release(a);
    }
    IDXGIFactory1_Release(f);
    return found;
}

void gpu_probe_shutdown(void) {
    AcquireSRWLockExclusive(&lock);
    for (int i = 0; i < count; ++i)
        if (probes[i].adapter) IDXGIAdapter3_Release(probes[i].adapter);
    memset(probes, 0, sizeof(probes));
    count = 0;
    if (factory) IDXGIFactory1_Release(factory);
    factory = NULL; stale = 0; ignored_count = 0; overflow_logged = 0;
    ReleaseSRWLockExclusive(&lock);
}
