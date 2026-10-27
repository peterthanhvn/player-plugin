#define COBJMACROS
#include <windows.h>
#include <d3d11.h>
#include <dxgi1_4.h>
#include <string.h>
#include <libavutil/error.h>
#include <libavutil/hwcontext.h>
#include <libavutil/hwcontext_d3d11va.h>
#include <libavutil/log.h>
#include <libavcodec/defs.h>
#include "gpu_device_pool.h"
#include "gpu_probe.h"
#include "load_control_config.h"

/* DXVA decoder GUIDs, values as in FFmpeg's dxva2.c (kept local so the SDK's
 * d3d11.h/dxguid version does not matter). */
static const GUID MODE_H264_E = {0x1b81be68, 0xa0c7, 0x11d3, {0xb9, 0x84, 0x00, 0xc0, 0x4f, 0x2e, 0x73, 0xc5}}; /* VLD_NOFGT */
static const GUID MODE_H264_F = {0x1b81be69, 0xa0c7, 0x11d3, {0xb9, 0x84, 0x00, 0xc0, 0x4f, 0x2e, 0x73, 0xc5}}; /* VLD_FGT */
static const GUID MODE_INTEL_H264_E = {0x604F8E68, 0x4951, 0x4C54, {0x88, 0xFE, 0xAB, 0xD2, 0x5C, 0x15, 0xB3, 0xD6}};
static const GUID MODE_HEVC_MAIN = {0x5b11d51b, 0x2f4c, 0x4452, {0xbc, 0xc3, 0x09, 0xf2, 0xa1, 0x16, 0x0c, 0xc0}};
static const GUID MODE_HEVC_MAIN10 = {0x107af0e0, 0xef1a, 0x4d19, {0xab, 0xa8, 0x67, 0xa1, 0x63, 0x07, 0x3d, 0x13}};
static const GUID MODE_VP9_P0 = {0x463707f8, 0xa1d0, 0x4585, {0x87, 0x6d, 0x83, 0xaa, 0x6d, 0x60, 0xb8, 0x9e}};
static const GUID MODE_VP9_P2 = {0xa4c749ef, 0x6ecf, 0x48aa, {0x84, 0x48, 0x50, 0xa7, 0xa1, 0x16, 0x5f, 0xf7}};
static const GUID MODE_AV1_P0 = {0xb8be4ccb, 0xcf53, 0x46ba, {0x8d, 0x59, 0xd6, 0xb8, 0xa6, 0xda, 0x5d, 0x2a}};

#define POOL_CODEC_CACHE 32

/* Size classes of the codec-mask cache: <= 1920x1088, <= 4096x2304, larger.
 * Classes 0 and 1 are checked at the class's upper bound (one entry serves
 * every stream of that class); class 2 keeps the exact size. The exact size is
 * verified again on the chosen device at open (gpu_device_pool_supports). */
static const int class_w[2] = {1920, 4096}, class_h[2] = {1088, 2304};

typedef struct CodecEntry {
    enum AVCodecID codec;
    int profile, bit_depth, size_class, width, height, adapters;
    uint32_t mask;
} CodecEntry;

/* lock guards everything below. Exclusive while a device is created (once per
 * adapter) or the cache is written; it is held across gpu_probe calls (pool ->
 * probe order) and never across a call into the allocator. */
static SRWLOCK lock = SRWLOCK_INIT;
static AVBufferRef *devices[LOAD_GPU_MAX_ADAPTERS];
static CodecEntry cache[POOL_CODEC_CACHE];
static int cache_count, cache_next;
/* Serializes cache misses: miss -> compute -> store runs under compute_lock,
 * re-checking the cache first, so a burst of opens on a cold cache creates at
 * most one temporary device per adapter. Taken before `lock`, never inside
 * it; never held across a call into the allocator. */
static SRWLOCK compute_lock = SRWLOCK_INIT;

static ID3D11Device *context_device(AVBufferRef *ref) {
    AVHWDeviceContext *base = (AVHWDeviceContext *)ref->data;
    return ((AVD3D11VADeviceContext *)base->hwctx)->device;
}

static volatile LONG device_creations; /* test hook: every D3D11CreateDevice here */

long gpu_device_pool_debug_device_creations(void) {
    return InterlockedCompareExchange(&device_creations, 0, 0);
}

static int create_device(IDXGIAdapter1 *adapter, ID3D11Device **out, UINT flags) {
    InterlockedIncrement(&device_creations);
    HRESULT hr = D3D11CreateDevice((IDXGIAdapter *)adapter, D3D_DRIVER_TYPE_UNKNOWN, NULL,
                                   flags, NULL, 0, D3D11_SDK_VERSION, out, NULL, NULL);
    return SUCCEEDED(hr) ? 0 : AVERROR_EXTERNAL;
}

/* Exclusive lock held. */
static int create_context_locked(int adapter, AVBufferRef **out) {
    void *dxgi = NULL;
    ID3D11Device *device = NULL;
    ID3D10Multithread *mt = NULL;
    GpuAdapterInfo info;
    *out = NULL;
    if (!gpu_probe_adapter_dxgi(adapter, &dxgi) || !gpu_probe_adapter_info(adapter, &info)) {
        if (dxgi) IDXGIAdapter1_Release((IDXGIAdapter1 *)dxgi);
        return AVERROR(ENODEV);
    }
    int result = create_device((IDXGIAdapter1 *)dxgi, &device,
        D3D11_CREATE_DEVICE_VIDEO_SUPPORT | D3D11_CREATE_DEVICE_BGRA_SUPPORT);
    IDXGIAdapter1_Release((IDXGIAdapter1 *)dxgi);
    if (result < 0) {
        av_log(NULL, AV_LOG_WARNING, "[gpu-pool] adapter=%d D3D11CreateDevice failed on %s\n",
               adapter, info.name);
        return result;
    }
    /* Decode thread (FFmpeg, under hwctx->lock) and the download path share
     * the immediate context; keep D3D's own per-call protection on as well. */
    if (SUCCEEDED(ID3D11Device_QueryInterface(device, &IID_ID3D10Multithread, (void **)&mt))) {
        ID3D10Multithread_SetMultithreadProtected(mt, TRUE);
        ID3D10Multithread_Release(mt);
    }
    AVBufferRef *ref = av_hwdevice_ctx_alloc(AV_HWDEVICE_TYPE_D3D11VA);
    if (!ref) {
        ID3D11Device_Release(device);
        return AVERROR(ENOMEM);
    }
    AVD3D11VADeviceContext *hw = ((AVHWDeviceContext *)ref->data)->hwctx;
    hw->device = device; /* owned by FFmpeg from here (released in device_uninit) */
    ID3D11Device_GetImmediateContext(device, &hw->device_context);
    /* lock left NULL: av_hwdevice_ctx_init installs ONE mutex for this context,
     * shared by every decoder that references it. */
    result = av_hwdevice_ctx_init(ref);
    if (result < 0) {
        av_buffer_unref(&ref);
        av_log(NULL, AV_LOG_WARNING, "[gpu-pool] adapter=%d av_hwdevice_ctx_init failed on %s\n",
               adapter, info.name);
        return result;
    }
    av_log(NULL, AV_LOG_INFO, "[gpu-pool] adapter=%d device created on %s luid=0x%08x:%08x\n",
           adapter, info.name, (unsigned)info.luid_high, info.luid_low);
    *out = ref;
    return 0;
}

int gpu_device_pool_acquire(int adapter, AVBufferRef **device_ctx) {
    int result = 0;
    if (!device_ctx) return AVERROR(EINVAL);
    *device_ctx = NULL;
    if (adapter < 0 || adapter >= LOAD_GPU_MAX_ADAPTERS) return AVERROR(EINVAL);
    gpu_probe_enumerate(); /* own lock, not nested: the pool lock is not held yet */
    AcquireSRWLockExclusive(&lock);
    if (devices[adapter]) {
        GpuAdapterInfo info;
        /* Adapter gone or device removed (TDR, driver update): rebuild. Decoders
         * that still reference the old context keep it until they close. */
        if (!gpu_probe_adapter_info(adapter, &info) ||
            ID3D11Device_GetDeviceRemovedReason(context_device(devices[adapter])) != S_OK) {
            av_log(NULL, AV_LOG_WARNING, "[gpu-pool] adapter=%d device lost; recreating\n", adapter);
            av_buffer_unref(&devices[adapter]);
        }
    }
    if (!devices[adapter]) result = create_context_locked(adapter, &devices[adapter]);
    if (result >= 0 && !(*device_ctx = av_buffer_ref(devices[adapter])))
        result = AVERROR(ENOMEM);
    ReleaseSRWLockExclusive(&lock);
    return result;
}

/* DXVA GUIDs to try (first supported wins) and output format, or 0 when FFmpeg
 * has no D3D11VA mode for this codec/profile/bit depth. */
static int decoder_modes(enum AVCodecID codec, int profile, int bit_depth,
                         const GUID **guids, DXGI_FORMAT *format) {
    int ten = bit_depth == 10;
    if (bit_depth != 8 && bit_depth != 10) return 0;
    *format = ten ? DXGI_FORMAT_P010 : DXGI_FORMAT_NV12;
    switch (codec) {
    case AV_CODEC_ID_H264:
        if (ten) return 0;
        if (profile != AV_PROFILE_UNKNOWN && profile != AV_PROFILE_H264_CONSTRAINED_BASELINE &&
            profile != AV_PROFILE_H264_MAIN && profile != AV_PROFILE_H264_HIGH) return 0;
        guids[0] = &MODE_H264_F; guids[1] = &MODE_H264_E; guids[2] = &MODE_INTEL_H264_E;
        return 3;
    case AV_CODEC_ID_HEVC:
        if (profile == AV_PROFILE_UNKNOWN) profile = ten ? AV_PROFILE_HEVC_MAIN_10 : AV_PROFILE_HEVC_MAIN;
        if (profile == AV_PROFILE_HEVC_MAIN && !ten) { guids[0] = &MODE_HEVC_MAIN; return 1; }
        if (profile == AV_PROFILE_HEVC_MAIN_10) { guids[0] = &MODE_HEVC_MAIN10; return 1; }
        return 0;
    case AV_CODEC_ID_VP9:
        if (profile == AV_PROFILE_UNKNOWN) profile = ten ? AV_PROFILE_VP9_2 : AV_PROFILE_VP9_0;
        if (profile == AV_PROFILE_VP9_0 && !ten) { guids[0] = &MODE_VP9_P0; return 1; }
        if (profile == AV_PROFILE_VP9_2) { guids[0] = &MODE_VP9_P2; return 1; }
        return 0;
    case AV_CODEC_ID_AV1:
        if (profile != AV_PROFILE_UNKNOWN && profile != AV_PROFILE_AV1_MAIN) return 0;
        guids[0] = &MODE_AV1_P0;
        return 1;
    default:
        return 0;
    }
}

static int device_supports(ID3D11Device *device, const GUID **guids, int nguids,
                           DXGI_FORMAT format, int width, int height) {
    ID3D11VideoDevice *video = NULL;
    int ok = 0;
    if (FAILED(ID3D11Device_QueryInterface(device, &IID_ID3D11VideoDevice, (void **)&video)))
        return 0;
    UINT profiles = ID3D11VideoDevice_GetVideoDecoderProfileCount(video);
    for (int g = 0; !ok && g < nguids; ++g) {
        int listed = 0;
        for (UINT i = 0; !listed && i < profiles; ++i) {
            GUID p;
            listed = SUCCEEDED(ID3D11VideoDevice_GetVideoDecoderProfile(video, i, &p)) &&
                     IsEqualGUID(&p, guids[g]);
        }
        BOOL fmt = FALSE;
        if (!listed || FAILED(ID3D11VideoDevice_CheckVideoDecoderFormat(video, guids[g], format, &fmt)) || !fmt)
            continue;
        D3D11_VIDEO_DECODER_DESC desc;
        UINT configs = 0;
        memset(&desc, 0, sizeof(desc));
        desc.Guid = *guids[g];
        desc.SampleWidth = (UINT)width;
        desc.SampleHeight = (UINT)height;
        desc.OutputFormat = format;
        ok = SUCCEEDED(ID3D11VideoDevice_GetVideoDecoderConfigCount(video, &desc, &configs)) &&
             configs > 0;
    }
    ID3D11VideoDevice_Release(video);
    return ok;
}

/* The profile only selects the DXVA GUID list (decoder_modes), so the key
 * holds the GUID-equivalent class: every accepted H.264 profile (and
 * UNKNOWN) shares one key; HEVC/VP9 key on the bit depth (Main vs Main10,
 * P0 vs P2); AV1 has one. Callers have already rejected unsupported profiles. */
static int profile_class(enum AVCodecID codec, int profile) {
    (void)profile;
    switch (codec) {
    case AV_CODEC_ID_H264:
    case AV_CODEC_ID_HEVC:
    case AV_CODEC_ID_VP9:
    case AV_CODEC_ID_AV1:
        return 0;
    default:
        return profile;
    }
}

static void codec_key(enum AVCodecID codec, int profile, int bit_depth, int width,
                      int height, int adapters, CodecEntry *k) {
    memset(k, 0, sizeof(*k));
    k->codec = codec; k->profile = profile_class(codec, profile); k->bit_depth = bit_depth;
    k->adapters = adapters;
    k->size_class = width <= class_w[0] && height <= class_h[0] ? 0 :
                    width <= class_w[1] && height <= class_h[1] ? 1 : 2;
    k->width = k->size_class < 2 ? class_w[k->size_class] : width;
    k->height = k->size_class < 2 ? class_h[k->size_class] : height;
}

static int same_key(const CodecEntry *a, const CodecEntry *b) {
    return a->codec == b->codec && a->profile == b->profile && a->bit_depth == b->bit_depth &&
           a->size_class == b->size_class && a->width == b->width && a->height == b->height &&
           a->adapters == b->adapters;
}

/* 1 and *mask on a hit. */
static int cache_lookup(const CodecEntry *k, uint32_t *mask) {
    int hit = 0;
    AcquireSRWLockShared(&lock);
    for (int i = 0; !hit && i < cache_count; ++i)
        if (same_key(&cache[i], k)) { *mask = cache[i].mask; hit = 1; }
    ReleaseSRWLockShared(&lock);
    return hit;
}

static void cache_store(const CodecEntry *k) {
    uint32_t ignored;
    if (cache_lookup(k, &ignored)) return; /* computed concurrently */
    AcquireSRWLockExclusive(&lock);
    CodecEntry *e;
    if (cache_count < POOL_CODEC_CACHE) e = &cache[cache_count++];
    else { e = &cache[cache_next]; cache_next = (cache_next + 1) % POOL_CODEC_CACHE; }
    *e = *k;
    ReleaseSRWLockExclusive(&lock);
}

/* Fills keys[i].mask for every key with ONE device per adapter (the pooled
 * one, else a temporary video device released at once). The pool lock is not
 * held across device creation. */
static void compute_masks(CodecEntry *keys, int nkeys, int adapters) {
    for (int i = 0; i < nkeys; ++i) keys[i].mask = 0;
    for (int a = 0; a < adapters && a < LOAD_GPU_MAX_ADAPTERS && a < 32; ++a) {
        ID3D11Device *device = NULL;
        AcquireSRWLockShared(&lock);
        if (devices[a]) {
            device = context_device(devices[a]);
            ID3D11Device_AddRef(device);
        }
        ReleaseSRWLockShared(&lock);
        if (!device) {
            void *dxgi = NULL;
            if (!gpu_probe_adapter_dxgi(a, &dxgi)) continue;
            create_device((IDXGIAdapter1 *)dxgi, &device, D3D11_CREATE_DEVICE_VIDEO_SUPPORT);
            IDXGIAdapter1_Release((IDXGIAdapter1 *)dxgi);
            if (!device) continue;
        }
        for (int i = 0; i < nkeys; ++i) {
            const GUID *guids[4];
            DXGI_FORMAT format;
            int nguids = decoder_modes(keys[i].codec, AV_PROFILE_UNKNOWN, keys[i].bit_depth, guids, &format);
            if (nguids && device_supports(device, guids, nguids, format, keys[i].width, keys[i].height))
                keys[i].mask |= 1u << a;
        }
        ID3D11Device_Release(device);
    }
}

uint32_t gpu_device_pool_codec_mask(enum AVCodecID codec, int profile, int bit_depth,
                                    int width, int height) {
    const GUID *guids[4];
    DXGI_FORMAT format;
    uint32_t mask = 0;
    if (!decoder_modes(codec, profile, bit_depth, guids, &format) || width <= 0 || height <= 0)
        return 0;
    CodecEntry key;
    codec_key(codec, profile, bit_depth, width, height, gpu_probe_enumerate(), &key);
    if (cache_lookup(&key, &mask)) return mask;
    AcquireSRWLockExclusive(&compute_lock);
    if (!cache_lookup(&key, &key.mask)) { /* computed meanwhile: reuse */
        compute_masks(&key, 1, key.adapters);
        cache_store(&key);
    }
    ReleaseSRWLockExclusive(&compute_lock);
    return key.mask;
}

int gpu_device_pool_warm(void) {
    /* The usual camera codecs, both common size classes. */
    static const struct { enum AVCodecID codec; int profile, depth; } common[] = {
        {AV_CODEC_ID_H264, AV_PROFILE_H264_HIGH, 8}, /* key covers CB/Main/High */
        {AV_CODEC_ID_HEVC, AV_PROFILE_HEVC_MAIN, 8},
        {AV_CODEC_ID_HEVC, AV_PROFILE_HEVC_MAIN_10, 10},
    };
    CodecEntry keys[2 * sizeof(common) / sizeof(common[0])];
    int n = 0, adapters = gpu_probe_enumerate();
    uint32_t ignored;
    AcquireSRWLockExclusive(&compute_lock);
    for (int c = 0; c < (int)(sizeof(common) / sizeof(common[0])); ++c)
        for (int cls = 0; cls < 2; ++cls) {
            CodecEntry k;
            codec_key(common[c].codec, common[c].profile, common[c].depth, class_w[cls],
                      class_h[cls], adapters, &k);
            if (!cache_lookup(&k, &ignored)) keys[n++] = k;
        }
    if (n) {
        compute_masks(keys, n, adapters);
        for (int i = 0; i < n; ++i) cache_store(&keys[i]);
    }
    ReleaseSRWLockExclusive(&compute_lock);
    return n;
}

int gpu_device_pool_supports(AVBufferRef *device_ctx, enum AVCodecID codec, int profile,
                             int bit_depth, int width, int height) {
    const GUID *guids[4];
    DXGI_FORMAT format;
    int nguids = decoder_modes(codec, profile, bit_depth, guids, &format);
    if (!device_ctx || !nguids || width <= 0 || height <= 0) return 0;
    return device_supports(context_device(device_ctx), guids, nguids, format, width, height);
}

void gpu_device_pool_shutdown(void) {
    AcquireSRWLockExclusive(&lock);
    for (int i = 0; i < LOAD_GPU_MAX_ADAPTERS; ++i) av_buffer_unref(&devices[i]);
    cache_count = cache_next = 0;
    ReleaseSRWLockExclusive(&lock);
}
