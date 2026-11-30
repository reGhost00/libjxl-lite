/*
 * png - the PNG backend, built on top of spng.
 *
 * spng is a libpng replacement: it decodes and encodes the PNG format
 * without any external dependency.
 *
 * The pixels are always 8 bits per channel, the color format of the picture
 * is the one of the source (gray, gray+alpha, rgb, rgb+alpha), so the
 * indexed pictures are expanded to rgb+alpha and the 16 bits pictures are
 * scaled down to 8 bits.
 *
 * The backend is eager: the whole picture is decoded while the backend is
 * created, so a failure is reported by imgw_reader_backend_png_new() and
 * not later.
 */

#include <string.h>

#include "spng.h"

#include "img.h"
#include "inner.h"
#pragma region misc

static void* imgw_spng_calloc(size_t count, size_t size) {
    if (count && size) {
        const size_t total = count * size;
        void* ptr = imgw_malloc(total);
        if (ptr) {
            memset(ptr, 0, total);
            return ptr;
        }
    }
    return NULL;
}

static struct spng_alloc g_spng_alloc = {
    .malloc_fn = imgw_malloc,
    .realloc_fn = imgw_realloc,
    .calloc_fn = imgw_spng_calloc,
    .free_fn = imgw_free,
};

// png 的签名
static bool imgw_png_probe(const uint8_t* buff, uint32_t size) {
    const uint8_t sig[8] = { 0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A };
    if (!buff || IMGW_DEF_BUFF_SIZE_MIN > size) return false;
    return !memcmp(buff, sig, sizeof(sig));
}

/**
 * Look for the transparency chunk (tRNS).
 *
 * The chunk is always before the image data (IDAT), so the scan can stop
 * there.  Only the headers of the chunks are read, the data is skipped.
 */
static bool imgw_png_has_trns(const uint8_t* buff, uint32_t size) {
    imgw_return_val_if_true(!buff || 16 > size, false);
    // 跳过签名
    uint32_t pos = 8;
    while (pos + 8 <= size) {
        const uint32_t len = ((uint32_t)buff[pos] << 24) | ((uint32_t)buff[pos + 1] << 16) |
                             ((uint32_t)buff[pos + 2] << 8) | (uint32_t)buff[pos + 3];
        const uint8_t* type = buff + pos + 4;
        if (!memcmp(type, "tRNS", 4)) return true;
        // 图像数据后面不会有透明度块了
        if (!memcmp(type, "IDAT", 4)) return false;
        // 长度 + 类型 + 数据 + crc
        const uint64_t next = (uint64_t)pos + 12 + (uint64_t)len;
        if (next > size) return false;
        pos = (uint32_t)next;
    }
    return false;
}

#pragma endregion // misc
#pragma region reader

typedef struct _imgw_reader_backend_png {
    imgw_reader_backend_t parent;
    imgw_pixel_info_t info;
    spng_ctx* ctx;
    uint8_t* pixels;
} imgw_reader_backend_png_t;
/**
 * The gray pictures are decoded as rgb+alpha and converted back afterwards.
 */
typedef enum _imgw_png_gray {
    IMGW_PNG_GRAY_NONE,
    IMGW_PNG_GRAY_GRAY,
    IMGW_PNG_GRAY_ALPHA
} imgw_png_gray_e;

static void imgw_reader_backend_png_free(void* be) {
    if (!be) return;
    imgw_reader_backend_png_t* pbe = (imgw_reader_backend_png_t*)be;
    if (pbe->ctx) spng_ctx_free(pbe->ctx);
    if (pbe->pixels) imgw_free(pbe->pixels);
    imgw_free(be);
}

static bool imgw_reader_backend_png_query(imgw_reader_backend_t* be, imgw_pixel_info_t* info) {
    imgw_return_val_if_fail(be && info, false);
    imgw_reader_backend_png_t* pbe = (imgw_reader_backend_png_t*)be;
    memcpy(info, &pbe->info, sizeof(imgw_pixel_info_t));
    return true;
}

static const uint8_t* imgw_reader_backend_png_read(imgw_reader_backend_t* be, uint32_t* size) {
    imgw_return_val_if_fail(be, NULL);
    imgw_reader_backend_png_t* pbe = (imgw_reader_backend_png_t*)be;
    if (!pbe->pixels) return NULL;
    if (size) *size = pbe->info.size;
    return pbe->pixels;
}

static uint8_t* imgw_reader_backend_png_steal(imgw_reader_backend_t* be, uint32_t* size) {
    imgw_return_val_if_fail(be, NULL);
    imgw_reader_backend_png_t* pbe = (imgw_reader_backend_png_t*)be;
    if (size) *size = pbe->info.size;
    uint8_t* pixels = pbe->pixels;
    // 像素的所有权交给了调用方，后端在这里被销毁
    pbe->pixels = NULL;
    if (pbe->ctx) {
        spng_ctx_free(pbe->ctx);
        pbe->ctx = NULL;
    }
    imgw_free(be);
    return pixels;
}

/**
 * Decide the format of the decoded picture.
 *
 * The indexed pictures are expanded to rgb+alpha, the pictures with a
 * transparency chunk keep their alpha channel.  spng cannot decode a gray
 * picture with more than 8 bits per channel, those are decoded as rgb+alpha
 * and converted back afterwards.
 */
static bool imgw_png_format(const struct spng_ihdr* ihdr, bool trns, imgw_color_format_e* format, int* fmt, imgw_png_gray_e* gray) {
    switch (ihdr->color_type) {
    case SPNG_COLOR_TYPE_GRAYSCALE:
        if (trns) {
            if (8 >= ihdr->bit_depth) {
                // 灰度+透明度，spng 是支持的
                *format = IMGW_COLOR_FORMAT_GRAYA;
                *fmt = SPNG_FMT_GA8;
                return true;
            }
            // 16 位的灰度图只能解成 rgb+alpha
            *format = IMGW_COLOR_FORMAT_GRAY;
            *fmt = SPNG_FMT_RGBA8;
            *gray = IMGW_PNG_GRAY_GRAY;
            return true;
        }
        if (8 >= ihdr->bit_depth) {
            *format = IMGW_COLOR_FORMAT_GRAY;
            *fmt = SPNG_FMT_G8;
            return true;
        }
        *format = IMGW_COLOR_FORMAT_GRAY;
        *fmt = SPNG_FMT_RGBA8;
        *gray = IMGW_PNG_GRAY_GRAY;
        return true;
    case SPNG_COLOR_TYPE_GRAYSCALE_ALPHA:
        // spng 解不了 gray+alpha，先解成 rgb+alpha 再转换回去
        *format = IMGW_COLOR_FORMAT_GRAYA;
        *fmt = SPNG_FMT_RGBA8;
        *gray = IMGW_PNG_GRAY_ALPHA;
        return true;
    case SPNG_COLOR_TYPE_TRUECOLOR:
        if (trns) {
            *format = IMGW_COLOR_FORMAT_RGBA;
            *fmt = SPNG_FMT_RGBA8;
            return true;
        }
        *format = IMGW_COLOR_FORMAT_RGB;
        *fmt = SPNG_FMT_RGB8;
        return true;
    case SPNG_COLOR_TYPE_TRUECOLOR_ALPHA:
        *format = IMGW_COLOR_FORMAT_RGBA;
        *fmt = SPNG_FMT_RGBA8;
        return true;
    case SPNG_COLOR_TYPE_INDEXED:
        // 索引图被展开成 rgb+alpha
        *format = IMGW_COLOR_FORMAT_RGBA;
        *fmt = SPNG_FMT_RGBA8;
        return true;
    default: break;
    }
    return false;
}

/**
 * Convert rgb+alpha into gray (or gray+alpha), the gray picture's three
 * channels are the same.
 */
static uint8_t* imgw_png_rgba_to_gray(const uint8_t* rgba, uint32_t count, imgw_png_gray_e gray) {
    const uint32_t ch = (IMGW_PNG_GRAY_ALPHA == gray) ? 2u : 1u;
    uint8_t* dst = imgw_return_val_if_malloc_fail((size_t)count * ch, NULL);
    if (2 != ch) {
        for (uint32_t i = 0; i < count; i++)
            dst[i * ch] = rgba[i * 4];
        return dst;
    }
    for (uint32_t i = 0; i < count; i++) {
        dst[i * ch] = rgba[i * 4];
        dst[i * ch + 1] = rgba[i * 4 + 3];
    }
    return dst;
}

imgw_reader_backend_t* imgw_reader_backend_png_new(const uint8_t* buff, uint32_t size) {
    imgw_return_val_if_fail(buff && size, NULL);
    if (!imgw_png_probe(buff, size)) return NULL;
    imgw_reader_backend_png_t* pbe = imgw_return_val_if_malloc_fail(sizeof(imgw_reader_backend_png_t), NULL);
    pbe->ctx = spng_ctx_new2(&g_spng_alloc, 0);
    if (!pbe->ctx) {
        imgw_set_last_error(IMGW_STATUS_ERR_OUT_OF_MEMORY);
        goto err1;
    }
    if (spng_set_png_buffer(pbe->ctx, buff, size)) {
        imgw_error("png: the stream is not a valid png");
        imgw_set_last_error(IMGW_STATUS_ERR_DECODE_FAILED);
        goto err2;
    }
    struct spng_ihdr ihdr = {};
    if (spng_get_ihdr(pbe->ctx, &ihdr) || !ihdr.width || !ihdr.height) {
        imgw_error("png: cannot read the header");
        imgw_set_last_error(IMGW_STATUS_ERR_DECODE_FAILED);
        goto err2;
    }
    
    int fmt;
    imgw_color_format_e format;
    imgw_png_gray_e gray = IMGW_PNG_GRAY_NONE;
    const bool trns = imgw_png_has_trns(buff, size);
    if (!imgw_png_format(&ihdr, trns, &format, &fmt, &gray)) {
        imgw_error("png: unsupported color type: %u", (uint32_t)ihdr.color_type);
        imgw_set_last_error(IMGW_STATUS_ERR_UNSUPPORTED);
        goto err2;
    }

    size_t len = 0;
    if (!spng_decoded_image_size(pbe->ctx, fmt, &len) && len && UINT32_MAX - 15 > len) {
        pbe->pixels = imgw_malloc(imgw_calc_align_size(len));
        if (pbe->pixels) goto step2;
        imgw_error("png: memory allocation failed");
        imgw_set_last_error(IMGW_STATUS_ERR_OUT_OF_MEMORY);
        goto err2;
    }
    imgw_error("png: cannot compute the size of the picture or out of range");
    imgw_set_last_error(IMGW_STATUS_ERR_DECODE_FAILED);
    goto err3;
step2:
    const int err = spng_decode_image(pbe->ctx, pbe->pixels, len, fmt, trns ? SPNG_DECODE_TRNS : 0);
    if (err) {
        imgw_error("png: cannot decode the picture: %s", spng_strerror(err));
        imgw_set_last_error(IMGW_STATUS_ERR_DECODE_FAILED);
        goto err3;
    }

    if (gray) {
        // 解出来的是 rgb+alpha，转换回灰度
        const uint32_t count = (uint32_t)(len / 4);
        uint8_t* gp = imgw_png_rgba_to_gray(pbe->pixels, count, gray);
        if (!gp) goto err3;
        imgw_free(pbe->pixels);
        pbe->pixels = gp;
        len = (size_t)count * ((IMGW_PNG_GRAY_ALPHA == gray) ? 2 : 1);
    }
    pbe->parent.notify = imgw_reader_backend_png_free;
    pbe->parent.query = imgw_reader_backend_png_query;
    pbe->parent.read = imgw_reader_backend_png_read;
    pbe->parent.steal = imgw_reader_backend_png_steal;
    pbe->parent.codec = IMGW_CODEC_FORMAT_PNG;

    pbe->info.format = format;
    pbe->info.width = ihdr.width;
    pbe->info.height = ihdr.height;
    pbe->info.size = (uint32_t)len;
    return (imgw_reader_backend_t*)pbe;
err3:
    imgw_free(pbe->pixels);
err2:
    spng_ctx_free(pbe->ctx);
err1:
    imgw_free(pbe);
    return NULL;
}

#pragma endregion // reader
#pragma region writer

/**
 * Encode the picture, the result belongs to the caller.
 */
static uint8_t* imgw_writer_backend_png_encode(imgw_writer_backend_t* be, const uint8_t* src, imgw_writer_args_u* args) {
    imgw_return_val_if_fail(be && src && args, NULL);
    if (!args->input.channels || 4 < args->input.channels) {
        imgw_error("png: unsupported number of channels: %u", args->input.channels);
        imgw_set_last_error(IMGW_STATUS_ERR_UNSUPPORTED);
        return NULL;
    }
    uint64_t size = (uint64_t)args->input.width * args->input.height * args->input.channels;
    if (!size || UINT32_MAX < size) {
        imgw_error("png: the size of the source is out of range");
        imgw_set_last_error(IMGW_STATUS_ERR_OUT_OF_RANGE);
        return NULL;
    }

    uint8_t* png = NULL;
    spng_ctx* ctx = spng_ctx_new2(&g_spng_alloc, SPNG_CTX_ENCODER);
    if (ctx) {
        uint32_t level = imgw_minu(2u * args->input.quality - 1u, 9u);
        spng_set_option(ctx, SPNG_ENCODE_TO_BUFFER, 1);
        spng_set_option(ctx, SPNG_IMG_COMPRESSION_LEVEL, level);

        struct spng_ihdr ihdr = {
            .width = args->input.width,
            .height = args->input.height,
            .bit_depth = 8,
            .color_type = (uint8_t[]){SPNG_COLOR_TYPE_GRAYSCALE, SPNG_COLOR_TYPE_GRAYSCALE_ALPHA, SPNG_COLOR_TYPE_TRUECOLOR, SPNG_COLOR_TYPE_TRUECOLOR_ALPHA}[args->input.channels - 1],
        };
        if (!spng_set_ihdr(ctx, &ihdr)) { 
            if (!spng_encode_image(ctx, src, size, SPNG_FMT_PNG, SPNG_ENCODE_FINALIZE)) {
                int err;
                png = spng_get_png_buffer(ctx, &size, &err);
                if (png) {
                    if (size && UINT32_MAX > size) {
                        args->output.size = (uint32_t)size;
                        goto out;
                    }
                    imgw_error("png: output out of range");
                    imgw_free(png);
                    png = NULL;
                }
                imgw_error("png: cannot get the encoded picture: %s", spng_strerror(err));
            }
            imgw_error("png: cannot encode the picture");
        }
        else
            imgw_error("png: cannot set the header");
        imgw_set_last_error(IMGW_STATUS_ERR_ENCODE_FAILED);
out:
        spng_ctx_free(ctx);   
    }
    return png;
}

imgw_writer_backend_t* imgw_writer_backend_png_new(imgw_codec_format_e codec) {
    imgw_return_val_if_fail(IMGW_CODEC_FORMAT_PNG == codec, NULL);
    imgw_writer_backend_t* pbe = imgw_return_val_if_malloc_fail(sizeof(imgw_writer_backend_t), NULL);
    pbe->notify = imgw_free;
    pbe->encode = imgw_writer_backend_png_encode;
    return pbe;
}

#pragma endregion // writer
