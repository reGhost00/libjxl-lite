#include <stdint.h>
#include <string.h>

#include "imgw.h"
#include "inner.h"
#define QOI_MALLOC(size) imgw_malloc(size)
#define QOI_FREE(ptr) imgw_free(ptr)
#define QOI_NO_STDIO
#define QOI_IMPLEMENTATION
#include "qoi.h"
#pragma region reader

typedef struct _imgw_reader_backend_qoi {
    imgw_reader_backend_t parent;
    imgw_pixel_info_t info;
    uint8_t* pixs;
} imgw_reader_backend_qoi_t;

static void imgw_reader_backend_qoi_free(void* be) {
    imgw_reader_backend_qoi_t* qbe = (imgw_reader_backend_qoi_t*)be;
    if (qbe) {
        imgw_free(qbe->pixs);
        imgw_free(qbe);
    }
}

static bool imgw_reader_backend_qoi_query(imgw_reader_backend_t* be, imgw_pixel_info_t* info) {
    imgw_return_val_if_fail(be && info, false);
    memcpy(info, &((imgw_reader_backend_qoi_t*)be)->info, sizeof(imgw_pixel_info_t));
    return true;
}

// 第 idx 帧的像素，返回的是一份拷贝，调用者要用 imgw_free 释放它
static uint8_t* imgw_reader_backend_qoi_read(imgw_reader_backend_t* be, uint32_t idx, imgw_frame_args_t* args) {
    imgw_return_val_if_fail(be, NULL);
    imgw_reader_backend_qoi_t* qbe = (imgw_reader_backend_qoi_t*)be;
    if (IMGW_UNLIKELY(!(qbe->pixs && qbe->info.size))) return NULL;
    uint8_t* copy = imgw_return_val_if_malloc_fail(qbe->info.size, NULL);
    memcpy(copy, qbe->pixs, qbe->info.size);
    if (args) {
        args->width = qbe->info.width;
        args->height = qbe->info.height;
        args->ch = 1u + (uint32_t)qbe->info.format;
        args->size = qbe->info.size;
    }
    return copy;
}

static uint8_t* imgw_reader_backend_qoi_steal(imgw_reader_backend_t* be, uint32_t* size) {
    imgw_return_val_if_fail(be, NULL);
    imgw_reader_backend_qoi_t* qbe = (imgw_reader_backend_qoi_t*)be;
    uint8_t* pixs = qbe->pixs;
    if (pixs && size) *size = qbe->info.size;
    imgw_free(be);
    return pixs;
}

imgw_reader_backend_t* imgw_reader_backend_qoi_new(const uint8_t* buff, uint32_t size) {
    imgw_return_val_if_fail(buff && size && IMGW_DEF_BUFF_SIZE_MIN < size, NULL);
    if (memcmp(buff, "qoif", 4)) return NULL;
    qoi_desc desc = {};
    uint8_t* pixs = qoi_decode(buff, size, &desc, 0);
    if (pixs && desc.width && desc.height && desc.channels) {
        uint64_t size = (uint64_t)desc.width * desc.height * desc.channels;
        if (IMGW_UNLIKELY(UINT32_MAX < size + 16)) {
            imgw_warning("[imgw] qoi: image size out of range: %u x %u x %u", desc.width, desc.height, desc.channels);
            imgw_set_last_error(IMGW_STATUS_ERR_OUT_OF_RANGE);
            imgw_free(pixs);
            return NULL;
        }
        imgw_reader_backend_qoi_t* qbe = imgw_return_val_if_malloc_fail(sizeof(imgw_reader_backend_qoi_t), NULL);
        qbe->parent.notify = imgw_reader_backend_qoi_free;
        qbe->parent.query = imgw_reader_backend_qoi_query;
        qbe->parent.read = imgw_reader_backend_qoi_read;
        qbe->parent.steal = imgw_reader_backend_qoi_steal;
        qbe->parent.codec = IMGW_CODEC_FORMAT_QOI;
        qbe->parent.frames = 1;
        qbe->parent.duration = 0;

        qbe->info.format = (imgw_color_format_e)(desc.channels - 1);
        qbe->info.width = desc.width;
        qbe->info.height = desc.height;
        qbe->info.size = (uint32_t)size;

        qbe->pixs = pixs;
        return (imgw_reader_backend_t*)qbe;
    }
    return NULL;
}

#pragma endregion // reader
#pragma region writer

typedef struct _imgw_writer_backend_qoi {
    imgw_writer_backend_t parent;
    uint8_t* dst;
    uint32_t size;
} imgw_writer_backend_qoi_t;

static uint8_t* imgw_writer_backend_qoi_finish(imgw_writer_backend_t* be, uint32_t* size);

static void imgw_writer_backend_qoi_free(void* be) {
    imgw_writer_backend_qoi_t* qbe = (imgw_writer_backend_qoi_t*)be;
    if (!qbe) return;
    imgw_free(qbe->dst);
    imgw_free(qbe);
}

static imgw_status_e imgw_writer_backend_qoi_done(imgw_writer_backend_t* be, const imgw_frame_args_t* args, const uint8_t* frame) {
    imgw_warning("[imgw]qoi: this format does not support multi frame");
    return imgw_set_last_error(IMGW_STATUS_ERR_UNSUPPORTED);
}

static uint8_t* imgw_writer_backend_qoi_null(imgw_writer_backend_t* be, uint32_t* size) {
    imgw_warning("[imgw]qoi: No data");
    imgw_set_last_error(IMGW_STATUS_ERR_OPERATION_FAILED);
    return NULL;
}

static imgw_status_e imgw_writer_backend_qoi_work(imgw_writer_backend_t* be, const imgw_frame_args_t* args, const uint8_t* frame) {
    imgw_return_val_if_fail(be && args && frame, IMGW_STATUS_ERR_BAD_ARGUMENT);
    imgw_writer_backend_qoi_t* qbe = (imgw_writer_backend_qoi_t*)be;
    // if (IMGW_UNLIKELY(qbe->dst || qbe->size)) {
    //     be->write = imgw_writer_backend_qoi_done;
    //     return imgw_writer_backend_qoi_done(NULL, NULL, NULL);
    // }
    qoi_desc desc = {
        .width = args->width,
        .height = args->height,
        .channels = args->ch
    };
    int size = 0;
    qbe->dst = qoi_encode(frame, &desc, &size);
    if (qbe->dst && 0 < size) {
        be->notify = imgw_writer_backend_qoi_free;
        be->write = imgw_writer_backend_qoi_done;
        be->finish = imgw_writer_backend_qoi_finish;
        qbe->size = (uint32_t)size;
        return IMGW_STATUS_OK;
    }
    return IMGW_STATUS_ERR_ENCODE_FAILED;
}

static const imgw_writer_backend_t def_funcs = {
    .notify = imgw_free,
    .write = imgw_writer_backend_qoi_work,
    .finish = imgw_writer_backend_qoi_null
};

static uint8_t* imgw_writer_backend_qoi_finish(imgw_writer_backend_t* be, uint32_t* size) {
    imgw_return_val_if_fail(be, NULL);
    imgw_writer_backend_qoi_t* qbe = (imgw_writer_backend_qoi_t*)be;
    memcpy(be, &def_funcs, sizeof(imgw_writer_backend_t));
    if (size) *size = qbe->size;
    return qbe->dst;
    // uint8_t* pixs = qbe->dst;
    // if (IMGW_LIKELY(pixs && qbe->size)) {
    //     if (size) *size = qbe->size;
    //     be->write = imgw_writer_backend_qoi_work;
    //     qbe->dst = NULL;
    //     qbe->size = 0;
    //     return pixs;
    // }
    // imgw_warning("[imgw]qoi: no data to finish");
    // imgw_set_last_error(IMGW_STATUS_ERR_ENCODE_FAILED);
    // return NULL;
}

imgw_writer_backend_t* imgw_writer_backend_qoi_new(const imgw_writer_args_t* args) {
    imgw_return_val_if_true_status(!args || IMGW_CODEC_FORMAT_QOI != args->codec, IMGW_STATUS_ERR_BAD_ARGUMENT, NULL);
    imgw_writer_backend_t* be = imgw_return_val_if_malloc_fail(sizeof(imgw_writer_backend_qoi_t), NULL);
    memcpy(be, &def_funcs, sizeof(imgw_writer_backend_t));
    return be;
}

#pragma endregion // writer
