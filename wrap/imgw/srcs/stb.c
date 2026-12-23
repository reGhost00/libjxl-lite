/*
 * stb - the JPEG / BMP / TGA backend, built on top of stb_image / stb_image_write.
 *
 * The jpeg of this backend is only a fallback: the jxlw backend (jpegli)
 * handles the jpeg files first, this one is used when jpegli does not
 * understand the file.
 */

#include <string.h>

#include "inner.h"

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

// tga 没有魔数，只能靠文件头和文件尾判断
static bool imgw_reader_backend_stb_probe_tga(const uint8_t* buff, uint32_t size) {
    static const char footer[] = "TRUEVISION-XFILE.";
    if (!buff || 18 > size) return false;
    if (0 == memcmp(buff + size - 18, footer, 18)) return true;

    const uint8_t id_len = buff[0], cmap_type = buff[1], image_type = buff[2];
    const uint8_t depth = buff[16];
    if (1 < cmap_type || id_len > size) return false;
    // 1: 颜色图, 2: 真彩色, 3: 灰度图, 9/10/11: 行程编码的版本
    switch (image_type) {
    case 1: case 2: case 3: case 9: case 10: case 11: break;
    default: return false;
    }
    if (8 != depth && 16 != depth && 24 != depth && 32 != depth) return false;
    const uint32_t width = (uint32_t)buff[12] | ((uint32_t)buff[13] << 8);
    const uint32_t height = (uint32_t)buff[14] | ((uint32_t)buff[15] << 8);
    return width && height;
}

static imgw_codec_format_e imgw_reader_backend_stb_probe(const uint8_t* buff, uint32_t size) {
    if (buff && 3 <= size && 0xff == buff[0] && 0xd8 == buff[1] && 0xff == buff[2])
        return IMGW_CODEC_FORMAT_JPEG;
    if (buff && 2 <= size && 'B' == buff[0] && 'M' == buff[1])
        return IMGW_CODEC_FORMAT_BMP;
    if (imgw_reader_backend_stb_probe_tga(buff, size))
        return IMGW_CODEC_FORMAT_TGA;
    return IMGW_CODEC_FORMAT_UNKNOW;
}

#pragma endregion // misc
#pragma region reader

typedef struct _imgw_reader_backend_stb {
    imgw_reader_backend_t parent;
    imgw_pixel_info_t info;
    uint8_t* pixs;
} imgw_reader_backend_stb_t;

static void imgw_reader_backend_stb_free(void* be) {
    if (!be) return;
    imgw_reader_backend_stb_t* sbe = (imgw_reader_backend_stb_t*)be;
    imgw_free(sbe->pixs);
    imgw_free(sbe);
}

static bool imgw_reader_backend_stb_query(imgw_reader_backend_t* be, imgw_pixel_info_t* info) {
    imgw_return_val_if_fail(be && info, false);
    memcpy(info, &((imgw_reader_backend_stb_t*)be)->info, sizeof(imgw_pixel_info_t));
    return true;
}

// 第 idx 帧的像素，返回的是一份拷贝，调用者要用 imgw_free 释放它
static uint8_t* imgw_reader_backend_stb_read(imgw_reader_backend_t* be, uint32_t idx, imgw_frame_args_t* args) {
    imgw_return_val_if_fail(be, NULL);
    imgw_reader_backend_stb_t* sbe = (imgw_reader_backend_stb_t*)be;
    if (IMGW_UNLIKELY(!(sbe->pixs && sbe->info.size))) return NULL;
    uint8_t* copy = imgw_return_val_if_malloc_fail(sbe->info.size, NULL);
    memcpy(copy, sbe->pixs, sbe->info.size);
    if (args) {
        args->width = sbe->info.width;
        args->height = sbe->info.height;
        args->ch = 1u + sbe->info.format;
        args->size = sbe->info.size;
    }
    return copy;
}

static uint8_t* imgw_reader_backend_stb_steal(imgw_reader_backend_t* be, uint32_t* size) {
    imgw_return_val_if_fail(be, NULL);
    imgw_reader_backend_stb_t* sbe = (imgw_reader_backend_stb_t*)be;
    uint8_t* pixs = sbe->pixs;
    if (size) *size = sbe->info.size;
    imgw_free(be);
    return pixs;
}

imgw_reader_backend_t* imgw_reader_backend_stb_new(const uint8_t* buff, uint32_t size) {
    imgw_return_val_if_fail(buff && size && IMGW_DEF_BUFF_SIZE_MIN < size, NULL);
    const imgw_codec_format_e codec = imgw_reader_backend_stb_probe(buff, size);
    if (!codec) return NULL;
    int width = 0, height = 0, ch = 0;
    uint8_t* pixs = stbi_load_from_memory(buff, (int)size, &width, &height, &ch, 0);
    if (IMGW_UNLIKELY(!(pixs && 0 < width && 0 < height && 0 < ch))) {
        if (pixs) imgw_free(pixs);
        imgw_set_last_error(IMGW_STATUS_ERR_DECODE_FAILED);
        return NULL;
    }
    const uint64_t total = (uint64_t)width * (uint64_t)height * (uint64_t)ch;
    if (IMGW_UNLIKELY(UINT32_MAX < total)) {
        imgw_warning("[imgw]stb: size: %lu out of range", total);
        imgw_free(pixs);
        imgw_set_last_error(IMGW_STATUS_ERR_OUT_OF_RANGE);
        return NULL;
    }
    imgw_reader_backend_stb_t* sbe = imgw_return_val_if_malloc_fail(sizeof(imgw_reader_backend_stb_t), NULL);
    // memset(backend, 0, sizeof(imgw_reader_backend_stb_t));
    sbe->parent.notify = imgw_reader_backend_stb_free;
    sbe->parent.query = imgw_reader_backend_stb_query;
    sbe->parent.read = imgw_reader_backend_stb_read;
    sbe->parent.steal = imgw_reader_backend_stb_steal;
    sbe->parent.codec = codec;
    sbe->parent.frames = 1;
    sbe->parent.duration = 0;

    sbe->info.format = (ch - 1) & 0b11;
    sbe->info.width = (uint32_t)width;
    sbe->info.height = (uint32_t)height;
    sbe->info.size = (uint32_t)total;

    sbe->pixs = pixs;
    return (imgw_reader_backend_t*)sbe;
}

#pragma endregion // reader
#pragma region writer

typedef struct _imgw_writer_backend_stb {
    imgw_writer_backend_t parent;
    imgw_codec_format_e codec;
    uint8_t* dst;
    uint32_t size;
} imgw_writer_backend_stb_t;

typedef struct _imgw_stb_buffer {
    uint8_t* dst;
    uint32_t size, cap;
} imgw_stb_buffer_t;

static uint8_t* imgw_writer_backend_stb_finish(imgw_writer_backend_t* be, uint32_t* size);
static imgw_status_e imgw_writer_backend_stb_work_bmp(imgw_writer_backend_t* be, const imgw_frame_args_t* args, const uint8_t* frame);
static imgw_status_e imgw_writer_backend_stb_work_tga(imgw_writer_backend_t* be, const imgw_frame_args_t* args, const uint8_t* frame);

static imgw_status_e imgw_writer_backend_stb_done(imgw_writer_backend_t* be, const imgw_frame_args_t* args, const uint8_t* frame) {
    imgw_warning("[imgw]stb: this format does not support multi frame");
    return imgw_set_last_error(IMGW_STATUS_ERR_UNSUPPORTED);
}

static uint8_t* imgw_writer_backend_stb_null(imgw_writer_backend_t* be, uint32_t* size) {
    imgw_warning("[imgw]stb: No data");
    imgw_set_last_error(IMGW_STATUS_ERR_OPERATION_FAILED);
    return NULL;
}

static void imgw_writer_backend_write_callback(void* ctx, void* data, int size) {
    imgw_stb_buffer_t* buff = (imgw_stb_buffer_t*)ctx;
    if (IMGW_UNLIKELY(!data || 0 >= size || buff->size > buff->cap)) return;
    uint32_t need = buff->size + size;
    if (need > buff->cap) {
        uint64_t next = imgw_calc_align_size(2ul * need);
        if (IMGW_LIKELY(UINT32_MAX > need)) {
            uint8_t* dst = imgw_realloc(buff->dst, next);
            if (IMGW_LIKELY(dst)) {
                buff->dst = dst;
                buff->cap = (uint32_t)next;
                goto out;
            }
        }
        imgw_warning("[imgw]stb: oom or size: %lu out of range", need);
        imgw_free(buff->dst);
        buff->cap = 0;
        return;
    }
out:
    memcpy(buff->dst + buff->size, data, (uint32_t)size);
    buff->size = need;
}

static void imgw_writer_backend_stb_free(void* be) {
    if (!be) return;
    imgw_writer_backend_stb_t* sbe = (imgw_writer_backend_stb_t*)be;
    imgw_free(sbe->dst);
    imgw_free(sbe);
}

static uint8_t* imgw_writer_backend_stb_finish(imgw_writer_backend_t* be, uint32_t* size) {
    imgw_return_val_if_fail(be, NULL);
    imgw_writer_backend_stb_t* sbe = (imgw_writer_backend_stb_t*)be;
    if (size) *size = sbe->size;
    be->notify = imgw_free;
    be->write = IMGW_CODEC_FORMAT_BMP == sbe->codec ? imgw_writer_backend_stb_work_bmp : imgw_writer_backend_stb_work_tga;
    be->finish = imgw_writer_backend_stb_null;
    return sbe->dst;
}

static imgw_status_e imgw_writer_backend_stb_work_core(typeof(&stbi_write_bmp_to_func) func, imgw_writer_backend_t* be, uint32_t width, uint32_t height, uint32_t ch, const uint8_t* frame) {
    imgw_stb_buffer_t buff = {};
    if (func(imgw_writer_backend_write_callback, &buff, (int)width, (int)height, ch, frame) && buff.cap) {
        imgw_writer_backend_stb_t* sbe = (imgw_writer_backend_stb_t*)be;
        be->notify = imgw_writer_backend_stb_free;
        be->write = imgw_writer_backend_stb_done;
        be->finish = imgw_writer_backend_stb_finish;
        sbe->dst = buff.dst;
        sbe->size = buff.size;
        return imgw_set_last_error(IMGW_STATUS_OK);
    }
    imgw_warning("[imgw]stb: encode failed");
    return imgw_set_last_error(IMGW_STATUS_ERR_ENCODE_FAILED);
}

static imgw_status_e imgw_writer_backend_stb_work_bmp(imgw_writer_backend_t* be, const imgw_frame_args_t* args, const uint8_t* frame) {
    imgw_return_val_if_fail(be && args && frame, IMGW_STATUS_ERR_BAD_ARGUMENT);
    if (IMGW_UNLIKELY(!args->ch || 4 < args->ch)) {
        imgw_warning("[imgw]stb: invalid channel %u", args->ch);
        return imgw_set_last_error(IMGW_STATUS_ERR_BAD_ARGUMENT);
    }
    uint64_t stride = (uint64_t)args->width * args->height;
    uint64_t total = stride * args->ch;
    if (IMGW_UNLIKELY(!total || UINT32_MAX < total || total != args->size)) {
        imgw_warning("[imgw]stb: size out of range or invalid: expect: %lu != size: %lu", total, args->size);
        return imgw_set_last_error(IMGW_STATUS_ERR_BAD_ARGUMENT);
    }
    if (3 > args->ch) {
        // bmp 只要 rgb/rgba
        uint8_t* conver = 1 == args->ch ? imgw_misc_g_to_rgb(frame, stride) : imgw_misc_ga_to_rgb(frame, stride);
        if (IMGW_UNLIKELY(!conver)) 
            return imgw_set_last_error(IMGW_STATUS_ERR_OUT_OF_MEMORY);
        imgw_status_e st = imgw_writer_backend_stb_work_core(stbi_write_bmp_to_func, be, args->width, args->height, 3, conver);
        imgw_free(conver);
        return st;
    }
    return imgw_writer_backend_stb_work_core(stbi_write_bmp_to_func, be, args->width, args->height, args->ch, frame);
}

static imgw_status_e imgw_writer_backend_stb_work_tga(imgw_writer_backend_t* be, const imgw_frame_args_t* args, const uint8_t* frame) {
    imgw_return_val_if_fail(be && args && frame, IMGW_STATUS_ERR_BAD_ARGUMENT);
    if (IMGW_UNLIKELY(!args->ch || 4 < args->ch)) {
        imgw_warning("[imgw]stb: invalid channel %u", args->ch);
        return imgw_set_last_error(IMGW_STATUS_ERR_BAD_ARGUMENT);
    }
    uint64_t total = (uint64_t)args->width * args->height * args->ch;
    if (IMGW_UNLIKELY(!total || UINT32_MAX < total || total != args->size)) {
        imgw_warning("[imgw]stb: size out of range or invalid: expect: %lu != size: %lu", total, args->size);
        return imgw_set_last_error(IMGW_STATUS_ERR_BAD_ARGUMENT);
    }
    return imgw_writer_backend_stb_work_core(stbi_write_tga_to_func, be, args->width, args->height, args->ch, frame);
}

imgw_writer_backend_t* imgw_writer_backend_stb_new(const imgw_writer_args_t* args) {
    imgw_return_val_if_true(!args || (IMGW_CODEC_FORMAT_BMP != args->codec && IMGW_CODEC_FORMAT_TGA != args->codec), NULL);
    imgw_writer_backend_stb_t* sbe = imgw_return_val_if_malloc_fail(sizeof(imgw_writer_backend_stb_t), NULL);
    sbe->parent.notify = imgw_free;
    sbe->parent.write = IMGW_CODEC_FORMAT_BMP == args->codec ? imgw_writer_backend_stb_work_bmp : imgw_writer_backend_stb_work_tga;
    sbe->parent.finish = imgw_writer_backend_stb_null;
    sbe->codec = args->codec;
    return (imgw_writer_backend_t*)sbe;
}

#pragma endregion // writer
