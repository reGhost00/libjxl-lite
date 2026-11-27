/*
 * png - the PNG backend, built on top of spng.
 *
 * spng is a libpng replacement: it decodes and encodes the PNG format
 * without any external dependency.
 *
 * The pixels are always 8 bits per channel, the color format of the picture
 * is the one of the source (gray, gray+alpha, rgb, rgb+alpha), so the
 * indexed pictures are expanded to rgb+alpha.
 */

#include <string.h>

#include "spng.h"

#include "img.h"
#include "inner.h"
#pragma region misc

// spng 用我们的分配器，这样所有的内存都在同一个池子里面
static void* imgw_spng_malloc(size_t size) {
    return imgw_malloc(size);
}

static void* imgw_spng_realloc(void* ptr, size_t size) {
    return imgw_realloc(ptr, size);
}

static void* imgw_spng_calloc(size_t count, size_t size) {
    if (0 == count || 0 == size) return NULL;
    if (SIZE_MAX / count < size) return NULL;
    const size_t total = count * size;
    void* ptr = imgw_malloc(total);
    if (ptr) memset(ptr, 0, total);
    return ptr;
}

static void imgw_spng_free(void* ptr) {
    imgw_free(ptr);
}

static struct spng_alloc g_spng_alloc = {
    .malloc_fn = imgw_spng_malloc,
    .realloc_fn = imgw_spng_realloc,
    .calloc_fn = imgw_spng_calloc,
    .free_fn = imgw_spng_free,
};

// 质量 -> zlib 的压缩级别
static int imgw_png_level(imgw_writer_quality_e quality) {
    switch (quality) {
    case IMGW_WRITER_QUALITY_LOSSLESS: return 9;
    case IMGW_WRITER_QUALITY_LOWEST: return 1;
    case IMGW_WRITER_QUALITY_LOW: return 3;
    case IMGW_WRITER_QUALITY_DEFAULT: return 6;
    case IMGW_WRITER_QUALITY_HIGH: return 8;
    case IMGW_WRITER_QUALITY_HIGHEST: return 9;
    default: break;
    }
    return 6;
}

// 像素的颜色格式 -> png 的颜色类型
static uint8_t imgw_png_color_type(imgw_color_format_e format) {
    switch (format) {
    case IMGW_COLOR_FORMAT_GRAY: return SPNG_COLOR_TYPE_GRAYSCALE;
    case IMGW_COLOR_FORMAT_GRAYA: return SPNG_COLOR_TYPE_GRAYSCALE_ALPHA;
    case IMGW_COLOR_FORMAT_RGB: return SPNG_COLOR_TYPE_TRUECOLOR;
    case IMGW_COLOR_FORMAT_RGBA: return SPNG_COLOR_TYPE_TRUECOLOR_ALPHA;
    default: break;
    }
    return SPNG_COLOR_TYPE_TRUECOLOR_ALPHA;
}

#pragma endregion // misc
#pragma region reader

bool imgw_probe_png(const uint8_t* buff, uint32_t size) {
    static const uint8_t sig[8] = { 0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A };
    if (!buff || 8 > size) return false;
    return 0 == memcmp(buff, sig, sizeof(sig));
}

typedef struct _imgw_reader_png_backend {
    imgw_reader_backend_t core;
} imgw_reader_png_backend_t;

static void imgw_reader_png_backend_free(void* be) {
    if (!be) return;
    imgw_reader_backend_t* core = (imgw_reader_backend_t*)be;
    if (core->pixel) imgw_free(core->pixel);
    imgw_free(be);
}

/**
 * Decode the whole stream.
 *
 * spng 的解码输出格式和源图的格式一致（灰度、灰度+alpha、rgb、rgb+alpha），
 * 只有 16 位的灰度图会先解成 rgba，然后再压回去。
 */
static imgw_status_e imgw_reader_png_decode(imgw_reader_backend_t* be, const uint8_t* buff, uint32_t size) {
    spng_ctx* ctx = spng_ctx_new2(&g_spng_alloc, 0);
    if (!ctx) {
        imgw_error("png: out of memory");
        return IMGW_STATUS_ERR_OUT_OF_MEMORY;
    }
    if (spng_set_png_buffer(ctx, buff, size)) {
        imgw_error("png: the stream is not a valid png");
        spng_ctx_free(ctx);
        return IMGW_STATUS_ERR_DECODE_FAILED;
    }

    struct spng_ihdr ihdr;
    if (spng_get_ihdr(ctx, &ihdr)) {
        imgw_error("png: cannot read the header");
        spng_ctx_free(ctx);
        return IMGW_STATUS_ERR_DECODE_FAILED;
    }
    if (!ihdr.width || !ihdr.height) {
        spng_ctx_free(ctx);
        return IMGW_STATUS_ERR_DECODE_FAILED;
    }

    int fmt = SPNG_FMT_RGBA8;
    imgw_color_format_e color = IMGW_COLOR_FORMAT_RGBA;
    bool reduce = false; // 需要把 rgba 压成 gray / gray+alpha
    switch (ihdr.color_type) {
    case SPNG_COLOR_TYPE_GRAYSCALE:
        if (8 >= ihdr.bit_depth) {
            fmt = SPNG_FMT_G8;
            color = IMGW_COLOR_FORMAT_GRAY;
        }
        else {
            // 16 位的灰度图，spng 只能解成 rgba
            fmt = SPNG_FMT_RGBA8;
            color = IMGW_COLOR_FORMAT_GRAY;
            reduce = true;
        }
        break;
    case SPNG_COLOR_TYPE_GRAYSCALE_ALPHA:
        // spng 的灰度+alpha 输出格式只支持灰度图，这里统一解成 rgba 再压回去
        fmt = SPNG_FMT_RGBA8;
        color = IMGW_COLOR_FORMAT_GRAYA;
        reduce = true;
        break;
    case SPNG_COLOR_TYPE_TRUECOLOR:
        fmt = SPNG_FMT_RGB8;
        color = IMGW_COLOR_FORMAT_RGB;
        break;
    case SPNG_COLOR_TYPE_TRUECOLOR_ALPHA:
        fmt = SPNG_FMT_RGBA8;
        color = IMGW_COLOR_FORMAT_RGBA;
        break;
    case SPNG_COLOR_TYPE_INDEXED:
        fmt = SPNG_FMT_RGBA8;
        color = IMGW_COLOR_FORMAT_RGBA;
        break;
    default:
        imgw_error("png: unsupported color type: %u", ihdr.color_type);
        spng_ctx_free(ctx);
        return IMGW_STATUS_ERR_UNSUPPORTED;
    }

    size_t len = 0;
    if (spng_decoded_image_size(ctx, fmt, &len) || !len) {
        imgw_error("png: cannot compute the size of the picture");
        spng_ctx_free(ctx);
        return IMGW_STATUS_ERR_DECODE_FAILED;
    }
    if (UINT32_MAX < len) {
        imgw_error("png: the picture is too big");
        spng_ctx_free(ctx);
        return IMGW_STATUS_ERR_OUT_OF_RANGE;
    }
    // 宽高相乘的时候不能溢出
    if (UINT32_MAX / ihdr.width < ihdr.height) {
        imgw_error("png: the picture is too big");
        spng_ctx_free(ctx);
        return IMGW_STATUS_ERR_OUT_OF_RANGE;
    }
    uint8_t* pixel = (uint8_t*)imgw_malloc(len);
    if (!pixel) {
        spng_ctx_free(ctx);
        return IMGW_STATUS_ERR_OUT_OF_MEMORY;
    }
    if (spng_decode_image(ctx, pixel, len, fmt, 0)) {
        imgw_error("png: cannot decode the picture");
        imgw_free(pixel);
        spng_ctx_free(ctx);
        return IMGW_STATUS_ERR_DECODE_FAILED;
    }
    spng_ctx_free(ctx);

    if (reduce) {
        // 灰度的图：把 rgba 压成 gray（或者 gray+alpha）
        const uint32_t count = ihdr.width * ihdr.height;
        const uint32_t channels = imgw_format_channels(color);
        uint8_t* dst = pixel;
        const uint8_t* src = pixel;
        for (uint32_t i = 0; i < count; i++) {
            dst[0] = src[0];
            if (IMGW_COLOR_FORMAT_GRAYA == color) dst[1] = src[3];
            dst += channels;
            src += 4;
        }
        const size_t need = (size_t)count * channels;
        if (need < len) {
            // 缓冲区缩小了，realloc 失败的话还是用原来的（多出来的部分不用）
            uint8_t* shrunk = (uint8_t*)imgw_realloc(pixel, need);
            if (shrunk) pixel = shrunk;
            len = need;
        }
    }

    be->pixel = pixel;
    be->size = (uint32_t)len;
    be->width = ihdr.width;
    be->height = ihdr.height;
    be->format = color;
    be->codec = IMGW_CODEC_FORMAT_PNG;
    return IMGW_STATUS_OK;
}

imgw_reader_backend_t* imgw_reader_png_backend_new(const uint8_t* buff, uint32_t size) {
    if (!buff || 8 > size) return NULL;
    if (!imgw_probe_png(buff, size)) return NULL;

    imgw_reader_png_backend_t* pbe = (imgw_reader_png_backend_t*)imgw_malloc(sizeof(imgw_reader_png_backend_t));
    if (!pbe) {
        imgw_set_last_error(IMGW_STATUS_ERR_OUT_OF_MEMORY);
        return NULL;
    }
    memset(pbe, 0, sizeof(imgw_reader_png_backend_t));
    pbe->core.notify = imgw_reader_png_backend_free;

    // 饿汉模式：整个码流在这里就解码完了
    const imgw_status_e st = imgw_reader_png_decode(&pbe->core, buff, size);
    if (IMGW_STATUS_OK == st) return (imgw_reader_backend_t*)pbe;

    imgw_set_last_error(st);
    pbe->core.notify(pbe);
    return NULL;
}

#pragma endregion // reader
#pragma region writer

typedef struct _imgw_writer_png_backend {
    imgw_writer_backend_t core;
    imgw_writer_args_t args;
    uint8_t* pixel;
    uint32_t width, height, size;
} imgw_writer_png_backend_t;

static void imgw_writer_png_backend_free(void* be) {
    if (!be) return;
    imgw_writer_png_backend_t* pbe = (imgw_writer_png_backend_t*)be;
    if (pbe->pixel) imgw_free(pbe->pixel);
    imgw_free(be);
}

static imgw_status_e imgw_writer_png_write(imgw_writer_backend_t* be, uint32_t width, uint32_t height, const uint8_t* pixel) {
    imgw_writer_png_backend_t* pbe = (imgw_writer_png_backend_t*)be;
    if (pbe->pixel) {
        imgw_error("png: only one frame is supported");
        return IMGW_STATUS_ERR_UNSUPPORTED;
    }
    const uint32_t need = imgw_frame_calc_bytes(width, height, pbe->args.format);
    if (!need) {
        imgw_error("png: the size of the picture is too big");
        return IMGW_STATUS_ERR_OUT_OF_RANGE;
    }
    uint8_t* copy = (uint8_t*)imgw_malloc(need);
    if (!copy) return IMGW_STATUS_ERR_OUT_OF_MEMORY;
    memcpy(copy, pixel, need);
    pbe->pixel = copy;
    pbe->width = width;
    pbe->height = height;
    pbe->size = need;
    return IMGW_STATUS_OK;
}

static uint8_t* imgw_writer_png_finish(imgw_writer_backend_t* be, uint32_t* size) {
    imgw_writer_png_backend_t* pbe = (imgw_writer_png_backend_t*)be;
    if (!pbe->pixel) {
        imgw_error("png: there is no frame to encode");
        return NULL;
    }

    spng_ctx* ctx = spng_ctx_new2(&g_spng_alloc, SPNG_CTX_ENCODER);
    if (!ctx) {
        imgw_error("png: out of memory");
        return NULL;
    }
    spng_set_option(ctx, SPNG_ENCODE_TO_BUFFER, 1);
    spng_set_option(ctx, SPNG_IMG_COMPRESSION_LEVEL, imgw_png_level(pbe->args.quality));

    struct spng_ihdr ihdr = { 0 };
    ihdr.width = pbe->width;
    ihdr.height = pbe->height;
    ihdr.bit_depth = 8;
    ihdr.color_type = imgw_png_color_type(pbe->args.format);
    ihdr.compression_method = 0;
    ihdr.filter_method = 0;
    ihdr.interlace_method = 0;
    if (spng_set_ihdr(ctx, &ihdr)) {
        imgw_error("png: cannot set the header");
        spng_ctx_free(ctx);
        return NULL;
    }

    // SPNG_FMT_PNG 表示输入的数据就是 png 的原始布局
    if (spng_encode_image(ctx, pbe->pixel, pbe->size, SPNG_FMT_PNG, SPNG_ENCODE_FINALIZE)) {
        imgw_error("png: cannot encode the picture");
        spng_ctx_free(ctx);
        return NULL;
    }

    size_t len = 0;
    int err = 0;
    void* png = spng_get_png_buffer(ctx, &len, &err);
    spng_ctx_free(ctx);
    if (!png || !len) {
        imgw_error("png: cannot get the encoded picture: %s", spng_strerror(err));
        // spng 把缓冲区的所有权交给了调用方，这里要自己释放
        if (png) imgw_free(png);
        return NULL;
    }
    // 缓冲区是 spng 用我们的分配器分配的，可以直接交给调用方
    if (size) *size = (uint32_t)len;
    return (uint8_t*)png;
}

imgw_writer_backend_t* imgw_writer_png_backend_new(const imgw_writer_args_t* args) {
    if (!args) return NULL;
    if (!imgw_format_channels(args->format)) return NULL;

    imgw_writer_png_backend_t* pbe = (imgw_writer_png_backend_t*)imgw_malloc(sizeof(imgw_writer_png_backend_t));
    if (!pbe) return NULL;
    memset(pbe, 0, sizeof(imgw_writer_png_backend_t));
    pbe->core.write = imgw_writer_png_write;
    pbe->core.finish = imgw_writer_png_finish;
    pbe->core.notify = imgw_writer_png_backend_free;
    pbe->args = *args;
    return (imgw_writer_backend_t*)pbe;
}

#pragma endregion // writer
