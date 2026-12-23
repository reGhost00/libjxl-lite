/*
 * JPEG backend, built on top of lib/jpegli.
 *
 * jpegli is a from scratch JPEG implementation that shares the techniques of
 * libjxl (but is a completely independent codec).
 *
 * IMPORTANT: jpegli's default error handler calls exit(EXIT_FAILURE), so the
 * error manager is always replaced by a setjmp / longjmp based one. A corrupt
 * file can therefore never kill the host process.
 *
 * The layout of this file mirrors the JXL backend (jxlimg_jxl.cc):
 *   - a "probe" function that recognizes the format,
 *   - an eager reader: the whole picture is decoded when the reader is created,
 *   - an eager writer: the picture is encoded when the writer is released.
 */

#include <cstdint>
#include <cstdlib>
#include <cstring>

#include "lib/jpegli/common.h"
#include "lib/jpegli/decode.h"
#include "lib/jpegli/encode.h"

#include "jxlw.h"
#include "inner.h"

#pragma region misc
// 一次读写多少行，16 行是 2x2 色度抽样的时候一个 iMCU 的高度
#define JXLW_JPEG_ROWS 16

/**
 * The error manager of jpegli.
 *
 * The default one calls exit(), the messages are collected here and the
 * control is given back to the caller with a longjmp.
 */
typedef struct _jxlw_jpeg_error_mgr {
    struct jpeg_error_mgr pub;
    char message[JMSG_LENGTH_MAX];
    jmp_buf jmp;
} jxlw_jpeg_error_mgr_t;

static void jxlw_jpeg_error_exit(j_common_ptr cinfo) {
    jxlw_jpeg_error_mgr_t* err = (jxlw_jpeg_error_mgr_t*)cinfo->err;
    (*cinfo->err->format_message)(cinfo, err->message);
    err->message[JMSG_LENGTH_MAX - 1] = '\0';
    longjmp(err->jmp, 1);
}

static void jxlw_jpeg_output_message(j_common_ptr cinfo) {
    // 错误消息由 jxlw_jpeg_error_exit 统一打印，这里不要再打一遍
    (void)cinfo;
}

/**
 * Install our error manager into a jpegli object.
 *
 * It has to be called before jpegli_create_*(), because the creation itself
 * can fail (and then the error handler is used).
 */
static void jxlw_jpeg_set_error_mgr(jxlw_jpeg_error_mgr_t* jerr, struct jpeg_error_mgr** slot) {
    *slot = jpegli_std_error(&jerr->pub);
    jerr->pub.error_exit = jxlw_jpeg_error_exit;
    jerr->pub.output_message = jxlw_jpeg_output_message;
}

#pragma endregion // misc
#pragma region reader

typedef struct _jxlw_reader_jpeg_backend {
    jxlw_reader_backend_t core;
    jxlw_jpeg_error_mgr_t jerr;
    struct jpeg_decompress_struct cinfo;
    jxlw_frame_t* frame;
} jxlw_reader_jpeg_backend_t;


static void jxlw_reader_jpeg_backend_free_default(void* usd) {
    if (!usd) [[unlikely]] return;
    jxlw_free(usd);
}

static void jxlw_reader_jpeg_backend_free_padding(void* usd) {
    if (!usd) [[unlikely]] return;
    jxlw_reader_jpeg_backend_t* jbe = (jxlw_reader_jpeg_backend_t*) usd;
    jpegli_destroy_decompress(&jbe->cinfo);
    jxlw_free(usd);
}

static void jxlw_reader_jpeg_backend_free_ready(void* usd) {
    if (!usd) [[unlikely]] return;
    jxlw_reader_jpeg_backend_t* jbe = (jxlw_reader_jpeg_backend_t*) usd;
    jpegli_destroy_decompress(&jbe->cinfo);
    jxlw_frame_unref(jbe->frame);
    jxlw_free(usd);
}

static jxlw_status_e jxlw_reader_jpeg_decode(jxlw_reader_jpeg_backend_t* jbe, const uint8_t* buff, uint32_t size) {
    if (setjmp(jbe->jerr.jmp)) {
        jxlw_error("jpegli: %s", jbe->jerr.message);
        return JXLW_STATUS_ERR_DECODE_FAILED;
    }

    jxlw_jpeg_set_error_mgr(&jbe->jerr, &jbe->cinfo.err);
    jpegli_create_decompress(&jbe->cinfo);
    jbe->core.notify = jxlw_reader_jpeg_backend_free_padding;

    jpegli_mem_src(&jbe->cinfo, buff, size);
    if (JPEG_HEADER_OK != jpegli_read_header(&jbe->cinfo, true)) [[unlikely]]
        return JXLW_STATUS_ERR_DECODE_FAILED;

    // JPEG 只有灰度和 YCbCr 两种，按源格式输出
    jxlw_color_format_e ff = JXLW_COLOR_FORMAT_GRAY;
    jbe->cinfo.out_color_space = JCS_GRAYSCALE;
    if (1 < jbe->cinfo.num_components) {
        if (3 != jbe->cinfo.num_components) {
            jxlw_error("jpegli: unsupported number of components: %d", jbe->cinfo.num_components);
            return JXLW_STATUS_ERR_UNSUPPORTED;
        }
        jbe->cinfo.out_color_space = JCS_RGB;
        ff = JXLW_COLOR_FORMAT_RGB;
    }
    
    if (!(jpegli_start_decompress(&jbe->cinfo) && jbe->cinfo.output_width && jbe->cinfo.output_height)) [[unlikely]]
        return JXLW_STATUS_ERR_DECODE_FAILED;

    // 输出的通道数：灰度是 1 个，彩色是 3 个
    const uint32_t comps = jbe->cinfo.out_color_components;
    const uint64_t need = (uint64_t)jbe->cinfo.output_width * (uint64_t)jbe->cinfo.output_height * (uint64_t)comps;
    if (UINT32_MAX < need) [[unlikely]] return JXLW_STATUS_ERR_OUT_OF_RANGE;

    uint8_t* pixel = (uint8_t*)jxlw_return_val_if_malloc_fail(need, JXLW_STATUS_ERR_OUT_OF_MEMORY);
    jxlw_frame_args_t fargs = { jbe->cinfo.output_width, jbe->cinfo.output_height, comps, (uint32_t)need };
    jxlw_frame_t* f = jxlw_frame_new_take(ff, &fargs, pixel);
    if (!f) [[unlikely]] {
        jxlw_free(pixel);
        return JXLW_STATUS_ERR_OUT_OF_MEMORY;
    }

    // 一次读多行，和写入的时候一样
    const size_t stride = (size_t)jbe->cinfo.output_width * comps;
    JSAMPROW rows[JXLW_JPEG_ROWS];
    while (jbe->cinfo.output_scanline < jbe->cinfo.output_height) {
        JDIMENSION remaining = jbe->cinfo.output_height - jbe->cinfo.output_scanline;
        JDIMENSION num = remaining > JXLW_JPEG_ROWS ? JXLW_JPEG_ROWS : remaining;
        for (JDIMENSION i = 0; i < num; i++) {
            rows[i] = (JSAMPROW)(pixel + (size_t)(jbe->cinfo.output_scanline + i) * stride);
        }
        // 解码器可能一次给不满，返回的行数才是真正写出来的行数
        if (!jpegli_read_scanlines(&jbe->cinfo, rows, num)) [[unlikely]] {
            jpegli_finish_decompress(&jbe->cinfo);
            jxlw_frame_unref(f);
            return JXLW_STATUS_ERR_DECODE_FAILED;
        }
    }
    jpegli_finish_decompress(&jbe->cinfo);

    jbe->frame = f;
    jbe->core.color = ff;
    jbe->core.width = jbe->cinfo.output_width;
    jbe->core.height = jbe->cinfo.output_height;
    jbe->core.frames = 1;
    jbe->core.duration = 0;
    jbe->core.notify = jxlw_reader_jpeg_backend_free_ready;
    return JXLW_STATUS_OK;
}


// 帧已经解码好了，这里只是取出来
static jxlw_frame_t* jxlw_reader_jpeg_read(jxlw_reader_backend_t* be, uint32_t idx, jxlw_status_e* err) {
    jxlw_reader_jpeg_backend_t* jbe = (jxlw_reader_jpeg_backend_t*)be;
    if (!be) [[unlikely]] {
        if (err) *err = JXLW_STATUS_ERR_BAD_ARGUMENT;
        return NULL;
    }
    if (!jbe->frame) [[unlikely]] {
        if (err) *err = JXLW_STATUS_ERR_OPERATION_FAILED;
        return NULL;
    }
    // jpeg 只有一张图，idx 会被忽略
    return jxlw_frame_ref(jbe->frame);
}


jxlw_reader_backend_t* jxlw_reader_jpeg_backend_new(const uint8_t* buff, uint32_t size) {
    if (!buff || 2 > size) [[unlikely]] return NULL;
    if (0xFF != buff[0] || 0xD8 != buff[1]) return NULL;

    jxlw_reader_jpeg_backend_t* jbe = jxlw_return_val_if_malloc_type_fail(jxlw_reader_jpeg_backend_t);
    std::memset(jbe, 0, sizeof(jxlw_reader_jpeg_backend_t));
    jbe->core.notify = jxlw_reader_jpeg_backend_free_default;
    // 饿汉模式：整个码流在这里就解码完了
    if (!jxlw_reader_jpeg_decode(jbe, buff, size)) [[likely]] {
        jbe->core.read = jxlw_reader_jpeg_read;
        return (jxlw_reader_backend_t*)jbe;    
    }
    jxlw_warning("jxlw: jpeg decode failed");
    jbe->core.notify(jbe);
    return NULL;
}

#pragma endregion // reader
#pragma region writer

typedef struct _jxlw_writer_backend_jpg {
    jxlw_writer_backend_t core;
    jxlw_jpeg_error_mgr_t jerr;
    struct jpeg_compress_struct cinfo;
    uint8_t* dst;
    uint32_t quality;
    uint32_t size;
} jxlw_writer_backend_jpg_t;

static void jxlw_writer_backend_jpg_free(void* be) {
    if (!be) return;
    jxlw_writer_backend_jpg_t* jbe = static_cast<jxlw_writer_backend_jpg_t*>(be);
    jpegli_destroy_compress(&jbe->cinfo);
    jxlw_free(jbe->dst);
    jxlw_free(be);
}

// 还没有写进任何一帧
static uint8_t* jxlw_writer_backend_jpg_finish_null(jxlw_writer_backend_t* be, uint32_t* size) {
    jxlw_error("jxlw: null jpg finish operate");
    return NULL;
}

// 编码已经结束，结果也交出去了
static jxlw_status_e jxlw_writer_backend_jpg_write_null(jxlw_writer_backend_t* be, const jxlw_frame_args_t* args, const uint8_t* frame) {
    jxlw_error("jxlw: null jpg write operate");
    return JXLW_STATUS_ERR_OPERATION_FAILED;
}

// jpeg 只有一帧
static jxlw_status_e jxlw_writer_backend_jpg_write_done(jxlw_writer_backend_t* be, const jxlw_frame_args_t* args, const uint8_t* frame) {
    jxlw_error("jxlw: jpeg does not support multi frames");
    return JXLW_STATUS_ERR_UNSUPPORTED;
}

static uint8_t* jxlw_writer_backend_jpg_finish(jxlw_writer_backend_t* be, uint32_t* size) {
    jxlw_writer_backend_jpg_t* jbe = (jxlw_writer_backend_jpg_t*)be;
    if (!jbe->dst || !jbe->size) [[unlikely]] return NULL;
    // 结果交给调用方，后端不再持有它
    uint8_t* data = jbe->dst;
    *size = jbe->size;
    jbe->dst = NULL;
    jbe->size = 0;
    jbe->core.write = jxlw_writer_backend_jpg_write_null;
    jbe->core.finish = jxlw_writer_backend_jpg_finish_null;
    return data;
}

// 编码一帧 rgb 像素，jpegli 只吃 rgb。
// setjmp / longjmp 只留在这个函数里面：这里没有带析构函数的对象，
// 整帧的临时缓冲由调用者持有，longjmp 回来之后调用者照样能释放它。
static jxlw_status_e jxlw_writer_backend_jpg_encode(jxlw_writer_backend_jpg_t* jbe, const jxlw_frame_args_t* args, const uint8_t* frame) {
    static const uint32_t def_quality_map[] = { 95, 20, 40, 60, 80, 95 };
    if (setjmp(jbe->jerr.jmp)) {
        jxlw_error("jpegli: %s", jbe->jerr.message);
        return JXLW_STATUS_ERR_ENCODE_FAILED;
    }

    jbe->cinfo.image_width = args->width;
    jbe->cinfo.image_height = args->height;
    if (1 == args->ch) {
        jbe->cinfo.input_components = 1;
        jbe->cinfo.in_color_space = JCS_GRAYSCALE;
    }
    else {
        jbe->cinfo.input_components = 3;
        jbe->cinfo.in_color_space = JCS_RGB;
    }
    
    jpegli_set_defaults(&jbe->cinfo);
    jpegli_set_quality(&jbe->cinfo, def_quality_map[jbe->quality], 1);

    uint8_t* buff = NULL;
    unsigned long out_size = 0;
    jpegli_mem_dest(&jbe->cinfo, &buff, &out_size);
    jpegli_start_compress(&jbe->cinfo, 1);

    const size_t stride = (size_t)args->width * jbe->cinfo.input_components;
    JSAMPROW rows[JXLW_JPEG_ROWS];
    while (jbe->cinfo.next_scanline < jbe->cinfo.image_height) {
        JDIMENSION remaining = jbe->cinfo.image_height - jbe->cinfo.next_scanline;
        JDIMENSION num = remaining > JXLW_JPEG_ROWS ? JXLW_JPEG_ROWS : remaining;
        // 行的起点是 next_scanline，jpegli 会按照这个偏移来取数据
        const uint8_t* src = frame + (size_t)jbe->cinfo.next_scanline * stride;
        for (JDIMENSION i = 0; i < num; i++) {
            rows[i] = (JSAMPROW)(src + (size_t)i * stride);
        }
        const JDIMENSION prev = jbe->cinfo.next_scanline;
        jpegli_write_scanlines(&jbe->cinfo, rows, num);
        // 编码器没有吃掉任何一行的话，继续循环也没有意义
        if (prev == jbe->cinfo.next_scanline) [[unlikely]] {
            jxlw_error("jpegli: the encoder did not consume any row");
            return JXLW_STATUS_ERR_ENCODE_FAILED;
        }
    }
    jpegli_finish_compress(&jbe->cinfo);

    jbe->size = (uint32_t)out_size;
    if (buff && jbe->size) {
        jbe->dst = (uint8_t*)jxlw_malloc(jbe->size);
        if (!jbe->dst) [[unlikely]] {
            std::free(buff);
            return JXLW_STATUS_ERR_OUT_OF_MEMORY;
        }
        std::memcpy(jbe->dst, buff, jbe->size);
        std::free(buff);
    }
    return JXLW_STATUS_OK;
}

static jxlw_status_e jxlw_writer_backend_jpg_working(jxlw_writer_backend_t* be, const jxlw_frame_args_t* args, const uint8_t* frame) {
    if (!(be && frame && args && args->width && args->height)) [[unlikely]] return JXLW_STATUS_ERR_BAD_ARGUMENT;
    if (!args->ch || 4 < args->ch) [[unlikely]] return JXLW_STATUS_ERR_BAD_ARGUMENT;
    const uint64_t need = (uint64_t)args->width * args->height * args->ch;
    if (UINT32_MAX < need) [[unlikely]] return JXLW_STATUS_ERR_OUT_OF_RANGE;

    jxlw_writer_backend_jpg_t* jbe = (jxlw_writer_backend_jpg_t*)be;
    if (jbe->quality > JXLW_WRITER_QUALITY_HEIGEST) jbe->quality = JXLW_WRITER_QUALITY_HEIGEST;
    jxlw_status_e status = JXLW_STATUS_ERR_OUT_OF_MEMORY;
    if (2 == args->ch || 4 == args->ch) {
        uint8_t* buff = NULL;
        uint32_t stride = args->width * args->height;
        if (2 == args->ch)
            buff = jxlw_misc_ga_to_rgb(frame, stride);
        else
            buff = jxlw_misc_rgba_to_rgb(frame, stride);
        if (buff) [[likely]] {
            jxlw_frame_args_t carg = {
                .width = args->width,
                .height = args->height,
                .ch = 3
            };
            status = jxlw_writer_backend_jpg_encode(jbe, &carg, buff);
            jxlw_free(buff);
        }
    }
    else
        status = jxlw_writer_backend_jpg_encode(jbe, args, frame);
    if (JXLW_STATUS_OK != status) [[unlikely]] return status;

    jbe->core.write = jxlw_writer_backend_jpg_write_done;
    jbe->core.finish = jxlw_writer_backend_jpg_finish;
    return JXLW_STATUS_OK;
}

jxlw_writer_backend_t* jxlw_writer_backend_jpg_new(const jxlw_writer_args_t* args) {
    if (!args || JXLW_CODEC_FORMAT_JPEG != args->codec) [[unlikely]] return NULL;

    jxlw_writer_backend_jpg_t* jbe = jxlw_return_val_if_malloc_type_fail(jxlw_writer_backend_jpg_t);
    std::memset(jbe, 0, sizeof(jxlw_writer_backend_jpg_t));
    if (setjmp(jbe->jerr.jmp)) {
        jxlw_error("jpegli: %s", jbe->jerr.message);
        jpegli_destroy_compress(&jbe->cinfo);
        jxlw_free(jbe);
        return NULL;
    }
    jxlw_jpeg_set_error_mgr(&jbe->jerr, &jbe->cinfo.err);
    jpegli_create_compress(&jbe->cinfo);

    jbe->core.notify = jxlw_writer_backend_jpg_free;
    jbe->core.write = jxlw_writer_backend_jpg_working;
    jbe->core.finish = jxlw_writer_backend_jpg_finish_null;
    jbe->quality = args->quality;
    return (jxlw_writer_backend_t*)jbe;
}

#pragma endregion // writer
