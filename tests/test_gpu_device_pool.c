/* Needs at least one hardware DXGI adapter; returns 77 (skip) otherwise. */
#define COBJMACROS
#include <windows.h>
#include <d3d11.h>
#include <dxgi1_4.h>
#include <stdio.h>
#include <libavutil/hwcontext.h>
#include <libavutil/hwcontext_d3d11va.h>
#include "gpu_probe.h"
#include "gpu_device_pool.h"
static int failures;
#define CHECK(x) do { if(!(x)) { printf("FAIL %d: %s\n",__LINE__,#x); ++failures; } } while(0)

static ID3D11Device *device_of(AVBufferRef *ref) {
    AVHWDeviceContext *base = (AVHWDeviceContext *)ref->data;
    return ((AVD3D11VADeviceContext *)base->hwctx)->device;
}

static int device_on_luid(ID3D11Device *dev, const GpuAdapterInfo *info) {
    IDXGIDevice *dxgi = NULL;
    IDXGIAdapter *adapter = NULL;
    DXGI_ADAPTER_DESC desc;
    int same = 0;
    if (FAILED(ID3D11Device_QueryInterface(dev, &IID_IDXGIDevice, (void **)&dxgi))) return 0;
    if (SUCCEEDED(IDXGIDevice_GetAdapter(dxgi, &adapter)) &&
        SUCCEEDED(IDXGIAdapter_GetDesc(adapter, &desc)))
        same = desc.AdapterLuid.LowPart == info->luid_low &&
               desc.AdapterLuid.HighPart == info->luid_high;
    if (adapter) IDXGIAdapter_Release(adapter);
    IDXGIDevice_Release(dxgi);
    return same;
}

static HANDLE go;
static uint32_t burst_mask[16];
static DWORD WINAPI burst_query(void *arg) {
    WaitForSingleObject(go, INFINITE);
    *(uint32_t *)arg = gpu_device_pool_codec_mask(AV_CODEC_ID_HEVC, AV_PROFILE_HEVC_MAIN, 8, 3840, 2160);
    return 0;
}

int main(void) {
    int n = gpu_probe_enumerate();
    if (n < 1) { printf("no hardware adapter: skip\n"); return 77; }

    /* acquire_is_cached_per_adapter */
    for (int i = 0; i < n; ++i) {
        GpuAdapterInfo info;
        AVBufferRef *a = NULL, *b = NULL;
        if (!gpu_probe_adapter_info(i, &info)) continue;
        CHECK(gpu_device_pool_acquire(i, &a) >= 0 && a);
        CHECK(gpu_device_pool_acquire(i, &b) >= 0 && b);
        if (a && b) {
            CHECK(device_of(a) == device_of(b));
            CHECK(a->data == b->data); /* one AVHWDeviceContext (one lock) per adapter */
            CHECK(device_on_luid(device_of(a), &info));
            printf("adapter %d (%s): pooled device ok\n", i, info.name);
        }
        av_buffer_unref(&a);
        av_buffer_unref(&b);
    }
    /* A reference outlives shutdown (refcounted), a new acquire after
     * shutdown creates a fresh context. */
    AVBufferRef *kept = NULL, *again = NULL;
    CHECK(gpu_device_pool_acquire(0, &kept) >= 0 && kept);
    gpu_device_pool_shutdown();
    if (kept) CHECK(device_of(kept) != NULL);
    CHECK(gpu_device_pool_acquire(0, &again) >= 0 && again);
    if (kept && again) CHECK(kept->data != again->data);
    av_buffer_unref(&kept);
    av_buffer_unref(&again);

    /* hevc_main_supported_somewhere */
    uint32_t hevc = gpu_device_pool_codec_mask(AV_CODEC_ID_HEVC, AV_PROFILE_HEVC_MAIN, 8, 3840, 2160);
    printf("hevc main 4k mask=0x%x\n", hevc);
    CHECK(hevc != 0);
    CHECK((hevc >> n) == 0); /* only enumerated adapters */
    CHECK(gpu_device_pool_codec_mask(AV_CODEC_ID_HEVC, AV_PROFILE_HEVC_MAIN, 8, 3840, 2160) == hevc);
    uint32_t h264 = gpu_device_pool_codec_mask(AV_CODEC_ID_H264, AV_PROFILE_H264_HIGH, 8, 1920, 1080);
    printf("h264 high 1080p mask=0x%x\n", h264);
    CHECK(h264 != 0);
    /* H.264 High 10 has no DXVA profile (FFmpeg's table has none either). */
    CHECK(gpu_device_pool_codec_mask(AV_CODEC_ID_H264, AV_PROFILE_H264_HIGH_10, 10, 1920, 1080) == 0);
    /* Main 10 is a different GUID; whatever it reports must be a subset of the enumerated adapters. */
    uint32_t hevc10 = gpu_device_pool_codec_mask(AV_CODEC_ID_HEVC, AV_PROFILE_HEVC_MAIN_10, 10, 3840, 2160);
    printf("hevc main10 4k mask=0x%x\n", hevc10);
    CHECK((hevc10 >> n) == 0);
    /* An absurd size is rejected by GetVideoDecoderConfigCount. */
    CHECK(gpu_device_pool_codec_mask(AV_CODEC_ID_HEVC, AV_PROFILE_HEVC_MAIN, 8, 65536, 65536) == 0);

    /* bogus_codec_masks_zero */
    CHECK(gpu_device_pool_codec_mask(AV_CODEC_ID_PNG, AV_PROFILE_UNKNOWN, 8, 1920, 1080) == 0);
    CHECK(gpu_device_pool_codec_mask(AV_CODEC_ID_HEVC, 4 /* Rext */, 8, 1920, 1080) == 0);

    /* size_class_cache: one entry per class; the exact size is checked on the
     * device at open (gpu_device_pool_supports). */
    CHECK(gpu_device_pool_codec_mask(AV_CODEC_ID_H264, AV_PROFILE_H264_HIGH, 8, 1280, 720) == h264);
    CHECK(gpu_device_pool_codec_mask(AV_CODEC_ID_HEVC, AV_PROFILE_HEVC_MAIN, 8, 2560, 1440) == hevc);
    {
        AVBufferRef *dev = NULL;
        CHECK(gpu_device_pool_acquire(0, &dev) >= 0 && dev);
        if (dev) {
            CHECK(gpu_device_pool_supports(dev, AV_CODEC_ID_H264, AV_PROFILE_H264_HIGH, 8, 1920, 1080) ==
                  (int)(h264 & 1u));
            CHECK(!gpu_device_pool_supports(dev, AV_CODEC_ID_HEVC, AV_PROFILE_HEVC_MAIN, 8, 65536, 65536));
            CHECK(!gpu_device_pool_supports(dev, AV_CODEC_ID_PNG, AV_PROFILE_UNKNOWN, 8, 1920, 1080));
        }
        av_buffer_unref(&dev);
    }
    /* cache_survives_shutdown_reset: shutdown clears the cache; a recomputed
     * entry matches the first one. */
    gpu_device_pool_shutdown();
    CHECK(gpu_device_pool_codec_mask(AV_CODEC_ID_HEVC, AV_PROFILE_HEVC_MAIN, 8, 3840, 2160) == hevc);
    {
        long before = gpu_device_pool_debug_device_creations();
        CHECK(gpu_device_pool_codec_mask(AV_CODEC_ID_HEVC, AV_PROFILE_HEVC_MAIN, 8, 3840, 2160) == hevc);
        CHECK(gpu_device_pool_debug_device_creations() == before); /* cached */
    }
    /* Prime the H.264 High (both classes) and HEVC Main10 (1080p class) keys. */
    CHECK(gpu_device_pool_codec_mask(AV_CODEC_ID_H264, AV_PROFILE_H264_HIGH, 8, 1920, 1080) == h264);
    (void)gpu_device_pool_codec_mask(AV_CODEC_ID_H264, AV_PROFILE_H264_HIGH, 8, 3840, 2160);
    (void)gpu_device_pool_codec_mask(AV_CODEC_ID_HEVC, AV_PROFILE_HEVC_MAIN_10, 10, 1920, 1080);

    /* normalised_keys: any accepted H.264 profile and HEVC Main (8-bit) hit
     * the primed entries without creating a device. */
    {
        long before = gpu_device_pool_debug_device_creations();
        uint32_t main = gpu_device_pool_codec_mask(AV_CODEC_ID_H264, AV_PROFILE_H264_MAIN, 8, 1920, 1080);
        uint32_t cb = gpu_device_pool_codec_mask(AV_CODEC_ID_H264, AV_PROFILE_H264_CONSTRAINED_BASELINE, 8, 1280, 720);
        uint32_t unk = gpu_device_pool_codec_mask(AV_CODEC_ID_H264, AV_PROFILE_UNKNOWN, 8, 3840, 2160);
        uint32_t hevc_unk = gpu_device_pool_codec_mask(AV_CODEC_ID_HEVC, AV_PROFILE_UNKNOWN, 8, 3840, 2160);
        uint32_t hevc10 = gpu_device_pool_codec_mask(AV_CODEC_ID_HEVC, AV_PROFILE_HEVC_MAIN_10, 10, 1920, 1080);
        CHECK(gpu_device_pool_debug_device_creations() == before);
        CHECK(main == h264 && cb == h264 && hevc_unk == hevc);
        /* Unknown H.264 profile = the High key (4K class, same GUIDs as the
         * 1080p class here); Main10 at 1080p = the primed Main10 class. */
        CHECK(unk == gpu_device_pool_codec_mask(AV_CODEC_ID_H264, AV_PROFILE_H264_HIGH, 8, 3840, 2160));
        CHECK(hevc10 == gpu_device_pool_codec_mask(AV_CODEC_ID_HEVC, AV_PROFILE_HEVC_MAIN_10, 10, 1280, 720));
        CHECK(gpu_device_pool_debug_device_creations() == before);
    }

    /* concurrent_cold_miss: a burst of opens on a cold cache (no pooled
     * device) creates at most one temporary device per adapter, and every
     * caller gets the same mask. */
    {
        enum { N = 16 };
        HANDLE threads[N];
        gpu_device_pool_shutdown();
        long before = gpu_device_pool_debug_device_creations();
        go = CreateEventA(NULL, TRUE, FALSE, NULL);
        for (int i = 0; i < N; ++i) threads[i] = CreateThread(NULL, 0, burst_query, &burst_mask[i], 0, NULL);
        SetEvent(go);
        WaitForMultipleObjects(N, threads, TRUE, 30000);
        for (int i = 0; i < N; ++i) CloseHandle(threads[i]);
        CloseHandle(go);
        long made = gpu_device_pool_debug_device_creations() - before;
        printf("concurrent cold miss: %d queries, %ld devices for %d adapters\n", N, made, n);
        CHECK(made <= n);
        for (int i = 0; i < N; ++i) CHECK(burst_mask[i] == hevc);
    }

    /* warm_common_keys: one pass over the adapters (at most one device each)
     * fills H.264 High and HEVC Main / Main10 in both common size classes;
     * the opens that follow create no device. */
    {
        gpu_device_pool_shutdown();
        long before = gpu_device_pool_debug_device_creations();
        CHECK(gpu_device_pool_warm() == 6);
        CHECK(gpu_device_pool_debug_device_creations() - before <= n);
        before = gpu_device_pool_debug_device_creations();
        CHECK(gpu_device_pool_codec_mask(AV_CODEC_ID_H264, AV_PROFILE_H264_HIGH, 8, 1920, 1080) == h264);
        (void)gpu_device_pool_codec_mask(AV_CODEC_ID_H264, AV_PROFILE_H264_MAIN, 8, 3840, 2160);
        CHECK(gpu_device_pool_codec_mask(AV_CODEC_ID_HEVC, AV_PROFILE_HEVC_MAIN, 8, 3840, 2160) == hevc);
        (void)gpu_device_pool_codec_mask(AV_CODEC_ID_HEVC, AV_PROFILE_HEVC_MAIN, 8, 1920, 1080);
        CHECK(gpu_device_pool_codec_mask(AV_CODEC_ID_HEVC, AV_PROFILE_HEVC_MAIN_10, 10, 3840, 2160) == hevc10);
        (void)gpu_device_pool_codec_mask(AV_CODEC_ID_HEVC, AV_PROFILE_HEVC_MAIN_10, 10, 1920, 1080);
        CHECK(gpu_device_pool_debug_device_creations() == before);
        CHECK(gpu_device_pool_warm() == 0); /* already warm */
    }

    /* invalid_adapter_rejected */
    AVBufferRef *bad = (AVBufferRef *)1;
    CHECK(gpu_device_pool_acquire(99, &bad) < 0);
    CHECK(bad == NULL);
    CHECK(gpu_device_pool_acquire(-1, &bad) < 0);

    gpu_device_pool_shutdown();
    gpu_probe_shutdown();
    printf("gpu device pool failures=%d\n", failures);
    return failures ? 1 : 0;
}
