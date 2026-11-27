/*
 * jxll - the JPEG / JPEG XL backend.
 *
 * The codec itself is implemented by the wrap library (jxlw), this file only
 * adapts it to the imgw interfaces: the same eager reader / eager writer
 * model, the same status codes.
 *
 * The layout of this file mirrors the other backends:
 *   - a "probe" function that recognizes the format,
 *   - an eager reader: the whole picture is decoded when the reader is created,
 *   - an eager writer: the picture is encoded when the writer is released.
 */

#include <string.h>

#include "img.h"
#include "inner.h"
#include "jxlw.h"

#pragma region misc

// jxlw 的颜色格式和我们的枚举顺序是一样的，但是转换的时候还是显式写出来
static imgw_color_format_e imgw_jxll_format(jxlw_color_format_e format) {
    switch (format) {
    case JXLW_COLOR_FORMAT_GRAY: return IMGW_COLOR_FORMAT_GRAY;
    case JXLW_COLOR_FORMAT_GRAYA: return IMGW_COLOR_FORMAT_GRAYA;
    case JXLW_COLOR_FORMAT_RGB: return IMGW_COLOR_FORMAT_RGB;
    case JXLW_COLOR_FORMAT_RGBA: return IMGW_COLOR_FORMAT_RGBA;
    default: break;
    }
    return IMGW_COLOR_FORMAT_RGB;
}

// 两个枚举的顺序是一样的
static jxlw_writer_quality_e imgw_jxll_quality(imgw_writer_quality_e quality) {
    switch (quality) {
    case IMGW_WRITER_QUALITY_LOSSLESS: return JXLW_WRITER_QUALITY_LOSSLESS;
    case IMGW_WRITER_QUALITY_LOWEST: return JXLW_WRITER_QUALITY_LOWEST;
    case IMGW_WRITER_QUALITY_LOW: return JXLW_WRITER_QUALITY_LOW;
    case IMGW_WRITER_QUALITY_DEFAULT: return JXLW_WRITER_QUALITY_DEFAULT;
    case IMGW_WRITER_QUALITY_HIGH: return JXLW_WRITER_QUALITY_HEIGHT;
    case IMGW_WRITER_QUALITY_HIGHEST: return JXLW_WRITER_QUALITY_HEIGEST;
    default: break;
    }
    return JXLW_WRITER_QUALITY_DEFAULT;
}

#pragma endregion // misc
#pragma region reader

bool imgw_probe_jxl(const uint8_t* buff, uint32_t size) {
    if (!buff || 2 > size) return false;
    // 裸码流：0xFF 0x0A
    if (0xFF == buff[0] && 0x0A == buff[1]) return true;
    // 容器：00 00 00 0C 'J' 'X' 'L' ' ' 0D 0A 87 0A
    static const uint8_t sig[12] = { 0x00, 0x00, 0x00, 0x0C, 'J', 'X', 'L', ' ', 0x0D, 0x0A, 0x87, 0x0A };
    if (12 <= size && 0 == memcmp(buff, sig, sizeof(sig))) return true;
    return false;
}

bool imgw_probe_jpeg(const uint8_t* buff, uint32_t size) {
    if (!buff || 2 > size) return false;
    return 0xFF == buff[0] && 0xD8 == buff[1];
}

typedef struct _imgw_reader_jxll_backend {
    imgw_reader_backend_t core;
} imgw_reader_jxll_backend_t;

static void imgw_reader_jxll_backend_free(void* be) {
    if (!be) return;
    imgw_reader_backend_t* core = (imgw_reader_backend_t*)be;
    if (core->pixel) imgw_free(core->pixel);
    imgw_free(be);
}

/**
 * Decode the whole stream with the wrap library.
 *
 * The wrap library owns its memory, so the pixels are copied into a buffer
 * of ours before they are handed over.
 */
static imgw_status_e imgw_reader_jxll_decode(imgw_reader_backend_t* be, const uint8_t* buff, uint32_t size) {
    jxlw_reader_t* rd = jxlw_reader_new_from_memory(buff, size);
    if (!rd) {
        imgw_error("jxll: cannot decode the stream: %s", jxlw_get_status_string(jxlw_get_last_error()));
        return IMGW_STATUS_ERR_DECODE_FAILED;
    }

    jxlw_reader_args_t rargs;
    if (!jxlw_reader_get_args(rd, &rargs)) {
        imgw_error("jxll: cannot read the arguments: %s", jxlw_get_status_string(jxlw_get_last_error()));
        jxlw_reader_unref(rd);
        return IMGW_STATUS_ERR_DECODE_FAILED;
    }

    jxlw_frame_args_t fargs;
    uint8_t* frame = jxlw_reader_read_frame(rd, 0, &fargs);
    jxlw_reader_unref(rd);
    if (!frame || !fargs.size) {
        if (frame) jxlw_free(frame);
        imgw_error("jxll: cannot read the frame: %s", jxlw_get_status_string(jxlw_get_last_error()));
        return IMGW_STATUS_ERR_DECODE_FAILED;
    }

    uint8_t* pixel = (uint8_t*)imgw_malloc(fargs.size);
    if (!pixel) {
        jxlw_free(frame);
        return IMGW_STATUS_ERR_OUT_OF_MEMORY;
    }
    memcpy(pixel, frame, fargs.size);
    jxlw_free(frame);

    be->pixel = pixel;
    be->size = fargs.size;
    be->width = fargs.width;
    be->height = fargs.height;
    be->format = imgw_jxll_format(rargs.format);
    be->codec = (JXLW_CODEC_TYPE_JXL == rargs.type) ? IMGW_CODEC_FORMAT_JXL : IMGW_CODEC_FORMAT_JPEG;
    return IMGW_STATUS_OK;
}

imgw_reader_backend_t* imgw_reader_jxll_backend_new(const uint8_t* buff, uint32_t size) {
    if (!buff || 2 > size) return NULL;
    if (!imgw_probe_jxl(buff, size) && !imgw_probe_jpeg(buff, size)) return NULL;

    imgw_reader_jxll_backend_t* jbe = (imgw_reader_jxll_backend_t*)imgw_malloc(sizeof(imgw_reader_jxll_backend_t));
    if (!jbe) {
        imgw_set_last_error(IMGW_STATUS_ERR_OUT_OF_MEMORY);
        return NULL;
    }
    memset(jbe, 0, sizeof(imgw_reader_jxll_backend_t));
    jbe->core.notify = imgw_reader_jxll_backend_free;

    // 饿汉模式：整个码流在这里就解码完了
    const imgw_status_e st = imgw_reader_jxll_decode(&jbe->core, buff, size);
    if (IMGW_STATUS_OK == st) return (imgw_reader_backend_t*)jbe;

    imgw_set_last_error(st);
    jbe->core.notify(jbe);
    return NULL;
}

#pragma endregion // reader
#pragma region writer

typedef struct _imgw_writer_jxll_backend {
    imgw_writer_backend_t core;
    imgw_writer_args_t args;
    jxlw_writer_t* wr;
} imgw_writer_jxll_backend_t;

static void imgw_writer_jxll_backend_free(void* be) {
    if (!be) return;
    imgw_writer_jxll_backend_t* jbe = (imgw_writer_jxll_backend_t*)be;
    if (jbe->wr) {
        // 只释放，不编码
        jxlw_writer_unref(jbe->wr, NULL, NULL);
        jbe->wr = NULL;
    }
    imgw_free(be);
}

static imgw_status_e imgw_writer_jxll_write(imgw_writer_backend_t* be, uint32_t width, uint32_t height, const uint8_t* pixel) {
    imgw_writer_jxll_backend_t* jbe = (imgw_writer_jxll_backend_t*)be;
    if (!jbe->wr) {
        imgw_error("jxll: the writer is not ready");
        return IMGW_STATUS_ERR_OPERATION_FAILED;
    }
    const uint32_t channels = imgw_format_channels(jbe->args.format);
    const uint32_t need = imgw_frame_calc_bytes(width, height, jbe->args.format);
    if (!channels || !need) {
        imgw_error("jxll: the size of the picture is too big");
        return IMGW_STATUS_ERR_OUT_OF_RANGE;
    }
    jxlw_frame_args_t fargs = { .width = width, .height = height, .size = need };
    jxlw_status_e st = jxlw_writer_add_frame(jbe->wr, &fargs, pixel);
    if (JXLW_STATUS_OK != st) {
        imgw_error("jxll: cannot add the frame: %s", jxlw_get_status_string(jxlw_get_last_error()));
        // jpeg 只有一张图，多帧的时候后端会报不支持
        return (JXLW_STATUS_ERR_UNSUPPORTED == st) ? IMGW_STATUS_ERR_UNSUPPORTED : IMGW_STATUS_ERR_ENCODE_FAILED;
    }
    return IMGW_STATUS_OK;
}

static uint8_t* imgw_writer_jxll_finish(imgw_writer_backend_t* be, uint32_t* size) {
    imgw_writer_jxll_backend_t* jbe = (imgw_writer_jxll_backend_t*)be;
    if (!jbe->wr) {
        imgw_error("jxll: the writer is not ready");
        return NULL;
    }
    uint32_t len = 0;
    // unref_to_bytes 会释放 writer
    uint8_t* blob = jxlw_writer_unref_to_bytes(jbe->wr, &len);
    jbe->wr = NULL;
    if (!blob || !len) {
        imgw_error("jxll: cannot encode the picture: %s", jxlw_get_status_string(jxlw_get_last_error()));
        if (blob) jxlw_free(blob);
        return NULL;
    }
    uint8_t* dst = (uint8_t*)imgw_malloc(len);
    if (!dst) {
        jxlw_free(blob);
        return NULL;
    }
    memcpy(dst, blob, len);
    jxlw_free(blob);
    if (size) *size = len;
    return dst;
}

imgw_writer_backend_t* imgw_writer_jxll_backend_new(const imgw_writer_args_t* args) {
    if (!args) return NULL;
    if (IMGW_CODEC_FORMAT_JPEG != args->codec && IMGW_CODEC_FORMAT_JXL != args->codec) return NULL;

    jxlw_writer_args_t wargs = { 0 };
    wargs.format = (jxlw_color_format_e)args->format;
    wargs.type = (IMGW_CODEC_FORMAT_JPEG == args->codec) ? JXLW_CODEC_TYPE_JPEG : JXLW_CODEC_TYPE_JXL;
    wargs.quality = imgw_jxll_quality(args->quality);
    wargs.duration = 0;

    jxlw_writer_t* wr = jxlw_writer_new(&wargs);
    if (!wr) {
        imgw_error("jxll: cannot create the writer: %s", jxlw_get_status_string(jxlw_get_last_error()));
        return NULL;
    }

    imgw_writer_jxll_backend_t* jbe = (imgw_writer_jxll_backend_t*)imgw_malloc(sizeof(imgw_writer_jxll_backend_t));
    if (!jbe) {
        jxlw_writer_unref(wr, NULL, NULL);
        return NULL;
    }
    memset(jbe, 0, sizeof(imgw_writer_jxll_backend_t));
    jbe->core.write = imgw_writer_jxll_write;
    jbe->core.finish = imgw_writer_jxll_finish;
    jbe->core.notify = imgw_writer_jxll_backend_free;
    jbe->args = *args;
    jbe->wr = wr;
    return (imgw_writer_backend_t*)jbe;
}

#pragma endregion // writer
