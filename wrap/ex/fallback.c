/*
 * fallback - the backend of last resort, built on top of stb_image and
 * stb_image_write.
 *
 * stb_image reads a lot of formats (jpeg, png, bmp, gif, psd, tga, hdr,
 * pict, pnm), it is used when none of the dedicated backends recognized the
 * stream.  stb_image_write writes the formats that have no dedicated backend
 * either (bmp, tga, hdr).
 *
 * The stb libraries are compiled here with static linkage, they are an
 * implementation detail of this file.
 */

#include <limits.h>
#include <string.h>

#include "cter.h"
#include "inner.h"
#include "img.h"

#define STBI_NO_JPEG
#define STBI_NO_PNG
#define STB_IMAGE_STATIC
#define STB_IMAGE_IMPLEMENTATION
#define STBI_MALLOC(sz) imgw_malloc(sz)
#define STBI_REALLOC(p, nsz) imgw_realloc(p, nsz)
#define STBI_FREE(p) imgw_free(p)
#include "stb_image.h"

#define STB_IMAGE_WRITE_STATIC
#define STB_IMAGE_WRITE_IMPLEMENTATION
#define STBIW_MALLOC(sz) imgw_malloc(sz)
#define STBIW_REALLOC(p, nsz) imgw_realloc(p, nsz)
#define STBIW_FREE(p) imgw_free(p)
#include "stb_image_write.h"

#pragma region misc

// 猜一下码流的格式，stb 自己不会说
static imgw_codec_format_e imgw_fallback_detect(const uint8_t* buff, uint32_t size) {
    if (!buff || 2 > size) return IMGW_CODEC_FORMAT_UNKNOW;
    if ('B' == buff[0] && 'M' == buff[1]) return IMGW_CODEC_FORMAT_BMP;
    // if (0xFF == buff[0] && 0xD8 == buff[1]) return IMGW_CODEC_FORMAT_JPEG;
    // if (8 <= size && 0 == memcmp(buff, "\x89PNG\r\n\x1a\n", 8)) return IMGW_CODEC_FORMAT_PNG;
    if (6 <= size && (0 == memcmp(buff, "GIF87a", 6) || 0 == memcmp(buff, "GIF89a", 6))) return IMGW_CODEC_FORMAT_GIF;
    if (4 <= size && 0 == memcmp(buff, "8BPS", 4)) return IMGW_CODEC_FORMAT_PSD;
    if ('P' == buff[0] && '1' <= buff[1] && '6' >= buff[1]) return IMGW_CODEC_FORMAT_PNM;
    if ('#' == buff[0] && '?' == buff[1]) return IMGW_CODEC_FORMAT_HDR;
    // tga 没有头部的标识，只有第二版的文件尾部有
    if (26 <= size && 0 == memcmp(buff + size - 18, "TRUEVISION-XFILE", 16)) return IMGW_CODEC_FORMAT_TGA;
    // tga 的头部：颜色映射的类型（0 或者 1）+ 图片的类型
    if (3 <= size) {
        const uint8_t cmap = buff[1];
        const uint8_t type = buff[2];
        if ((0 == cmap || 1 == cmap) &&
            (1 == type || 2 == type || 3 == type || 9 == type || 10 == type || 11 == type))
            return IMGW_CODEC_FORMAT_TGA;
    }
    return IMGW_CODEC_FORMAT_UNKNOW;
}

#pragma endregion // misc
#pragma region reader

bool imgw_probe_fallback(const uint8_t* buff, uint32_t size) {
    if (!buff || 0 >= size) return false;
    // 认识的格式就试一下
    if (IMGW_CODEC_FORMAT_UNKNOW != imgw_fallback_detect(buff, size)) return true;
    // 专属的后端解不出来的 png 和 jpeg，stb 有时候能解
    if (imgw_probe_png(buff, size) || imgw_probe_jpeg(buff, size)) return true;
    return false;
}

typedef struct _imgw_reader_fallback_backend {
    imgw_reader_backend_t core;
} imgw_reader_fallback_backend_t;

static void imgw_reader_fallback_backend_free(void* be) {
    if (!be) return;
    imgw_reader_backend_t* core = (imgw_reader_backend_t*)be;
    if (core->pixel) imgw_free(core->pixel);
    imgw_free(be);
}

static imgw_status_e imgw_reader_fallback_decode(imgw_reader_backend_t* be, const uint8_t* buff, uint32_t size) {
    if (INT_MAX < size) {
        imgw_error("fallback: the picture is too big");
        return IMGW_STATUS_ERR_OUT_OF_RANGE;
    }
    int w = 0, h = 0, channels = 0;
    // desired_channels 传 0，输出的通道数就是源图的通道数
    stbi_uc* pixels = stbi_load_from_memory(buff, (int)size, &w, &h, &channels, 0);
    if (!pixels) {
        imgw_error("fallback: cannot decode the picture: %s", stbi_failure_reason());
        return IMGW_STATUS_ERR_DECODE_FAILED;
    }
    if (0 >= w || 0 >= h || 1 > channels || 4 < channels) {
        stbi_image_free(pixels);
        return IMGW_STATUS_ERR_DECODE_FAILED;
    }

    imgw_color_format_e color = IMGW_COLOR_FORMAT_RGB;
    switch (channels) {
    case 1: color = IMGW_COLOR_FORMAT_GRAY; break;
    case 2: color = IMGW_COLOR_FORMAT_GRAYA; break;
    case 3: color = IMGW_COLOR_FORMAT_RGB; break;
    case 4: color = IMGW_COLOR_FORMAT_RGBA; break;
    default: break;
    }

    // stb 的分配器就是我们的，缓冲区可以直接交给调用方
    be->pixel = (uint8_t*)pixels;
    be->size = (uint32_t)w * (uint32_t)h * (uint32_t)channels;
    be->width = (uint32_t)w;
    be->height = (uint32_t)h;
    be->format = color;
    be->codec = imgw_fallback_detect(buff, size);
    return IMGW_STATUS_OK;
}

imgw_reader_backend_t* imgw_reader_fallback_backend_new(const uint8_t* buff, uint32_t size) {
    if (!buff || 0 >= size) return NULL;

    imgw_reader_fallback_backend_t* fbe = (imgw_reader_fallback_backend_t*)imgw_malloc(sizeof(imgw_reader_fallback_backend_t));
    if (!fbe) return NULL;
    memset(fbe, 0, sizeof(imgw_reader_fallback_backend_t));
    fbe->core.notify = imgw_reader_fallback_backend_free;

    // 饿汉模式：整个码流在这里就解码完了
    if (IMGW_STATUS_OK == imgw_reader_fallback_decode(&fbe->core, buff, size))
        return (imgw_reader_backend_t*)fbe;

    fbe->core.notify(fbe);
    return NULL;
}

#pragma endregion // reader
#pragma region writer

typedef struct _imgw_writer_fallback_backend {
    imgw_writer_backend_t core;
    imgw_writer_args_t args;
    uint8_t* pixel;
    uint32_t width, height, size;
} imgw_writer_fallback_backend_t;

static void imgw_writer_write_cb(void* arr, void* data, int size) {
    if (arr && data && 0 < size) 
        c_byte_array_append(arr, data, size);
}

static void imgw_writer_fallback_backend_free(void* be) {
    if (!be) return;
    imgw_writer_fallback_backend_t* fbe = (imgw_writer_fallback_backend_t*)be;
    if (fbe->pixel) imgw_free(fbe->pixel);
    imgw_free(be);
}

static imgw_status_e imgw_writer_fallback_write(imgw_writer_backend_t* be, uint32_t width, uint32_t height, const uint8_t* pixel) {
    imgw_writer_fallback_backend_t* fbe = (imgw_writer_fallback_backend_t*)be;
    if (fbe->pixel) {
        imgw_error("fallback: only one frame is supported");
        return IMGW_STATUS_ERR_UNSUPPORTED;
    }
    const uint32_t need = imgw_frame_calc_bytes(width, height, fbe->args.format);
    if (!need) {
        imgw_error("fallback: the size of the picture is too big");
        return IMGW_STATUS_ERR_OUT_OF_RANGE;
    }
    uint8_t* copy = (uint8_t*)imgw_malloc(need);
    if (!copy) return IMGW_STATUS_ERR_OUT_OF_MEMORY;
    memcpy(copy, pixel, need);
    fbe->pixel = copy;
    fbe->width = width;
    fbe->height = height;
    fbe->size = need;
    return IMGW_STATUS_OK;
}

/**
 * 把灰度+alpha 转成 rgba，bmp 不认识两通道的布局。
 */
static uint8_t* imgw_fallback_to_rgba(const uint8_t* pixel, uint32_t count) {
    uint8_t* dst = (uint8_t*)imgw_malloc((size_t)count * 4);
    if (!dst) return NULL;
    for (uint32_t i = 0; i < count; i++) {
        const uint8_t* s = pixel + (size_t)i * 2;
        uint8_t* d = dst + (size_t)i * 4;
        d[0] = s[0];
        d[1] = s[0];
        d[2] = s[0];
        d[3] = s[1];
    }
    return dst;
}

static uint8_t* imgw_writer_fallback_finish(imgw_writer_backend_t* be, uint32_t* size) {
    imgw_writer_fallback_backend_t* fbe = (imgw_writer_fallback_backend_t*)be;
    if (!fbe->pixel) {
        imgw_error("fallback: there is no frame to encode");
        return NULL;
    }

    const uint32_t count = fbe->width * fbe->height;
    const int channels = (int)imgw_format_channels(fbe->args.format);
    c_byte_array_t* arr = c_byte_array_sized_new(IMGW_DEF_BUFF_SIZE);
    int ok = 0;

    switch (fbe->args.codec) {
    case IMGW_CODEC_FORMAT_BMP: {
        // bmp 只有 1、3、4 通道的布局
        const uint8_t* src = fbe->pixel;
        uint8_t* rgba = NULL;
        if (2 == channels) {
            rgba = imgw_fallback_to_rgba(fbe->pixel, count);
            if (!rgba) return NULL;
            src = rgba;
        }
        ok = stbi_write_bmp_to_func(imgw_writer_write_cb, arr, (int)fbe->width, (int)fbe->height, (2 == channels) ? 4 : channels, src);
        if (rgba) imgw_free(rgba);
        break;
    }
    case IMGW_CODEC_FORMAT_TGA:
        ok = stbi_write_tga_to_func(imgw_writer_write_cb, arr, (int)fbe->width, (int)fbe->height, channels, fbe->pixel);
        break;
    case IMGW_CODEC_FORMAT_HDR: {
        // hdr 是浮点的，8 位的像素按照 0..1 来转换
        float* data = (float*)imgw_malloc((size_t)count * 3 * sizeof(float));
        if (!data) return NULL;
        for (uint32_t i = 0; i < count; i++) {
            const uint8_t* s = fbe->pixel + (size_t)i * channels;
            // 灰度的图没有颜色通道，用灰色填上
            const uint8_t r = s[0];
            const uint8_t g = (3 <= channels) ? s[1] : r;
            const uint8_t b = (3 <= channels) ? s[2] : r;
            float* d = data + (size_t)i * 3;
            d[0] = r / 255.0f;
            d[1] = g / 255.0f;
            d[2] = b / 255.0f;
        }
        ok = stbi_write_hdr_to_func(imgw_writer_write_cb, arr, (int)fbe->width, (int)fbe->height, 3, data);
        imgw_free(data);
        break;
    }
    default:
        imgw_error("fallback: unsupported format: %u", fbe->args.codec);
        break;
    }

    if (ok && arr->len) {
        if (size) *size = arr->len;
        return c_byte_array_free(arr, false);
    }

    c_byte_array_free(arr, true);
    return NULL;
}

imgw_writer_backend_t* imgw_writer_fallback_backend_new(const imgw_writer_args_t* args) {
    if (!args) return NULL;
    if (!imgw_format_channels(args->format)) return NULL;
    if (IMGW_CODEC_FORMAT_BMP != args->codec && IMGW_CODEC_FORMAT_TGA != args->codec && IMGW_CODEC_FORMAT_HDR != args->codec)
        return NULL;

    imgw_writer_fallback_backend_t* fbe = (imgw_writer_fallback_backend_t*)imgw_malloc(sizeof(imgw_writer_fallback_backend_t));
    if (!fbe) return NULL;
    memset(fbe, 0, sizeof(imgw_writer_fallback_backend_t));
    fbe->core.write = imgw_writer_fallback_write;
    fbe->core.finish = imgw_writer_fallback_finish;
    fbe->core.notify = imgw_writer_fallback_backend_free;
    fbe->args = *args;
    return (imgw_writer_backend_t*)fbe;
}

#pragma endregion // writer
