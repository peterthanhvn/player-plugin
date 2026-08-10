
#include "player_internal.h"
#include <libavcodec/avcodec.h>

/**
 * Validates pixel format for HW acceleration
 */
static enum AVPixelFormat hw_pix_fmt;

static enum AVPixelFormat get_hw_format(AVCodecContext *ctx, const enum AVPixelFormat *pix_fmts)
{
    const enum AVPixelFormat *p;

    for (p = pix_fmts; *p != -1; p++) {
        if (*p == hw_pix_fmt)
            return *p;
    }

    av_log(NULL, AV_LOG_ERROR, "Failed to get HW surface format.\n");
    return AV_PIX_FMT_NONE;
}

/**
 * Initialize hardware acceleration for the decoder
 */
int player_create_hwaccel(Player *is, AVCodecContext *avctx)
{
    int ret;
    enum AVHWDeviceType type;
    AVBufferRef *device_ctx = NULL;
    
    if (!is->config.hwaccel)
        return 0;

    /* Find HW device type by name (e.g., "cuda", "dxva2") */
    type = av_hwdevice_find_type_by_name(is->config.hwaccel);
    if (type == AV_HWDEVICE_TYPE_NONE) {
        av_log(NULL, AV_LOG_ERROR, "Device type %s is not supported.\n", is->config.hwaccel);
        av_log(NULL, AV_LOG_ERROR, "Available device types:");
        while((type = av_hwdevice_iterate_types(type)) != AV_HWDEVICE_TYPE_NONE)
            av_log(NULL, AV_LOG_ERROR, " %s", av_hwdevice_get_type_name(type));
        av_log(NULL, AV_LOG_ERROR, "\n");
        return AVERROR(ENOTSUP);
    }
    
    /* Create HW device context */
    /* Note: simplified version, does not derive from Vulkan/SDL/etc yet */
    ret = av_hwdevice_ctx_create(&device_ctx, type, NULL, NULL, 0);
    if (ret < 0) {
        av_log(NULL, AV_LOG_ERROR, "Failed to create specified HW device.\n");
        return ret;
    }
    
    avctx->hw_device_ctx = av_buffer_ref(device_ctx);
    av_buffer_unref(&device_ctx);
    
    /* Setup get_format callback */
    /* We need to find the pixel format corresponding to the device type */
    /* This is a simplification; a full implementation might need more logic depending on config */
    /* but usually for simple playback checking avcodec_get_hw_config is enough */
    
    for (int i = 0;; i++) {
        const AVCodecHWConfig *config = avcodec_get_hw_config(avctx->codec, i);
        if (!config) {
            av_log(NULL, AV_LOG_ERROR, "Decoder %s does not support device type %s.\n",
                   avctx->codec->name, av_hwdevice_get_type_name(type));
            return -1;
        }
        if (config->methods & AV_CODEC_HW_CONFIG_METHOD_HW_DEVICE_CTX &&
            config->device_type == type) {
            hw_pix_fmt = config->pix_fmt;
            break;
        }
    }
    
    avctx->get_format = get_hw_format;
    
    av_log(NULL, AV_LOG_INFO, "Using hardware acceleration: %s\n", is->config.hwaccel);
    return 0;
}
