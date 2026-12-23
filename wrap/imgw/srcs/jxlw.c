/*
 * jxlw - the JPEG / JPEG XL backend.
 *
 * The codec itself is implemented by the wrap library (jxlw), this file only
 * adapts it to the imgw interfaces: the same eager reader / eager writer
 * model, the same status codes.
 *
 * The layout of this file mirrors the other backends:
 *   - a "probe" function that recognizes the format,
 *   - an eager reader: the whole picture is decoded when the reader is created,
 *   - an eager writer: the picture is encoded when the writer is released.
 *
 * The reader of jxlw is eager too and it keeps every frame of an animation,
 * so the frames can be handed out one by one.
 */

#include <string.h>

#include "imgw.h"
#include "inner.h"
#include "jxlw.h"

#pragma region reader

typedef struct _imgw_reader_backend_jxlw {
    imgw_reader_backend_t parent;
    imgw_pixel_info_t info;    // 第一帧的信息
    jxlw_reader_t* rd;
} imgw_reader_backend_jxlw_t;

static void imgw_reader_backend_jxlw_free(void* be) {
    if (!be) return;
    imgw_reader_backend_jxlw_t* jbe = (imgw_reader_backend_jxlw_t*)be;
    jxlw_reader_unref(jbe->rd);
    imgw_free(be);
}

static bool imgw_reader_backend_jxlw_query(imgw_reader_backend_t* be, imgw_pixel_info_t* info) {
    imgw_return_val_if_fail(be && info, false);
    imgw_reader_backend_jxlw_t* jbe = (imgw_reader_backend_jxlw_t*)be;
    memcpy(info, &jbe->info, sizeof(imgw_pixel_info_t));
    return true;
}

// 第 idx 帧的像素，返回的是一份拷贝，调用者要用 imgw_free 释放它
static uint8_t* imgw_reader_backend_jxlw_read(imgw_reader_backend_t* be, uint32_t idx, imgw_frame_args_t* args) {
    imgw_reader_backend_jxlw_t* jbe = (imgw_reader_backend_jxlw_t*)be;
    imgw_return_val_if_fail(jbe && jbe->rd, NULL);
    return jxlw_reader_read_frame(jbe->rd, idx, (jxlw_frame_args_t*)args);
}

static uint8_t* imgw_reader_backend_jxlw_steal(imgw_reader_backend_t* be, uint32_t* size) {
    imgw_return_val_if_fail(be, NULL);
    imgw_frame_args_t args = {};
    uint8_t* pixs = imgw_reader_backend_jxlw_read(be, 0, &args);
    if (pixs && args.size && size) *size = args.size;
    imgw_reader_backend_jxlw_free(be);
    return pixs;
}

imgw_reader_backend_t* imgw_reader_backend_jxlw_new(const uint8_t* buff, uint32_t size) {
    imgw_return_val_if_fail(buff && size && IMGW_DEF_BUFF_SIZE_MIN < size, NULL);
    const jxlw_codec_format_e codec = jxlw_probe(buff, size);
    if (IMGW_UNLIKELY(!codec)) return NULL;

    imgw_reader_backend_jxlw_t* jbe = imgw_return_val_if_malloc_fail(sizeof(imgw_reader_backend_jxlw_t), NULL);
    jbe->rd = jxlw_reader_new_from_blob(buff, size);
    if (!jbe->rd) {
        imgw_error("jxlw: cannot read the stream: %s", jxlw_get_status_string(jxlw_get_last_error()));
        imgw_set_last_error(IMGW_STATUS_ERR_DECODE_FAILED);
        imgw_free(jbe);
        return NULL;
    }

    jxlw_reader_info_t rinfo = {};
    if (!jxlw_reader_query_info(jbe->rd, &rinfo)) {
        imgw_error("jxlw: cannot read the info of the stream: %s", jxlw_get_status_string(jxlw_get_last_error()));
        imgw_set_last_error(IMGW_STATUS_ERR_DECODE_FAILED);
        jxlw_reader_unref(jbe->rd);
        imgw_free(jbe);
        return NULL;
    }

    uint64_t bytes = (uint64_t)rinfo.width * rinfo.height * (1ul + rinfo.color);
    if (UINT32_MAX < bytes) {
        imgw_error("jxlw: the stream is too large: %llu bytes", bytes);
        imgw_set_last_error(IMGW_STATUS_ERR_OUT_OF_RANGE);
        jxlw_reader_unref(jbe->rd);
        imgw_free(jbe);
        return NULL;
    }

    jbe->parent.notify = imgw_reader_backend_jxlw_free;
    jbe->parent.query = imgw_reader_backend_jxlw_query;
    jbe->parent.read = imgw_reader_backend_jxlw_read;
    jbe->parent.steal = imgw_reader_backend_jxlw_steal;
    jbe->parent.codec = (JXLW_CODEC_FORMAT_JPEG == codec) ? IMGW_CODEC_FORMAT_JPEG : IMGW_CODEC_FORMAT_JXL;
    jbe->parent.frames = rinfo.frames ? rinfo.frames : 1u;
    jbe->parent.duration = rinfo.duration;

    jbe->info.format = (imgw_color_format_e)rinfo.color;
    jbe->info.width = rinfo.width;
    jbe->info.height = rinfo.height;
    jbe->info.size = (uint32_t)(bytes & ~0u);
    return (imgw_reader_backend_t*)jbe;
}

#pragma endregion // reader
#pragma region writer

typedef struct _imgw_writer_backend_jxlw {
    imgw_writer_backend_t parent;
    jxlw_writer_t* wr;
} imgw_writer_backend_jxlw_t;

static void imgw_writer_backend_jxlw_free(void* be) {
    if (!be) return;
    imgw_writer_backend_jxlw_t* jbe = (imgw_writer_backend_jxlw_t*)be;
    jxlw_writer_unref(jbe->wr, NULL, NULL);
    imgw_free(be);
}

static uint8_t* imgw_writer_backend_jxlw_null(imgw_writer_backend_t* be, uint32_t* size) {
    imgw_warning("[imgw]jxlw: No data");
    imgw_set_last_error(IMGW_STATUS_ERR_OPERATION_FAILED);
    return NULL;
}

static imgw_status_e imgw_writer_backend_jxlw_done(imgw_writer_backend_t* be, const imgw_frame_args_t* args, const uint8_t* frame) {
    imgw_warning("[imgw]jxl: The encoder has been released");
    return imgw_set_last_error(IMGW_STATUS_ERR_OPERATION_FAILED);
}

static uint8_t* imgw_writer_backend_jxlw_finish(imgw_writer_backend_t* be, uint32_t* size) {
    imgw_return_val_if_fail(be, NULL);
    imgw_writer_backend_jxlw_t* jbe = (imgw_writer_backend_jxlw_t*)be;

    uint32_t sz = 0;
    uint8_t* dst = jxlw_writer_unref_to_bytes(jbe->wr, &sz);

    be->notify = imgw_free;
    be->write = imgw_writer_backend_jxlw_done;
    be->finish = imgw_writer_backend_jxlw_null;

    if (sz && dst) {
        if (size) *size = sz;
        return dst;
    }
    imgw_warning("[imgw]jxlw: encode failed");
    imgw_set_last_error(IMGW_STATUS_ERR_ENCODE_FAILED);
    return NULL;
}

// jxlw 和 imgw 的状态码是一样的顺序
static imgw_status_e imgw_writer_backend_jxlw_work(imgw_writer_backend_t* be, const imgw_frame_args_t* args, const uint8_t* frame) {
    imgw_return_val_if_fail(be && args && frame, IMGW_STATUS_ERR_BAD_ARGUMENT);
    imgw_writer_backend_jxlw_t* jbe = (imgw_writer_backend_jxlw_t*)be;
    // if (IMGW_UNLIKELY(!jbe->wr)) {
    //     be->write = imgw_writer_backend_jxlw_done;
    //     return imgw_writer_backend_jxlw_done(NULL, NULL, NULL);
    // }
    if (jxlw_writer_add_frame(jbe->wr, (jxlw_frame_args_t*)args, frame)) {
        imgw_warning("[imgw]jxlw: cannot add the frame: %s", jxlw_get_status_string(jxlw_get_last_error()));
        return imgw_set_last_error(IMGW_STATUS_ERR_ENCODE_FAILED);
    }
    be->finish = imgw_writer_backend_jxlw_finish;
    return IMGW_STATUS_OK;
}

imgw_writer_backend_t* imgw_writer_backend_jxlw_new(const imgw_writer_args_t* args) {
    imgw_return_val_if_true_status(!args || (IMGW_CODEC_FORMAT_JPEG != args->codec && IMGW_CODEC_FORMAT_JXL != args->codec), IMGW_STATUS_ERR_BAD_ARGUMENT, NULL);
    jxlw_writer_args_t warg = {
        .format = (jxlw_color_format_e)args->format,
        .codec = (IMGW_CODEC_FORMAT_JPEG == args->codec) ? JXLW_CODEC_FORMAT_JPEG : JXLW_CODEC_FORMAT_JXL,
        .quality = (jxlw_writer_quality_e)args->quality,
        .duration = args->duration,
    };
    jxlw_writer_t* wr = jxlw_writer_new(&warg);
    if (IMGW_LIKELY(wr)) {
        imgw_writer_backend_jxlw_t* jbe = imgw_return_val_if_malloc_fail(sizeof(imgw_writer_backend_jxlw_t), NULL);
        jbe->parent.notify = imgw_writer_backend_jxlw_free;
        jbe->parent.write = imgw_writer_backend_jxlw_work;
        jbe->parent.finish = imgw_writer_backend_jxlw_null;
        jbe->wr = wr;
        return (imgw_writer_backend_t*)jbe;
    }
    imgw_warning("jxlw: cannot create the writer");
    imgw_set_last_error(IMGW_STATUS_ERR_ENCODE_FAILED);
    return NULL;
}

#pragma endregion // writer
