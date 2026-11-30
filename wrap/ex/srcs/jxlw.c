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
 */

#include <string.h>

#include "cter.h"
#include "img.h"
#include "inner.h"
#include "jxlw.h"

#pragma region reader

typedef struct _imgw_reader_backend_jxlw {
    imgw_reader_backend_t parent;
    imgw_pixel_info_t info;
    jxlw_reader_t* rd;
    uint8_t* pixels;
} imgw_reader_backend_jxlw_t;

static void imgw_reader_backend_jxlw_free(void* be) {
    if (!be) return;
    imgw_reader_backend_jxlw_t* jbe = (imgw_reader_backend_jxlw_t*)be;
    jxlw_reader_unref(jbe->rd);
    jxlw_free(jbe->pixels);
    imgw_free(be);
}

static bool imgw_reader_backend_jxlw_query(imgw_reader_backend_t* be, imgw_pixel_info_t* info) {
    imgw_return_val_if_fail(be && info, false);
    imgw_reader_backend_jxlw_t* jbe = (imgw_reader_backend_jxlw_t*)be;
    memcpy(info, &jbe->info, sizeof(imgw_pixel_info_t));
    return true;
}

static const uint8_t* imgw_reader_backend_jxlw_read(imgw_reader_backend_t* be, uint32_t* size) {
    imgw_return_val_if_fail(be, NULL);
    imgw_reader_backend_jxlw_t* jbe = (imgw_reader_backend_jxlw_t*)be;
    if (!jbe->pixels) return NULL;
    if (size) *size = jbe->info.size;
    return jbe->pixels;
}

static uint8_t* imgw_reader_backend_jxlw_steal(imgw_reader_backend_t* be, uint32_t* size) {
    imgw_return_val_if_fail(be, NULL);
    imgw_reader_backend_jxlw_t* jbe = (imgw_reader_backend_jxlw_t*)be;
    if (size) *size = jbe->info.size;
    uint8_t* pixels = jbe->pixels;
    // 像素的所有权交给了调用方，后端在这里被销毁
    jxlw_reader_unref(jbe->rd);
    imgw_free(be);
    return pixels;
}

imgw_reader_backend_t* imgw_reader_backend_jxlw_new(const uint8_t* buff, uint32_t size) {
    imgw_return_val_if_fail(buff && size, NULL);
    if (IMGW_DEF_BUFF_SIZE_MIN > size) return NULL;
    const jxlw_codec_type_e type = jxlw_probe(buff, size);
    if (!type) return NULL;

    imgw_reader_backend_jxlw_t* jbe = imgw_return_val_if_malloc_fail(sizeof(imgw_reader_backend_jxlw_t), NULL);
    jbe->rd = jxlw_reader_new_from_memory(buff, size);
    if (!jbe->rd) {
        imgw_error("jxlw: cannot read the stream: %s", jxlw_get_status_string(jxlw_get_last_error()));
        imgw_set_last_error(IMGW_STATUS_ERR_DECODE_FAILED);
        goto err1;
    }
    
    jxlw_reader_args_t rarg = {};
    if (!jxlw_reader_get_args(jbe->rd, &rarg)) {
        imgw_error("jxlw: cannot read the arguments: %s", jxlw_get_status_string(jxlw_get_last_error()));
        imgw_set_last_error(IMGW_STATUS_ERR_DECODE_FAILED);
        goto err2;
    }

    // 只有第一帧，动画的后面的帧被丢掉
    jxlw_frame_args_t farg = {};
    jbe->pixels = jxlw_reader_read_frame(jbe->rd, 0, &farg);
    if (jbe->pixels && farg.size) {
        jbe->parent.notify = imgw_reader_backend_jxlw_free;
        jbe->parent.query = imgw_reader_backend_jxlw_query;
        jbe->parent.read = imgw_reader_backend_jxlw_read;
        jbe->parent.steal = imgw_reader_backend_jxlw_steal;
        jbe->parent.codec = (JXLW_CODEC_TYPE_JPEG == type) ? IMGW_CODEC_FORMAT_JPEG : IMGW_CODEC_FORMAT_JXL;

        jbe->info.format = (imgw_color_format_e)rarg.format;
        jbe->info.width = farg.width;
        jbe->info.height = farg.height;
        jbe->info.size = farg.size;
        return (imgw_reader_backend_t*)jbe;
    }
    imgw_error("jxlw: cannot decode the picture: %s", jxlw_get_status_string(jxlw_get_last_error()));
    imgw_set_last_error(IMGW_STATUS_ERR_DECODE_FAILED);
err2:
    jxlw_reader_unref(jbe->rd);
err1:
    imgw_free(jbe);
    return NULL;
}

#pragma endregion // reader
#pragma region writer

static uint8_t* imgw_writer_backend_jxlw_encode_jpeg(imgw_writer_backend_t* be, const uint8_t* src, imgw_writer_args_u* args) {
    imgw_return_val_if_fail(be && src && args, NULL);
    if (!args->input.channels || 4 < args->input.channels) {
        imgw_error("jxlw: unsupported number of channels: %u", args->input.channels);
        imgw_set_last_error(IMGW_STATUS_ERR_UNSUPPORTED);
        return NULL;
    }
    uint64_t size = (uint64_t)args->input.width * args->input.height * args->input.channels;
    if (!size || UINT32_MAX < size) {
        imgw_error("jxlw: the size of the source is out of range");
        imgw_set_last_error(IMGW_STATUS_ERR_OUT_OF_RANGE);
        return NULL;
    }
    jxlw_writer_args_t warg = {
        .format = imgw_clampi((int)args->input.channels - 1, JXLW_COLOR_FORMAT_GRAY, JXLW_COLOR_FORMAT_RGBA),
        .type = JXLW_CODEC_TYPE_JPEG,
        .quality = (jxlw_writer_quality_e)args->input.quality
    };
    jxlw_frame_args_t farg = {
        .width = args->input.width,
        .height = args->input.height,
        .size = (uint32_t)size
    };
    jxlw_writer_t* wr = jxlw_writer_new(&warg);
    if (!wr) {
        imgw_error("jxlw: cannot create the writer");
        imgw_set_last_error(IMGW_STATUS_ERR_ENCODE_FAILED);
        return NULL;
    }
    if (jxlw_writer_add_frame(wr, &farg, src)) {
        imgw_error("jxlw: cannot add the frame: %s", jxlw_get_status_string(jxlw_get_last_error()));
        jxlw_writer_unref(wr, NULL, NULL);
        imgw_set_last_error(IMGW_STATUS_ERR_ENCODE_FAILED);
        return NULL;
    }
    uint8_t* blob = jxlw_writer_unref_to_bytes(wr, &args->output.size);
    if (blob && args->output.size) {
        args->output.width = args->input.width;
        args->output.height = args->input.height;
        return blob;
    }
    imgw_error("jxlw: cannot encode the picture: %s", jxlw_get_status_string(jxlw_get_last_error()));
    imgw_set_last_error(IMGW_STATUS_ERR_ENCODE_FAILED);
    return NULL;
}

static uint8_t* imgw_writer_backend_jxlw_encode_jxl(imgw_writer_backend_t* be, const uint8_t* src, imgw_writer_args_u* args) {
    imgw_return_val_if_fail(be && src && args, NULL);
    if (!args->input.channels || 4 < args->input.channels) {
        imgw_error("jxlw: unsupported number of channels: %u", args->input.channels);
        imgw_set_last_error(IMGW_STATUS_ERR_UNSUPPORTED);
        return NULL;
    }
    uint64_t size = (uint64_t)args->input.width * args->input.height * args->input.channels;
    if (!size || UINT32_MAX < size) {
        imgw_error("jxlw: the size of the source is out of range");
        imgw_set_last_error(IMGW_STATUS_ERR_OUT_OF_RANGE);
        return NULL;
    }
    jxlw_writer_args_t warg = {
        .format = imgw_clampi((int)args->input.channels - 1, JXLW_COLOR_FORMAT_GRAY, JXLW_COLOR_FORMAT_RGBA),
        .type = JXLW_CODEC_TYPE_JXL,
        .quality = (jxlw_writer_quality_e)args->input.quality
    };
    jxlw_frame_args_t farg = {
        .width = args->input.width,
        .height = args->input.height,
        .size = (uint32_t)size
    };
    jxlw_writer_t* wr = jxlw_writer_new(&warg);
    if (!wr) {
        imgw_error("jxlw: cannot create the writer");
        imgw_set_last_error(IMGW_STATUS_ERR_ENCODE_FAILED);
        return NULL;
    }
    if (jxlw_writer_add_frame(wr, &farg, src)) {
        imgw_error("jxlw: cannot add the frame: %s", jxlw_get_status_string(jxlw_get_last_error()));
        jxlw_writer_unref(wr, NULL, NULL);
        imgw_set_last_error(IMGW_STATUS_ERR_ENCODE_FAILED);
        return NULL;
    }
    uint8_t* blob = jxlw_writer_unref_to_bytes(wr, &args->output.size);
    if (blob && args->output.size) {
        args->output.width = args->input.width;
        args->output.height = args->input.height;
        return blob;
    }
    imgw_error("jxlw: cannot encode the picture: %s", jxlw_get_status_string(jxlw_get_last_error()));
    imgw_set_last_error(IMGW_STATUS_ERR_ENCODE_FAILED);
    return NULL;
}

imgw_writer_backend_t* imgw_writer_backend_jxlw_new(imgw_codec_format_e codec) {
    imgw_return_val_if_fail(IMGW_CODEC_FORMAT_JPEG == codec || IMGW_CODEC_FORMAT_JXL == codec, NULL);
    imgw_writer_backend_t* jbe = imgw_return_val_if_malloc_fail(sizeof(imgw_writer_backend_t), NULL);
    jbe->notify = imgw_free;
    jbe->encode = IMGW_CODEC_FORMAT_JPEG == codec ? imgw_writer_backend_jxlw_encode_jpeg : imgw_writer_backend_jxlw_encode_jxl;
    return jbe;
}

#pragma endregion // writer
