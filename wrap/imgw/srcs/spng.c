/*
 * png - the PNG backend, built on top of spng, which deflates with the
 * vendored miniz.
 *
 * The decoder keeps the channels of the file: a gray png stays gray, a png
 * with an alpha channel keeps it.  16-bit samples are scaled down to 8 bits
 * and a palette is expanded to rgb / rgba.  A tRNS color key is applied, so a
 * gray png with tRNS becomes gray+alpha and a truecolor / palette one becomes
 * rgba.
 *
 * The encoder always writes 8-bit samples, the color type follows the number
 * of channels of the pixels (gray, gray+alpha, rgb or rgba).  PNG is always
 * lossless, so the quality of the writer is not used.
 */
#include "imgw.h"
#include "inner.h"

#include <string.h>

#include "spng.h"

#pragma region misc

// spng 的缓冲区（miniz 的也是）全部走 imgw 的分配器，这样它们都能用
// imgw_free 释放，debug 模式下的分配追踪也看得到它们
static void* SPNG_CDECL png_malloc(size_t size) {
    return imgw_malloc(size);
}

static void* SPNG_CDECL png_realloc(void* ptr, size_t size) {
    return imgw_realloc(ptr, size);
}

static void* SPNG_CDECL png_calloc(size_t count, size_t size) {
    if (!count || !size || size > SIZE_MAX / count) return NULL;
    const size_t total = count * size;
    void* ptr = imgw_malloc(total);
    if (ptr) memset(ptr, 0, total);
    return ptr;
}

static void SPNG_CDECL png_free(void* ptr) {
    imgw_free(ptr);
}

static struct spng_alloc g_png_alloc = {
    .malloc_fn = png_malloc,
    .realloc_fn = png_realloc,
    .calloc_fn = png_calloc,
    .free_fn = png_free,
};

#pragma endregion // misc
#pragma region reader

typedef struct _imgw_reader_backend_png {
    imgw_reader_backend_t parent;
    imgw_pixel_info_t info;
    uint8_t* pixels;
} imgw_reader_backend_png_t;

static void reader_free(void* be) {
    imgw_reader_backend_png_t* backend = (imgw_reader_backend_png_t*)be;
    if (backend) {
        imgw_free(backend->pixels);
        imgw_free(backend);
    }
}

static bool reader_query(imgw_reader_backend_t* be, imgw_pixel_info_t* info) {
    imgw_return_val_if_fail(be && info, false);
    imgw_reader_backend_png_t* backend = (imgw_reader_backend_png_t*)be;
    memcpy(info, &backend->info, sizeof(imgw_pixel_info_t));
    return true;
}

// 第 idx 帧的像素，返回的是一份拷贝，调用者要用 imgw_free 释放它
static const uint8_t* reader_read_frame(imgw_reader_backend_t* be, uint32_t idx, imgw_frame_args_t* args) {
    imgw_return_val_if_fail(be, NULL);
    imgw_reader_backend_png_t* backend = (imgw_reader_backend_png_t*)be;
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

static uint8_t* reader_steal(imgw_reader_backend_t* be, uint32_t* size) {
    imgw_return_val_if_fail(be, NULL);
    imgw_reader_backend_png_t* backend = (imgw_reader_backend_png_t*)be;
    uint8_t* pixels = backend->pixels;
    if (size) *size = backend->info.size;
    backend->pixels = NULL;
    imgw_free(backend);
    return pixels;
}

// spng 的 8-bit 输出里没有 gray+alpha（GA8 只接受没有 alpha 的灰度源），
// 所以 gray 和 gray+alpha 都是先解成 rgba 再在这里收窄
static uint8_t* png_narrow_rgba(uint8_t* rgba, size_t pixels, uint32_t channels) {
    if (1 == channels) {
        for (size_t i = 0; i < pixels; i++) rgba[i] = rgba[i * 4];
    }
    else if (2 == channels) {
        for (size_t i = 0; i < pixels; i++) {
            rgba[i * 2] = rgba[i * 4];
            rgba[i * 2 + 1] = rgba[i * 4 + 3];
        }
    }
    else return rgba;
    // 缓冲区只会变小，缩不动就留着大的那一块
    uint8_t* shrunk = (uint8_t*)imgw_realloc(rgba, pixels * channels);
    return shrunk ? shrunk : rgba;
}

imgw_reader_backend_t* imgw_reader_backend_png_new(const uint8_t* buff, uint32_t size) {
    static const uint8_t signature[] = { 0x89, 'P', 'N', 'G', 0x0d, 0x0a, 0x1a, 0x0a };
    if (!buff || size < sizeof(signature) || memcmp(buff, signature, sizeof(signature))) return NULL;

    spng_ctx* ctx = spng_ctx_new2(&g_png_alloc, 0);
    if (!ctx) {
        imgw_set_last_error(IMGW_STATUS_ERR_OUT_OF_MEMORY);
        return NULL;
    }
    struct spng_ihdr ihdr = { 0 };
    int ret = spng_set_png_buffer(ctx, buff, size);
    if (SPNG_OK == ret) ret = spng_get_ihdr(ctx, &ihdr);
    if (SPNG_OK != ret) {
        imgw_error("png: cannot read the header: %s", spng_strerror(ret));
        spng_ctx_free(ctx);
        imgw_set_last_error(IMGW_STATUS_ERR_DECODE_FAILED);
        return NULL;
    }

    // tRNS 是一块颜色键，spng 只有在解码的时候要求应用它才会把 alpha 填上
    struct spng_trns trns = { 0 };
    const bool has_trns = SPNG_OK == spng_get_trns(ctx, &trns);

    // fmt 是 spng 输出的格式，channels 是最后交给调用者的通道数
    int fmt = SPNG_FMT_RGBA8;
    int flags = 0;
    uint32_t fmt_channels = 4;
    uint32_t channels = 4;
    switch (ihdr.color_type) {
    case SPNG_COLOR_TYPE_GRAYSCALE:
        if (ihdr.bit_depth <= 8 && !has_trns) {
            fmt = SPNG_FMT_G8;
            fmt_channels = channels = 1;
        }
        else {
            // 16 位的（或者带 tRNS 的）灰度只能先解成 rgba
            channels = has_trns ? 2 : 1;
            flags = has_trns ? SPNG_DECODE_TRNS : 0;
        }
        break;
    case SPNG_COLOR_TYPE_GRAYSCALE_ALPHA:
        channels = 2;
        break;
    case SPNG_COLOR_TYPE_TRUECOLOR:
    case SPNG_COLOR_TYPE_INDEXED:
        if (has_trns) flags = SPNG_DECODE_TRNS;
        else {
            fmt = SPNG_FMT_RGB8;
            fmt_channels = channels = 3;
        }
        break;
    case SPNG_COLOR_TYPE_TRUECOLOR_ALPHA:
    default:
        break;
    }

    const uint64_t pixels = (uint64_t)ihdr.width * (uint64_t)ihdr.height;
    const uint64_t total = pixels * (uint64_t)channels;
    if (!pixels || UINT32_MAX < pixels || UINT32_MAX < total) {
        imgw_error("png: %ux%u is too large", (unsigned)ihdr.width, (unsigned)ihdr.height);
        spng_ctx_free(ctx);
        imgw_set_last_error(IMGW_STATUS_ERR_OUT_OF_RANGE);
        return NULL;
    }

    size_t decoded = 0;
    ret = spng_decoded_image_size(ctx, fmt, &decoded);
    uint8_t* data = ret ? NULL : (uint8_t*)imgw_malloc(decoded);
    if (!data) {
        if (ret) imgw_error("png: cannot decode: %s", spng_strerror(ret));
        spng_ctx_free(ctx);
        imgw_set_last_error(ret ? IMGW_STATUS_ERR_DECODE_FAILED : IMGW_STATUS_ERR_OUT_OF_MEMORY);
        return NULL;
    }
    ret = spng_decode_image(ctx, data, decoded, fmt, flags);
    spng_ctx_free(ctx);
    if (SPNG_OK != ret) {
        imgw_error("png: cannot decode: %s", spng_strerror(ret));
        imgw_free(data);
        imgw_set_last_error(IMGW_STATUS_ERR_DECODE_FAILED);
        return NULL;
    }
    if (channels != fmt_channels) data = png_narrow_rgba(data, (size_t)pixels, channels);

    imgw_reader_backend_png_t* backend = (imgw_reader_backend_png_t*)imgw_return_val_if_malloc_fail(sizeof(imgw_reader_backend_png_t), NULL);
    if (!backend) {
        imgw_free(data);
        imgw_set_last_error(IMGW_STATUS_ERR_OUT_OF_MEMORY);
        return NULL;
    }
    memset(backend, 0, sizeof(imgw_reader_backend_png_t));
    backend->parent.notify = reader_free;
    backend->parent.query = reader_query;
    backend->parent.read_frame = reader_read_frame;
    backend->parent.steal = reader_steal;
    backend->parent.codec = IMGW_CODEC_FORMAT_PNG;
    backend->parent.frames = 1;
    backend->parent.duration = 0;
    backend->info.format = (channels - 1) & 0b11;
    backend->info.width = ihdr.width;
    backend->info.height = ihdr.height;
    backend->info.size = (uint32_t)total;
    backend->pixels = data;
    return (imgw_reader_backend_t*)backend;
}

#pragma endregion // reader
#pragma region writer

typedef struct _imgw_writer_backend_png {
    imgw_writer_backend_t parent;
    uint32_t channels;   // 像素的通道数，由 writer args 的 format 决定
    uint8_t* data;
    uint32_t size;
} imgw_writer_backend_png_t;

static void writer_free(void* be) {
    imgw_writer_backend_png_t* backend = (imgw_writer_backend_png_t*)be;
    if (backend) {
        imgw_free(backend->data);
        imgw_free(backend);
    }
}

// 通道数 -> png 的颜色类型
static uint8_t png_color_type(uint32_t channels) {
    switch (channels) {
    case 1: return SPNG_COLOR_TYPE_GRAYSCALE;
    case 2: return SPNG_COLOR_TYPE_GRAYSCALE_ALPHA;
    case 3: return SPNG_COLOR_TYPE_TRUECOLOR;
    default: return SPNG_COLOR_TYPE_TRUECOLOR_ALPHA;
    }
}

// png 只有一帧
static imgw_status_e writer_write(imgw_writer_backend_t* be, const imgw_frame_args_t* args, const uint8_t* frame) {
    imgw_return_val_if_fail(be && args && frame, IMGW_STATUS_ERR_BAD_ARGUMENT);
    imgw_writer_backend_png_t* backend = (imgw_writer_backend_png_t*)be;
    if (backend->data) {
        imgw_error("png: the format does not support more than one frame");
        imgw_set_last_error(IMGW_STATUS_ERR_UNSUPPORTED);
        return IMGW_STATUS_ERR_UNSUPPORTED;
    }
    const uint32_t channels = backend->channels;
    if (!channels || 4 < channels) {
        imgw_set_last_error(IMGW_STATUS_ERR_BAD_ARGUMENT);
        return IMGW_STATUS_ERR_BAD_ARGUMENT;
    }
    const uint64_t size = (uint64_t)args->width * (uint64_t)args->height * (uint64_t)channels;
    if (!size || UINT32_MAX < size || args->size < size) {
        imgw_set_last_error(IMGW_STATUS_ERR_BAD_ARGUMENT);
        return IMGW_STATUS_ERR_BAD_ARGUMENT;
    }

    spng_ctx* ctx = spng_ctx_new2(&g_png_alloc, SPNG_CTX_ENCODER);
    if (!ctx) {
        imgw_set_last_error(IMGW_STATUS_ERR_OUT_OF_MEMORY);
        return IMGW_STATUS_ERR_OUT_OF_MEMORY;
    }
    struct spng_ihdr ihdr = { 0 };
    ihdr.width = args->width;
    ihdr.height = args->height;
    ihdr.bit_depth = 8;
    ihdr.color_type = png_color_type(channels);
    int ret = spng_set_ihdr(ctx, &ihdr);
    if (SPNG_OK == ret) ret = spng_set_option(ctx, SPNG_ENCODE_TO_BUFFER, 1);
    // SPNG_FMT_PNG：像素的布局和 ihdr 完全一样（8 位、通道数相同），spng 不做任何转换
    if (SPNG_OK == ret) ret = spng_encode_image(ctx, frame, (size_t)size, SPNG_FMT_PNG, SPNG_ENCODE_FINALIZE);
    size_t len = 0;
    int err = 0;
    uint8_t* data = SPNG_OK == ret ? (uint8_t*)spng_get_png_buffer(ctx, &len, &err) : NULL;
    if (!data) imgw_error("png: cannot encode: %s", spng_strerror(SPNG_OK != ret ? ret : err));
    // 缓冲区归调用方所有（spng 的分配器就是 imgw 的），ctx 不会再碰它
    spng_ctx_free(ctx);
    if (!data || !len || UINT32_MAX < len) {
        if (data) imgw_free(data);
        imgw_set_last_error(IMGW_STATUS_ERR_ENCODE_FAILED);
        return IMGW_STATUS_ERR_ENCODE_FAILED;
    }
    backend->data = data;
    backend->size = (uint32_t)len;
    return IMGW_STATUS_OK;
}

static uint8_t* writer_finish(imgw_writer_backend_t* be, uint32_t* size) {
    imgw_return_val_if_fail(be, NULL);
    imgw_writer_backend_png_t* backend = (imgw_writer_backend_png_t*)be;
    uint8_t* data = backend->data;
    if (!data || !backend->size) {
        imgw_set_last_error(IMGW_STATUS_ERR_ENCODE_FAILED);
        return NULL;
    }
    if (size) *size = backend->size;
    // 结果交给调用方，后端不再持有它
    backend->data = NULL;
    backend->size = 0;
    return data;
}

imgw_writer_backend_t* imgw_writer_backend_png_new(const imgw_writer_args_t* args) {
    if (!args || IMGW_CODEC_FORMAT_PNG != args->codec) return NULL;
    imgw_writer_backend_png_t* backend = (imgw_writer_backend_png_t*)imgw_return_val_if_malloc_fail(sizeof(imgw_writer_backend_png_t), NULL);
    if (!backend) return NULL;
    // imgw_malloc 不会清零，后端靠 data / size 判断是不是已经写过
    memset(backend, 0, sizeof(imgw_writer_backend_png_t));
    backend->parent.notify = writer_free;
    backend->parent.write = writer_write;
    backend->parent.finish = writer_finish;
    backend->channels = 1u + (uint32_t)args->format;
    return (imgw_writer_backend_t*)backend;
}

#pragma endregion // writer
