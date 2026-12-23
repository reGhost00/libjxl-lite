/*
 * webp - the WebP backend, built on top of wpl (the bundled single-file libwebp).
 *
 * The reader is lazy, like the jxlw one: when the backend is created only the
 * container is parsed (the number of the frames and the size of the canvas),
 * the pixels are decoded when the frame is asked for.  An animation has more
 * than one frame, they are handed out one by one, see
 * imgw_reader_read_frame().  The pixels of a frame are always rgba, it is the
 * only layout wpl produces.
 *
 * The encoder collects the frames and encodes them at the end: one frame is a
 * still image, more than one frame is an animation, like jxl does.
 */
#include <string.h>

#include "imgw.h"
#include "inner.h"
#include "webplite.h"

#pragma region reader

typedef struct _imgw_reader_backend_webp {
    imgw_reader_backend_t parent;
    imgw_pixel_info_t info;   // 画布的信息
    wpl_decoder_t* dec;       // 解码器，帧是按需解码的
} imgw_reader_backend_webp_t;

static void imgw_reader_backend_webp_free(void* be) {
    if (!be) return;
    imgw_reader_backend_webp_t* wbe = (imgw_reader_backend_webp_t*)be;
    wpl_decoder_unref(wbe->dec);
    imgw_free(wbe);
}

static bool imgw_reader_backend_webp_query(imgw_reader_backend_t* be, imgw_pixel_info_t* info) {
    imgw_return_val_if_fail(be && info, false);
    memcpy(info, &((imgw_reader_backend_webp_t*)be)->info, sizeof(imgw_pixel_info_t));
    return true;
}

static uint8_t* imgw_reader_backend_webp_read(imgw_reader_backend_t* be, uint32_t idx, imgw_frame_args_t* args) {
    imgw_return_val_if_fail(be, NULL);
    imgw_reader_backend_webp_t* wbe = (imgw_reader_backend_webp_t*)be;
    if (IMGW_UNLIKELY(!wbe->dec || idx >= wbe->parent.frames)) {
        imgw_set_last_error(IMGW_STATUS_ERR_OUT_OF_RANGE);
        return NULL;
    }
    wpl_frame_info_t finfo = {};
    uint8_t* pixs = wpl_decoder_read_frame(wbe->dec, idx, &finfo);
    if (IMGW_UNLIKELY(!pixs || !finfo.size)) {
        if (pixs) wpl_free(pixs);
        imgw_warning("[imgw]webp: decode failed: %s", wpl_get_status_string(wpl_get_last_error()));
        imgw_set_last_error(IMGW_STATUS_ERR_DECODE_FAILED);
        return NULL;
    }
    if (args) {
        args->width = finfo.width;
        args->height = finfo.height;
        args->ch = finfo.ch;
        args->size = finfo.size;
    }
    return pixs;
}

static uint8_t* imgw_reader_backend_webp_steal(imgw_reader_backend_t* be, uint32_t* size) {
    imgw_return_val_if_fail(be, NULL);
    imgw_frame_args_t args = {};
    uint8_t* pixs = imgw_reader_backend_webp_read(be, 0, &args);
    if (pixs && args.size && size) *size = args.size;
    imgw_reader_backend_webp_free(be);
    return pixs;
}

imgw_reader_backend_t* imgw_reader_backend_webp_new(const uint8_t* buff, uint32_t size) {
    imgw_return_val_if_fail(buff && size && IMGW_DEF_BUFF_SIZE_MIN < size, NULL);
    // RIFF....WEBP
    if (12 > size || memcmp(buff, "RIFF", 4) || memcmp(buff + 8, "WEBP", 4)) return NULL;

    imgw_reader_backend_webp_t* wbe = imgw_return_val_if_malloc_fail(sizeof(imgw_reader_backend_webp_t), NULL);
    memset(wbe, 0, sizeof(imgw_reader_backend_webp_t));

    wpl_decoder_t* dec = wpl_decoder_new_from_blob(buff, size);
    if (!dec) {
        imgw_warning("[imgw]webp: cannot read the stream: %s", wpl_get_status_string(wpl_get_last_error()));
        imgw_set_last_error(IMGW_STATUS_ERR_DECODE_FAILED);
        imgw_free(wbe);
        return NULL;
    }
    wpl_decoder_info_t dinfo;
    wpl_decoder_query_info(dec, &dinfo);

    wbe->parent.notify = imgw_reader_backend_webp_free;
    wbe->parent.query = imgw_reader_backend_webp_query;
    wbe->parent.read = imgw_reader_backend_webp_read;
    wbe->parent.steal = imgw_reader_backend_webp_steal;
    wbe->parent.codec = IMGW_CODEC_FORMAT_WEBP;
    wbe->parent.frames = dinfo.frames;
    // 每一帧的平均时长（ms），静态图是 0
    wbe->parent.duration = dinfo.duration;

    wbe->info.format = IMGW_COLOR_FORMAT_RGBA;
    wbe->info.width = dinfo.width;
    wbe->info.height = dinfo.height;
    wbe->info.size = dinfo.width * dinfo.height * 4u;
    wbe->dec = dec;
    return (imgw_reader_backend_t*)wbe;
}

#pragma endregion // reader
#pragma region writer

typedef struct _imgw_writer_backend_webp {
    imgw_writer_backend_t parent;
    wpl_encoder_t* enc;   // 编码器，帧是收集起来最后一起编码的
} imgw_writer_backend_webp_t;

static uint8_t* imgw_writer_backend_webp_finish(imgw_writer_backend_t* be, uint32_t* size);

static void imgw_writer_backend_webp_free(void* be) {
    if (!be) return;
    imgw_writer_backend_webp_t* wbe = (imgw_writer_backend_webp_t*)be;
    wpl_encoder_unref(wbe->enc);
    imgw_free(wbe);
}

// 编码器已经释放了
static imgw_status_e imgw_writer_backend_webp_done(imgw_writer_backend_t* be, const imgw_frame_args_t* args, const uint8_t* frame) {
    imgw_warning("[imgw]webp: the encoder has been released");
    return imgw_set_last_error(IMGW_STATUS_ERR_OPERATION_FAILED);
}

static uint8_t* imgw_writer_backend_webp_null(imgw_writer_backend_t* be, uint32_t* size) {
    imgw_warning("[imgw]webp: No data");
    imgw_set_last_error(IMGW_STATUS_ERR_OPERATION_FAILED);
    return NULL;
}

// 收集一帧，多帧就是 webp 的动画
static imgw_status_e imgw_writer_backend_webp_work(imgw_writer_backend_t* be, const imgw_frame_args_t* args, const uint8_t* frame) {
    imgw_return_val_if_fail(be && args && frame, IMGW_STATUS_ERR_BAD_ARGUMENT);
    imgw_writer_backend_webp_t* wbe = (imgw_writer_backend_webp_t*)be;
    if (IMGW_UNLIKELY(!wbe->enc)) {
        imgw_warning("[imgw]webp: the encoder has been released");
        return imgw_set_last_error(IMGW_STATUS_ERR_OPERATION_FAILED);
    }
    if (IMGW_UNLIKELY(!args->ch || 4 < args->ch)) {
        imgw_warning("[imgw]webp: invalid channel %u", args->ch);
        return imgw_set_last_error(IMGW_STATUS_ERR_BAD_ARGUMENT);
    }
    const uint64_t need = (uint64_t)args->width * args->height * args->ch;
    if (IMGW_UNLIKELY(!need || UINT32_MAX < need || need != args->size)) {
        imgw_warning("[imgw]webp: size out of range or invalid: need: %lu != size: %lu", need, args->size);
        return imgw_set_last_error(IMGW_STATUS_ERR_BAD_ARGUMENT);
    }
    const wpl_frame_info_t finfo = {
        .width = args->width,
        .height = args->height,
        .ch = args->ch,
        .size = args->size,
    };
    if (WPL_STATUS_OK != wpl_encoder_add_frame(wbe->enc, frame, &finfo)) {
        imgw_error("[imgw]webp: cannot add the frame: %s", wpl_get_status_string(wpl_get_last_error()));
        return imgw_set_last_error(IMGW_STATUS_ERR_ENCODE_FAILED);
    }
    be->finish = imgw_writer_backend_webp_finish;
    return imgw_set_last_error(IMGW_STATUS_OK);
}

// 编码收集到的帧，一帧是静态图，多帧是动画
static uint8_t* imgw_writer_backend_webp_finish(imgw_writer_backend_t* be, uint32_t* size) {
    imgw_return_val_if_fail(be, NULL);
    imgw_writer_backend_webp_t* wbe = (imgw_writer_backend_webp_t*)be;
    wpl_encoder_t* enc = wbe->enc;
    wbe->enc = NULL;
    be->notify = imgw_free;
    be->write = imgw_writer_backend_webp_done;
    be->finish = imgw_writer_backend_webp_null;
    if (!enc) {
        imgw_warning("[imgw]webp: No data");
        imgw_set_last_error(IMGW_STATUS_ERR_OPERATION_FAILED);
        return NULL;
    }
    uint32_t sz = 0;
    uint8_t* encoded = wpl_encoder_unref_to_blob(enc, &sz);
    if (!encoded || !sz) {
        // 编码失败的时候编码器不会被销毁
        wpl_encoder_unref(enc);
        imgw_error("[imgw]webp: encode failed: %s", wpl_get_status_string(wpl_get_last_error()));
        imgw_set_last_error(IMGW_STATUS_ERR_ENCODE_FAILED);
        return NULL;
    }

    uint8_t* copy = (uint8_t*)imgw_malloc(sz);
    if (!copy) {
        wpl_free(encoded);
        imgw_set_last_error(IMGW_STATUS_ERR_OUT_OF_MEMORY);
        return NULL;
    }
    memcpy(copy, encoded, sz);
    wpl_free(encoded);
    if (size) *size = sz;
    return copy;
}

imgw_writer_backend_t* imgw_writer_backend_webp_new(const imgw_writer_args_t* args) {
    imgw_return_val_if_true_status(!args || IMGW_CODEC_FORMAT_WEBP != args->codec, IMGW_STATUS_ERR_BAD_ARGUMENT, NULL);
    imgw_writer_backend_webp_t* wbe = imgw_return_val_if_malloc_fail(sizeof(imgw_writer_backend_webp_t), NULL);
    memset(wbe, 0, sizeof(imgw_writer_backend_webp_t));

    wpl_encoder_config_t conf = {
        .quality = (wpl_quality_e)args->quality,
        .effort = 4,
        .duration = args->duration,
    };
    wpl_encoder_t* enc = wpl_encoder_new(&conf);
    if (!enc) {
        imgw_warning("[imgw]webp: cannot create the encoder: %s", wpl_get_status_string(wpl_get_last_error()));
        imgw_set_last_error(IMGW_STATUS_ERR_OUT_OF_MEMORY);
        imgw_free(wbe);
        return NULL;
    }
    wbe->parent.notify = imgw_writer_backend_webp_free;
    wbe->parent.write = imgw_writer_backend_webp_work;
    wbe->parent.finish = imgw_writer_backend_webp_null;
    wbe->enc = enc;
    return (imgw_writer_backend_t*)wbe;
}

#pragma endregion // writer
