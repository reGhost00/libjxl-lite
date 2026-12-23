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

#include <string.h>

#include "imgw.h"
#include "inner.h"
#include "spng.h"
#pragma region misc

// spng 的缓冲区（miniz 的也是）全部走 imgw 的分配器，这样它们都能用
// imgw_free 释放，debug 模式下的分配追踪也看得到它们

static void* SPNG_CDECL png_calloc(size_t count, size_t size) {
    if (!count || !size || size > SIZE_MAX / count) return NULL;
    const size_t total = count * size;
    void* ptr = imgw_malloc(total);
    if (ptr) memset(ptr, 0, total);
    return ptr;
}

static struct spng_alloc g_png_alloc = {
    .malloc_fn = imgw_malloc,
    .realloc_fn = imgw_realloc,
    .calloc_fn = png_calloc,
    .free_fn = imgw_free,
};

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

#pragma endregion // misc
#pragma region reader

typedef struct _imgw_reader_backend_png {
    imgw_reader_backend_t parent;
    imgw_pixel_info_t info;
    uint8_t* pixs;
} imgw_reader_backend_png_t;

static void imgw_reader_backend_png_free(void* usd) {
    if (!usd) return;
    imgw_reader_backend_png_t* sbe = (imgw_reader_backend_png_t*)usd;
    imgw_free(sbe->pixs);
    imgw_free(sbe);
}

static bool imgw_reader_backend_png_query(imgw_reader_backend_t* be, imgw_pixel_info_t* info) {
    imgw_return_val_if_fail(be && info, false);
    imgw_reader_backend_png_t* sbe = (imgw_reader_backend_png_t*)be;
    memcpy(info, &sbe->info, sizeof(imgw_pixel_info_t));
    return true;
}

// 第 idx 帧的像素，返回的是一份拷贝，调用者要用 imgw_free 释放它
static uint8_t* imgw_reader_backend_png_read(imgw_reader_backend_t* be, uint32_t idx, imgw_frame_args_t* args) {
    imgw_return_val_if_fail(be, NULL);
    imgw_reader_backend_png_t* sbe = (imgw_reader_backend_png_t*)be;
    if (IMGW_UNLIKELY(!(sbe->pixs && sbe->info.size))) return NULL;
    uint8_t* copy = imgw_return_val_if_malloc_fail(sbe->info.size, NULL);
    memcpy(copy, sbe->pixs, sbe->info.size);
    if (args) {
        args->width = sbe->info.width;
        args->height = sbe->info.height;
        args->ch = 1u + sbe->info.format;
        args->size = sbe->info.size;
    }
    return copy;
}

static uint8_t* imgw_reader_backend_png_steal(imgw_reader_backend_t* be, uint32_t* size) {
    imgw_return_val_if_fail(be, NULL);
    imgw_reader_backend_png_t* sbe = (imgw_reader_backend_png_t*)be;
    uint8_t* pixs = sbe->pixs;
    if (size) *size = sbe->info.size;
    imgw_free(sbe);
    return pixs;
}

imgw_reader_backend_t* imgw_reader_backend_png_new(const uint8_t* buff, uint32_t size) {
    static const uint8_t signature[] = { 0x89, 'P', 'N', 'G', 0x0d, 0x0a, 0x1a, 0x0a };
    imgw_return_val_if_fail(buff && size && IMGW_DEF_BUFF_SIZE_MIN < size, NULL);
    if (memcmp(buff, signature, sizeof(signature))) return NULL;

    spng_ctx* ctx = spng_ctx_new2(&g_png_alloc, 0);
    if (IMGW_UNLIKELY(!ctx)) {
        imgw_set_last_error(IMGW_STATUS_ERR_OUT_OF_MEMORY);
        return NULL;
    }

    struct spng_ihdr ihdr = { 0 };
    int ret = spng_set_png_buffer(ctx, buff, size);
    if (SPNG_OK == ret) ret = spng_get_ihdr(ctx, &ihdr);
    if (SPNG_OK != ret) {
        imgw_warning("[imgw]png: cannot read the header: %s", spng_strerror(ret));
        spng_ctx_free(ctx);
        imgw_set_last_error(IMGW_STATUS_ERR_DECODE_FAILED);
        return NULL;
    }

    // tRNS 是一块颜色键，spng 只有在解码的时候要求应用它才会把 alpha 填上
    struct spng_trns trns;
    const bool has_trns = !spng_get_trns(ctx, &trns);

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
        else if (has_trns) {
            channels = 2;
            flags = SPNG_DECODE_TRNS;
        }
        else {
            channels = 1;
            flags = 0;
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

    const uint64_t stride = (uint64_t)ihdr.width * (uint64_t)ihdr.height;
    const uint64_t total = stride * (uint64_t)channels;
    if (!total || UINT32_MAX < total) {
        imgw_warning("[imgw]png: size: %lu out of range", total);
        spng_ctx_free(ctx);
        imgw_set_last_error(IMGW_STATUS_ERR_OUT_OF_RANGE);
        return NULL;
    }

    size_t decoded = 0;
    if (!spng_decoded_image_size(ctx, fmt, &decoded)) {
        uint8_t* data = imgw_return_val_if_malloc_fail(decoded, ({
            spng_ctx_free(ctx); NULL;
        }));
        if (!spng_decode_image(ctx, data, decoded, fmt, flags)) {
            if (channels != fmt_channels)
                data = png_narrow_rgba(data, stride, channels);
            imgw_reader_backend_png_t* sbe = imgw_return_val_if_malloc_fail(sizeof(imgw_reader_backend_png_t), NULL);
            spng_ctx_free(ctx);
            sbe->parent.notify = imgw_reader_backend_png_free;
            sbe->parent.query = imgw_reader_backend_png_query;
            sbe->parent.read = imgw_reader_backend_png_read;
            sbe->parent.steal = imgw_reader_backend_png_steal;
            sbe->parent.codec = IMGW_CODEC_FORMAT_PNG;
            sbe->parent.frames = 1;
            sbe->parent.duration = 0;

            sbe->info.format = (channels - 1) & 0b11;
            sbe->info.width = ihdr.width;
            sbe->info.height = ihdr.height;
            sbe->info.size = (uint32_t)total;

            sbe->pixs = data;
            return (imgw_reader_backend_t*)sbe;
        }
    }
    imgw_warning("[imgw]png: decode failed");
    imgw_set_last_error(IMGW_STATUS_ERR_DECODE_FAILED);
    spng_ctx_free(ctx);
    return NULL;
}

#pragma endregion // reader
#pragma region writer

typedef struct _imgw_writer_backend_png {
    imgw_writer_backend_t parent;
    uint8_t* dst;
    uint32_t size;
} imgw_writer_backend_png_t;

static uint8_t* imgw_writer_backend_png_finish(imgw_writer_backend_t* be, uint32_t* size);

static void imgw_writer_backend_png_free(void* be) {
    if (!be) return;
    imgw_writer_backend_png_t* sbe = (imgw_writer_backend_png_t*)be;
    imgw_free(sbe->dst);
    imgw_free(sbe);
}

static imgw_status_e imgw_writer_backend_png_done(imgw_writer_backend_t* be, const imgw_frame_args_t* args, const uint8_t* frame) {
    imgw_warning("[imgw]png: this format does not support multi frame");
    return imgw_set_last_error(IMGW_STATUS_ERR_UNSUPPORTED);
}

static uint8_t* imgw_writer_backend_png_null(imgw_writer_backend_t* be, uint32_t* size) {
    imgw_warning("[imgw]png: No data");
    imgw_set_last_error(IMGW_STATUS_ERR_OPERATION_FAILED);
    return NULL;
}

static imgw_status_e imgw_writer_backend_png_work(imgw_writer_backend_t* be, const imgw_frame_args_t* args, const uint8_t* frame) {
    static const uint32_t def_color_map[] = {SPNG_COLOR_TYPE_GRAYSCALE, SPNG_COLOR_TYPE_GRAYSCALE, SPNG_COLOR_TYPE_GRAYSCALE_ALPHA, SPNG_COLOR_TYPE_TRUECOLOR, SPNG_COLOR_TYPE_TRUECOLOR_ALPHA};
    imgw_return_val_if_fail(be && args && frame, IMGW_STATUS_ERR_BAD_ARGUMENT);
    imgw_writer_backend_png_t* sbe = (imgw_writer_backend_png_t*)be;
    if (IMGW_UNLIKELY(!args->ch || 4 < args->ch)) {
        imgw_warning("[imgw]png: invalid channel %u", args->ch);
        return imgw_set_last_error(IMGW_STATUS_ERR_BAD_ARGUMENT);
    }
    uint64_t need = (uint64_t)args->width * args->height * args->ch;
    if (IMGW_UNLIKELY(!need || UINT32_MAX < need || need != args->size)) {
        imgw_warning("[imgw]png: size out of range or invalid: need: %lu != size: %lu", need, args->size);
        return imgw_set_last_error(IMGW_STATUS_ERR_BAD_ARGUMENT);
    }

    spng_ctx* ctx = spng_ctx_new2(&g_png_alloc, SPNG_CTX_ENCODER);
    if (IMGW_UNLIKELY(!ctx))
        return imgw_set_last_error(IMGW_STATUS_ERR_OUT_OF_MEMORY);

    struct spng_ihdr ihdr = {
        .width = args->width,
        .height = args->height,
        .bit_depth = 8,
        .color_type = def_color_map[args->ch],
    };
    if (!spng_set_ihdr(ctx, &ihdr)) {
        if (!spng_set_option(ctx, SPNG_ENCODE_TO_BUFFER, 1)) {
            if (!spng_encode_image(ctx, frame, need, SPNG_FMT_PNG, SPNG_ENCODE_FINALIZE))
                goto step2;
        }
    }
    imgw_warning("[imgw]png: failed to setup encoder or encode failed");
    return imgw_set_last_error(IMGW_STATUS_ERR_ENCODE_FAILED);
step2:
    int err = 0;
    imgw_status_e rev = IMGW_STATUS_ERR_ENCODE_FAILED;
    sbe->dst = spng_get_png_buffer(ctx, &need, &err);
    if (IMGW_LIKELY(need && sbe->dst)) {
        if (IMGW_LIKELY(UINT32_MAX > need)) {
            be->notify = imgw_writer_backend_png_free;
            be->write = imgw_writer_backend_png_done;
            be->finish = imgw_writer_backend_png_finish;
            sbe->size = (uint32_t)need;
            rev = IMGW_STATUS_OK;
            goto out;
        }
        imgw_warning("[imgw] size out of range: %lu", need);
        rev = IMGW_STATUS_ERR_OUT_OF_RANGE;
    }
    imgw_error("png: cannot encode: %s", spng_strerror(err));
out:
    spng_ctx_free(ctx);
    return imgw_set_last_error(rev);
}

static const imgw_writer_backend_t def_funcs = {
    .notify = imgw_free,
    .write = imgw_writer_backend_png_work,
    .finish = imgw_writer_backend_png_null
};

static uint8_t* imgw_writer_backend_png_finish(imgw_writer_backend_t* be, uint32_t* size) {
    imgw_return_val_if_fail(be, NULL);
    imgw_writer_backend_png_t* sbe = (imgw_writer_backend_png_t*)be;
    memcpy(be, &def_funcs, sizeof(imgw_writer_backend_t));
    if (size) *size = sbe->size;
    return sbe->dst;
}

imgw_writer_backend_t* imgw_writer_backend_png_new(const imgw_writer_args_t* args) {
    imgw_return_val_if_true_status(!args || IMGW_CODEC_FORMAT_PNG != args->codec, IMGW_STATUS_ERR_BAD_ARGUMENT, NULL);
    imgw_writer_backend_t* be = imgw_return_val_if_malloc_fail(sizeof(imgw_writer_backend_png_t), NULL);
    memcpy(be, &def_funcs, sizeof(imgw_writer_backend_t));
    return be;
}

#pragma endregion // writer
