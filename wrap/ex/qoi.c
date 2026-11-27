/*
 * qoi - the QOI backend.
 *
 * QOI ("Quite OK Image") is a lossless format: the pixels are never changed,
 * only the way they are packed is.
 *
 * The format only knows about rgb and rgb+alpha, so the gray pictures are
 * converted before they are encoded.
 */

#include <string.h>

#include "img.h"
#include "inner.h"

// qoi 的实现只在一个文件里面编译
#define QOI_IMPLEMENTATION
#define QOI_NO_STDIO
#define QOI_MALLOC(sz) imgw_malloc(sz)
#define QOI_FREE(p) imgw_free(p)
#include "qoi.h"

#pragma region reader

bool imgw_probe_qoi(const uint8_t* buff, uint32_t size) {
    if (!buff || 14 > size) return false;
    return 'q' == buff[0] && 'o' == buff[1] && 'i' == buff[2] && 'f' == buff[3];
}

typedef struct _imgw_reader_qoi_backend {
    imgw_reader_backend_t core;
} imgw_reader_qoi_backend_t;

static void imgw_reader_qoi_backend_free(void* be) {
    if (!be) return;
    imgw_reader_backend_t* core = (imgw_reader_backend_t*)be;
    if (core->pixel) imgw_free(core->pixel);
    imgw_free(be);
}

static imgw_status_e imgw_reader_qoi_decode(imgw_reader_backend_t* be, const uint8_t* buff, uint32_t size) {
    qoi_desc desc;
    memset(&desc, 0, sizeof(desc));
    // channels 传 0，输出的通道数就是文件头里面写的
    void* pixels = qoi_decode(buff, (int)size, &desc, 0);
    if (!pixels) {
        imgw_error("qoi: cannot decode the picture");
        return IMGW_STATUS_ERR_DECODE_FAILED;
    }
    if (!desc.width || !desc.height || 3 > desc.channels || 4 < desc.channels) {
        imgw_free(pixels);
        return IMGW_STATUS_ERR_DECODE_FAILED;
    }

    const uint32_t len = desc.width * desc.height * desc.channels;
    // qoi 的缓冲区是 imgw_malloc 分配的，可以直接交给调用方
    be->pixel = (uint8_t*)pixels;
    be->size = len;
    be->width = desc.width;
    be->height = desc.height;
    be->format = (4 == desc.channels) ? IMGW_COLOR_FORMAT_RGBA : IMGW_COLOR_FORMAT_RGB;
    be->codec = IMGW_CODEC_FORMAT_QOI;
    return IMGW_STATUS_OK;
}

imgw_reader_backend_t* imgw_reader_qoi_backend_new(const uint8_t* buff, uint32_t size) {
    if (!buff || 14 > size) return NULL;
    if (!imgw_probe_qoi(buff, size)) return NULL;

    imgw_reader_qoi_backend_t* qbe = (imgw_reader_qoi_backend_t*)imgw_malloc(sizeof(imgw_reader_qoi_backend_t));
    if (!qbe) return NULL;
    memset(qbe, 0, sizeof(imgw_reader_qoi_backend_t));
    qbe->core.notify = imgw_reader_qoi_backend_free;

    // 饿汉模式：整个码流在这里就解码完了
    if (IMGW_STATUS_OK == imgw_reader_qoi_decode(&qbe->core, buff, size))
        return (imgw_reader_backend_t*)qbe;

    qbe->core.notify(qbe);
    return NULL;
}

#pragma endregion // reader
#pragma region writer

typedef struct _imgw_writer_qoi_backend {
    imgw_writer_backend_t core;
    imgw_writer_args_t args;
    uint8_t* pixel;
    uint32_t width, height, size;
} imgw_writer_qoi_backend_t;

static void imgw_writer_qoi_backend_free(void* be) {
    if (!be) return;
    imgw_writer_qoi_backend_t* qbe = (imgw_writer_qoi_backend_t*)be;
    if (qbe->pixel) imgw_free(qbe->pixel);
    imgw_free(be);
}

/**
 * Convert the gray pictures to rgb (or rgb+alpha), the format only knows
 * about these two.
 */
static uint8_t* imgw_qoi_convert(const uint8_t* pixel, uint32_t width, uint32_t height, imgw_color_format_e format, uint32_t* size) {
    const uint32_t count = width * height;
    const uint32_t src_channels = imgw_format_channels(format);
    const uint32_t dst_channels = (IMGW_COLOR_FORMAT_GRAYA == format) ? 4u : 3u;
    // 乘法不能溢出
    if (UINT32_MAX / dst_channels < count) return NULL;
    uint8_t* dst = (uint8_t*)imgw_malloc((size_t)count * dst_channels);
    if (!dst) return NULL;
    for (uint32_t i = 0; i < count; i++) {
        const uint8_t* s = pixel + (size_t)i * src_channels;
        uint8_t* d = dst + (size_t)i * dst_channels;
        d[0] = s[0];
        d[1] = s[0];
        d[2] = s[0];
        if (4 == dst_channels) d[3] = (2 == src_channels) ? s[1] : 0xFF;
    }
    if (size) *size = count * dst_channels;
    return dst;
}

static imgw_status_e imgw_writer_qoi_write(imgw_writer_backend_t* be, uint32_t width, uint32_t height, const uint8_t* pixel) {
    imgw_writer_qoi_backend_t* qbe = (imgw_writer_qoi_backend_t*)be;
    if (qbe->pixel) {
        imgw_error("qoi: only one frame is supported");
        return IMGW_STATUS_ERR_UNSUPPORTED;
    }
    const uint32_t need = imgw_frame_calc_bytes(width, height, qbe->args.format);
    if (!need) {
        imgw_error("qoi: the size of the picture is too big");
        return IMGW_STATUS_ERR_OUT_OF_RANGE;
    }

    const uint8_t* src = pixel;
    uint32_t size = need;
    uint8_t* converted = NULL;
    if (IMGW_COLOR_FORMAT_RGB != qbe->args.format && IMGW_COLOR_FORMAT_RGBA != qbe->args.format) {
        converted = imgw_qoi_convert(pixel, width, height, qbe->args.format, &size);
        if (!converted) return IMGW_STATUS_ERR_OUT_OF_MEMORY;
        src = converted;
    }

    uint8_t* copy = (uint8_t*)imgw_malloc(size);
    if (!copy) {
        if (converted) imgw_free(converted);
        return IMGW_STATUS_ERR_OUT_OF_MEMORY;
    }
    memcpy(copy, src, size);
    if (converted) imgw_free(converted);

    qbe->pixel = copy;
    qbe->width = width;
    qbe->height = height;
    qbe->size = size;
    return IMGW_STATUS_OK;
}

static uint8_t* imgw_writer_qoi_finish(imgw_writer_backend_t* be, uint32_t* size) {
    imgw_writer_qoi_backend_t* qbe = (imgw_writer_qoi_backend_t*)be;
    if (!qbe->pixel) {
        imgw_error("qoi: there is no frame to encode");
        return NULL;
    }

    qoi_desc desc;
    memset(&desc, 0, sizeof(desc));
    desc.width = qbe->width;
    desc.height = qbe->height;
    // 通道数是从像素的大小算出来的
    const uint32_t count = qbe->width * qbe->height;
    desc.channels = (uint8_t)(count ? (qbe->size / count) : 0);
    desc.colorspace = QOI_SRGB;
    if (3 > desc.channels || 4 < desc.channels) {
        imgw_error("qoi: invalid number of channels: %u", desc.channels);
        return NULL;
    }

    int len = 0;
    void* blob = qoi_encode(qbe->pixel, &desc, &len);
    if (!blob || 0 >= len) {
        imgw_error("qoi: cannot encode the picture");
        if (blob) imgw_free(blob);
        return NULL;
    }
    // qoi 的缓冲区是 imgw_malloc 分配的，可以直接交给调用方
    if (size) *size = (uint32_t)len;
    return (uint8_t*)blob;
}

imgw_writer_backend_t* imgw_writer_qoi_backend_new(const imgw_writer_args_t* args) {
    if (!args) return NULL;
    if (!imgw_format_channels(args->format)) return NULL;

    imgw_writer_qoi_backend_t* qbe = (imgw_writer_qoi_backend_t*)imgw_malloc(sizeof(imgw_writer_qoi_backend_t));
    if (!qbe) return NULL;
    memset(qbe, 0, sizeof(imgw_writer_qoi_backend_t));
    qbe->core.write = imgw_writer_qoi_write;
    qbe->core.finish = imgw_writer_qoi_finish;
    qbe->core.notify = imgw_writer_qoi_backend_free;
    qbe->args = *args;
    return (imgw_writer_backend_t*)qbe;
}

#pragma endregion // writer
