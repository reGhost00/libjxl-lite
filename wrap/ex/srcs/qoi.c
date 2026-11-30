/*
 * qoi - the QOI backend.
 *
 * QOI ("Quite OK Image") is a lossless format: the pixels are never changed,
 * only the way they are packed is.
 *
 * The format only knows about rgb and rgb+alpha, so the gray pictures are
 * converted before they are encoded.
 *
 * The backend is eager: the whole picture is decoded while the backend is
 * created, so a failure is reported by imgw_reader_backend_qoi_new() and
 * not later.
 */

#include <string.h>

#include "img.h"
#include "inner.h"

#define QOI_NO_STDIO
#define QOI_MALLOC(sz) imgw_malloc(sz)
#define QOI_FREE(p) imgw_free(p)
#define QOI_IMPLEMENTATION
#include "qoi.h"

#pragma region misc

// qoi 的签名
static bool imgw_qoi_probe(const uint8_t* buff, uint32_t size) {
    const uint8_t sig[4] = { 'q', 'o', 'i', 'f' };
    if (!buff || IMGW_DEF_BUFF_SIZE_MIN > size) return false;
    return 0 == memcmp(buff, sig, sizeof(sig));
}

// /**
//  * Convert the gray pictures to rgb (or rgb+alpha), the format only knows
//  * about these two.
//  */
// static uint8_t* imgw_qoi_convert(const uint8_t* pixel, uint32_t width, uint32_t height, imgw_color_format_e format, uint32_t* size) {
//     const uint32_t count = width * height;
//     const uint32_t src_channels = imgw_format_channels(format);
//     const uint32_t dst_channels = (IMGW_COLOR_FORMAT_GRAYA == format) ? 4u : 3u;
//     // 乘法不能溢出
//     if (UINT32_MAX / dst_channels < count) return NULL;
//     uint8_t* dst = (uint8_t*)imgw_malloc((size_t)count * dst_channels);
//     if (!dst) return NULL;
//     for (uint32_t i = 0; i < count; i++) {
//         const uint8_t* s = pixel + (size_t)i * src_channels;
//         uint8_t* d = dst + (size_t)i * dst_channels;
//         d[0] = s[0];
//         d[1] = s[0];
//         d[2] = s[0];
//         if (4 == dst_channels) d[3] = (2 == src_channels) ? s[1] : 0xFF;
//     }
//     if (size) *size = count * dst_channels;
//     return dst;
// }

#pragma endregion // misc
#pragma region reader

typedef struct _imgw_reader_backend_qoi {
    imgw_reader_backend_t parent;
    imgw_pixel_info_t info;
    uint8_t* pixels;
} imgw_reader_backend_qoi_t;

static void imgw_reader_backend_qoi_free(void* be) {
    if (!be) return;
    imgw_reader_backend_qoi_t* qbe = (imgw_reader_backend_qoi_t*)be;
    imgw_free(qbe->pixels);
    imgw_free(be);
}

static bool imgw_reader_backend_qoi_query(imgw_reader_backend_t* be, imgw_pixel_info_t* info) {
    imgw_return_val_if_fail(be && info, false);
    imgw_reader_backend_qoi_t* qbe = (imgw_reader_backend_qoi_t*)be;
    memcpy(info, &qbe->info, sizeof(imgw_pixel_info_t));
    return true;
}

static const uint8_t* imgw_reader_backend_qoi_read(imgw_reader_backend_t* be, uint32_t* size) {
    imgw_return_val_if_fail(be, NULL);
    imgw_reader_backend_qoi_t* qbe = (imgw_reader_backend_qoi_t*)be;
    if (size) *size = qbe->info.size;
    return qbe->pixels;
}

static uint8_t* imgw_reader_backend_qoi_steal(imgw_reader_backend_t* be, uint32_t* size) {
    imgw_return_val_if_fail(be, NULL);
    imgw_reader_backend_qoi_t* qbe = (imgw_reader_backend_qoi_t*)be;
    if (size) *size = qbe->info.size;
    uint8_t* pixels = qbe->pixels;
    imgw_free(be);
    return pixels;
}

imgw_reader_backend_t* imgw_reader_backend_qoi_new(const uint8_t* buff, uint32_t size) {
    // 不是 qoi 就不算错误，交给别的后端
    if (!imgw_qoi_probe(buff, size)) return NULL;
    if (INT32_MAX < size) {
        imgw_error("qoi: the picture is too big");
        imgw_set_last_error(IMGW_STATUS_ERR_OUT_OF_RANGE);
        return NULL;
    }

    qoi_desc desc = {};
    uint8_t* pixels = (uint8_t*)qoi_decode(buff, (int)size, &desc, 0);
    if (!pixels) {
        imgw_error("qoi: cannot decode the picture");
        imgw_set_last_error(IMGW_STATUS_ERR_DECODE_FAILED);
        return NULL;
    }
    if (!desc.width || !desc.height || (3 != desc.channels && 4 != desc.channels)) {
        imgw_error("qoi: invalid picture: %ux%u, %u channels", desc.width, desc.height, desc.channels);
        imgw_set_last_error(IMGW_STATUS_ERR_DECODE_FAILED);
        goto out;
    }
    // 像素的大小不能溢出
    const uint64_t total = (uint64_t)desc.width * (uint64_t)desc.height * (uint64_t)desc.channels;
    if (UINT32_MAX < total) {
        imgw_error("qoi: the picture is too big");
        imgw_set_last_error(IMGW_STATUS_ERR_OUT_OF_RANGE);
        goto out;
    }

    imgw_reader_backend_qoi_t* qbe = (imgw_reader_backend_qoi_t*)imgw_malloc(sizeof(imgw_reader_backend_qoi_t));
    if (!qbe) {
        imgw_set_last_error(IMGW_STATUS_ERR_OUT_OF_MEMORY);
        goto out;
    }
    qbe->parent.notify = imgw_reader_backend_qoi_free;
    qbe->parent.query = imgw_reader_backend_qoi_query;
    qbe->parent.read = imgw_reader_backend_qoi_read;
    qbe->parent.steal = imgw_reader_backend_qoi_steal;
    qbe->parent.codec = IMGW_CODEC_FORMAT_QOI;

    qbe->info.format = (3 == desc.channels) ? IMGW_COLOR_FORMAT_RGB : IMGW_COLOR_FORMAT_RGBA;
    qbe->info.width = desc.width;
    qbe->info.height = desc.height;
    qbe->info.size = (uint32_t)total;
    qbe->pixels = pixels;
    return (imgw_reader_backend_t*)qbe;
out:
    imgw_free(pixels);
    return NULL;
}

#pragma endregion // reader
#pragma region writer

/**
 * Encode the picture, the result belongs to the caller.
 */
static uint8_t* imgw_writer_backend_qoi_encode(imgw_writer_backend_t* be, const uint8_t* src, imgw_writer_args_u* args) {
    imgw_return_val_if_fail(be && src && args, NULL);
    if (!args->input.channels || 4 < args->input.channels) {
        imgw_error("qoi: unsupported number of channels: %u", args->input.channels);
        imgw_set_last_error(IMGW_STATUS_ERR_UNSUPPORTED);
        return NULL;    
    }

    qoi_desc desc = {
        .width = args->input.width,
        .height = args->input.height,
        .channels = imgw_maxu(3, args->input.channels)
    };
    uint64_t size = (uint64_t)args->input.width * args->input.height * desc.channels;
    if (!size || UINT32_MAX < size) {
        imgw_error("qoi: the size of the source is out of range");
        imgw_set_last_error(IMGW_STATUS_ERR_OUT_OF_RANGE);
        return NULL;
    }

    int len = 0;
    if (desc.channels != args->input.channels) {
        uint32_t stride = args->input.width * args->input.height;
        uint8_t* tmp = 2 != args->input.channels ? imgw_misc_g_to_rgb(src, stride) : imgw_misc_ga_to_rgb(src, stride);
        if (tmp) {
            uint8_t* blob = qoi_encode(tmp, &desc, &len);
            imgw_free(tmp);
            if (blob && 0 < len) {
                args->output.size = len;
                return blob;
            }
        }
        goto out;
    }
    uint8_t* blob = qoi_encode(src, &desc, &len);
    if (blob && 0 < len) {
        args->output.size = len;
        return blob;
    }
out:
    imgw_error("qoi: cannot encode the picture");
    imgw_set_last_error(IMGW_STATUS_ERR_ENCODE_FAILED);
    return NULL;
}
#ifdef df
    const uint32_t channels = args->input.channels;
    const imgw_color_format_e format = imgw_format_from_channels(channels);
    if (IMGW_COLOR_FORMAT_CNT == format) {
        imgw_error("qoi: unsupported number of channels: %u", channels);
        imgw_set_last_error(IMGW_STATUS_ERR_UNSUPPORTED);
        return NULL;
    }
    const uint32_t need = imgw_frame_calc_bytes(args->input.width, args->input.height, format);
    if (!need) {
        imgw_error("qoi: the size of the picture is out of range");
        imgw_set_last_error(IMGW_STATUS_ERR_OUT_OF_RANGE);
        return NULL;
    }

    // 格式只有 rgb 和 rgb+alpha，灰度的图要先转换
    uint8_t* converted = NULL;
    const uint8_t* pixels = src;
    uint32_t size = need;
    uint32_t dst_channels = channels;
    if (IMGW_COLOR_FORMAT_RGB != format && IMGW_COLOR_FORMAT_RGBA != format) {
        converted = imgw_qoi_convert(src, args->input.width, args->input.height, format, &size);
        if (!converted) {
            imgw_error("qoi: cannot convert the picture");
            imgw_set_last_error(IMGW_STATUS_ERR_OUT_OF_MEMORY);
            return NULL;
        }
        pixels = converted;
        dst_channels = (IMGW_COLOR_FORMAT_GRAYA == format) ? 4u : 3u;
    }

    qoi_desc desc;
    memset(&desc, 0, sizeof(desc));
    desc.width = args->input.width;
    desc.height = args->input.height;
    desc.channels = (uint8_t)dst_channels;
    desc.colorspace = QOI_SRGB;

    int len = 0;
    void* blob = qoi_encode(pixels, &desc, &len);
    if (converted) imgw_free(converted);
    if (!blob || 0 >= len) {
        imgw_error("qoi: cannot encode the picture");
        if (blob) imgw_free(blob);
        imgw_set_last_error(IMGW_STATUS_ERR_ENCODE_FAILED);
        return NULL;
    }
    // qoi 的缓冲区是 imgw_malloc 分配的，可以直接交给调用方
    args->output.size = (uint32_t)len;
    args->output.width = args->input.width;
    args->output.height = args->input.height;
    return (uint8_t*)blob;
}
#endif
imgw_writer_backend_t* imgw_writer_backend_qoi_new(imgw_codec_format_e codec) {
    imgw_return_val_if_fail(IMGW_CODEC_FORMAT_QOI == codec, NULL);
    imgw_writer_backend_t* qbe = (imgw_writer_backend_t*)imgw_malloc(sizeof(imgw_writer_backend_t));
    if (!qbe) return NULL;
    qbe->notify = imgw_free;
    qbe->encode = imgw_writer_backend_qoi_encode;
    return qbe;
}

#pragma endregion // writer
