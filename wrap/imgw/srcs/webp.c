/*
 * webp - the WebP backend, built on top of wpl (the bundled single-file libwebp).
 *
 * The animation of the webp is not supported by wpl, so a webp file has
 * exactly one frame.
 */
#include "imgw.h"
#include "inner.h"
#include "wpl.h"

#include <string.h>

#pragma region reader

typedef struct _imgw_reader_backend_webp {
    imgw_reader_backend_t parent;
    imgw_pixel_info_t info;
    uint8_t* pixels;
} imgw_reader_backend_webp_t;

static void imgw_reader_backend_webp_free(void* be) {
    imgw_reader_backend_webp_t* backend = (imgw_reader_backend_webp_t*)be;
    if (backend) {
        imgw_free(backend->pixels);
        imgw_free(backend);
    }
}

static bool imgw_reader_backend_webp_query(imgw_reader_backend_t* be, imgw_pixel_info_t* info) {
    imgw_return_val_if_fail(be && info, false);
    memcpy(info, &((imgw_reader_backend_webp_t*)be)->info, sizeof(imgw_pixel_info_t));
    return true;
}

// 第 idx 帧的像素，返回的是一份拷贝，调用者要用 imgw_free 释放它
static const uint8_t* imgw_reader_backend_webp_read_frame(imgw_reader_backend_t* be, uint32_t idx, imgw_frame_args_t* args) {
    imgw_return_val_if_fail(be, NULL);
    imgw_reader_backend_webp_t* backend = (imgw_reader_backend_webp_t*)be;
    if (idx) {
        imgw_set_last_error(IMGW_STATUS_ERR_OUT_OF_RANGE);
        return NULL;
    }
    if (!backend->pixels || !backend->info.size) return NULL;
    uint8_t* copy = (uint8_t*)imgw_malloc(backend->info.size);
    if (!copy) {
        imgw_set_last_error(IMGW_STATUS_ERR_OUT_OF_MEMORY);
        return NULL;
    }
    memcpy(copy, backend->pixels, backend->info.size);
    if (args) {
        args->width = backend->info.width;
        args->height = backend->info.height;
        args->ch = 1u + (uint32_t)backend->info.format;
        args->size = backend->info.size;
    }
    return copy;
}

static uint8_t* imgw_reader_backend_webp_steal(imgw_reader_backend_t* be, uint32_t* size) {
    imgw_return_val_if_fail(be, NULL);
    imgw_reader_backend_webp_t* backend = (imgw_reader_backend_webp_t*)be;
    uint8_t* pixels = backend->pixels;
    if (size) *size = backend->info.size;
    backend->pixels = NULL;
    imgw_free(backend);
    return pixels;
}

imgw_reader_backend_t* imgw_reader_backend_webp_new(const uint8_t* buff, uint32_t size) {
    if (!buff || 12 > size || memcmp(buff, "RIFF", 4) || memcmp(buff + 8, "WEBP", 4))
        return NULL;
    wp_decoder_t* decoder = wp_decoder_new(buff, size);
    if (!decoder) {
        imgw_set_last_error(IMGW_STATUS_ERR_DECODE_FAILED);
        return NULL;
    }
    wpl_misc_args_t args = { 0 };
    uint8_t* decoded = wp_decoder_free(decoder, &args);
    if (!decoded || !args.width || !args.height || (3 != args.channels && 4 != args.channels)) {
        if (decoded) wpl_misc_free(decoded);
        imgw_set_last_error(IMGW_STATUS_ERR_DECODE_FAILED);
        return NULL;
    }
    if (args.size > UINT32_MAX) {
        wpl_misc_free(decoded);
        imgw_set_last_error(IMGW_STATUS_ERR_OUT_OF_RANGE);
        return NULL;
    }
    imgw_reader_backend_webp_t* backend = (imgw_reader_backend_webp_t*)imgw_return_val_if_malloc_fail(sizeof(imgw_reader_backend_webp_t), NULL);
    if (!backend) {
        wpl_misc_free(decoded);
        imgw_set_last_error(IMGW_STATUS_ERR_OUT_OF_MEMORY);
        return NULL;
    }
    uint8_t* pixels = (uint8_t*)imgw_malloc(args.size);
    if (!pixels) {
        imgw_free(backend);
        wpl_misc_free(decoded);
        imgw_set_last_error(IMGW_STATUS_ERR_OUT_OF_MEMORY);
        return NULL;
    }
    memcpy(pixels, decoded, args.size);
    wpl_misc_free(decoded);
    memset(backend, 0, sizeof(imgw_reader_backend_webp_t));
    backend->parent.notify = imgw_reader_backend_webp_free;
    backend->parent.query = imgw_reader_backend_webp_query;
    backend->parent.read_frame = imgw_reader_backend_webp_read_frame;
    backend->parent.steal = imgw_reader_backend_webp_steal;
    backend->parent.codec = IMGW_CODEC_FORMAT_WEBP;
    backend->parent.frames = 1;
    backend->parent.duration = 0;
    backend->info.format = (3 == args.channels) ? IMGW_COLOR_FORMAT_RGB : IMGW_COLOR_FORMAT_RGBA;
    backend->info.width = args.width;
    backend->info.height = args.height;
    backend->info.size = args.size;
    backend->pixels = pixels;
    return (imgw_reader_backend_t*)backend;
}

#pragma endregion // reader
#pragma region writer

typedef struct _imgw_writer_backend_webp {
    imgw_writer_backend_t parent;
    imgw_writer_quality_e quality;
    uint32_t channels;   // 像素的通道数，由 writer args 的 format 决定
    uint8_t* data;
    uint32_t size;
} imgw_writer_backend_webp_t;

static void imgw_writer_backend_webp_free(void* be) {
    imgw_writer_backend_webp_t* backend = (imgw_writer_backend_webp_t*)be;
    if (backend) {
        imgw_free(backend->data);
        imgw_free(backend);
    }
}

// webp 只有一帧
static imgw_status_e imgw_writer_backend_webp_write(imgw_writer_backend_t* be, const imgw_frame_args_t* args, const uint8_t* frame) {
    imgw_return_val_if_fail(be && args && frame, IMGW_STATUS_ERR_BAD_ARGUMENT);
    imgw_writer_backend_webp_t* backend = (imgw_writer_backend_webp_t*)be;
    if (backend->data) {
        imgw_error("webp: the format does not support more than one frame");
        imgw_set_last_error(IMGW_STATUS_ERR_UNSUPPORTED);
        return IMGW_STATUS_ERR_UNSUPPORTED;
    }
    uint32_t channels = backend->channels;
    if (!args->width || !args->height || !channels || 4 < channels) {
        imgw_set_last_error(IMGW_STATUS_ERR_BAD_ARGUMENT);
        return IMGW_STATUS_ERR_BAD_ARGUMENT;
    }
    uint8_t* converted = NULL;
    const uint8_t* pixels = frame;
    const uint32_t count = args->width * args->height;
    // webp 只有 rgb 和 rgba 两种
    if (1 == channels) {
        pixels = converted = imgw_misc_g_to_rgb(frame, count);
        channels = 3;
    } else if (2 == channels) {
        pixels = converted = imgw_misc_ga_to_rgba(frame, count);
        channels = 4;
    }
    if (!pixels) return IMGW_STATUS_ERR_OUT_OF_MEMORY;

    wpl_misc_args_t wpl = {
        .width = args->width,
        .height = args->height,
        .channels = channels,
        .quality = (wpl_misc_quality_e)backend->quality,
    };
    wp_encoder_t* encoder = wp_encoder_new(pixels, &wpl);
    imgw_free(converted);
    if (!encoder) {
        imgw_error("webp: %s", wpl_misc_last_error());
        imgw_set_last_error(IMGW_STATUS_ERR_ENCODE_FAILED);
        return IMGW_STATUS_ERR_ENCODE_FAILED;
    }
    uint32_t size = 0;
    uint8_t* encoded = wp_encoder_free(encoder, &size);
    if (!encoded || !size) {
        if (encoded) wpl_misc_free(encoded);
        imgw_set_last_error(IMGW_STATUS_ERR_ENCODE_FAILED);
        return IMGW_STATUS_ERR_ENCODE_FAILED;
    }
    // 拷到 imgw 的内存里，调用者用 imgw_free 释放
    uint8_t* copy = (uint8_t*)imgw_malloc(size);
    if (!copy) {
        wpl_misc_free(encoded);
        imgw_set_last_error(IMGW_STATUS_ERR_OUT_OF_MEMORY);
        return IMGW_STATUS_ERR_OUT_OF_MEMORY;
    }
    memcpy(copy, encoded, size);
    wpl_misc_free(encoded);
    backend->data = copy;
    backend->size = size;
    return IMGW_STATUS_OK;
}

static uint8_t* imgw_writer_backend_webp_finish(imgw_writer_backend_t* be, uint32_t* size) {
    imgw_return_val_if_fail(be, NULL);
    imgw_writer_backend_webp_t* backend = (imgw_writer_backend_webp_t*)be;
    uint8_t* data = backend->data;
    if (!data || !backend->size) {
        imgw_set_last_error(IMGW_STATUS_ERR_ENCODE_FAILED);
        return NULL;
    }
    if (size) *size = backend->size;
    backend->data = NULL;
    backend->size = 0;
    return data;
}

imgw_writer_backend_t* imgw_writer_backend_webp_new(const imgw_writer_args_t* args) {
    if (!args || IMGW_CODEC_FORMAT_WEBP != args->codec) return NULL;
    imgw_writer_backend_webp_t* backend = (imgw_writer_backend_webp_t*)imgw_return_val_if_malloc_fail(sizeof(imgw_writer_backend_webp_t), NULL);
    if (!backend) return NULL;
    // imgw_malloc 不会清零，后端靠 data / size 判断是不是已经写过
    memset(backend, 0, sizeof(imgw_writer_backend_webp_t));
    backend->parent.notify = imgw_writer_backend_webp_free;
    backend->parent.write = imgw_writer_backend_webp_write;
    backend->parent.finish = imgw_writer_backend_webp_finish;
    backend->quality = args->quality;
    backend->channels = 1u + (uint32_t)args->format;
    return (imgw_writer_backend_t*)backend;
}

#pragma endregion // writer
