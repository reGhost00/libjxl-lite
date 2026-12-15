/*
 * stb - the JPEG / BMP / TGA backend, built on top of stb_image / stb_image_write.
 *
 * The jpeg of this backend is only a fallback: the jxlw backend (jpegli)
 * handles the jpeg files first, this one is used when jpegli does not
 * understand the file.
 */
#include "imgw.h"
#include "inner.h"

#include <string.h>

#define STBI_ONLY_JPEG
#define STBI_ONLY_BMP
#define STBI_ONLY_TGA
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
static bool tga_probe(const uint8_t* buff, uint32_t size) {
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

static imgw_codec_format_e probe(const uint8_t* buff, uint32_t size) {
    if (buff && 3 <= size && 0xff == buff[0] && 0xd8 == buff[1] && 0xff == buff[2])
        return IMGW_CODEC_FORMAT_JPEG;
    if (buff && 2 <= size && 'B' == buff[0] && 'M' == buff[1])
        return IMGW_CODEC_FORMAT_BMP;
    if (tga_probe(buff, size))
        return IMGW_CODEC_FORMAT_TGA;
    return IMGW_CODEC_FORMAT_UNKNOW;
}

#pragma endregion // misc
#pragma region reader

typedef struct _imgw_reader_backend_stb {
    imgw_reader_backend_t parent;
    imgw_pixel_info_t info;
    uint8_t* pixels;
} imgw_reader_backend_stb_t;

static void reader_free(void* be) {
    imgw_reader_backend_stb_t* backend = (imgw_reader_backend_stb_t*)be;
    if (backend) {
        imgw_free(backend->pixels);
        imgw_free(backend);
    }
}

static bool reader_query(imgw_reader_backend_t* be, imgw_pixel_info_t* info) {
    imgw_return_val_if_fail(be && info, false);
    memcpy(info, &((imgw_reader_backend_stb_t*)be)->info, sizeof(imgw_pixel_info_t));
    return true;
}

// 第 idx 帧的像素，返回的是一份拷贝，调用者要用 imgw_free 释放它
static const uint8_t* reader_read_frame(imgw_reader_backend_t* be, uint32_t idx, imgw_frame_args_t* args) {
    imgw_return_val_if_fail(be, NULL);
    imgw_reader_backend_stb_t* backend = (imgw_reader_backend_stb_t*)be;
    if (idx) {
        imgw_set_last_error(IMGW_STATUS_ERR_OUT_OF_RANGE);
        return NULL;
    }
    if (!backend->pixels || !backend->info.size) return NULL;
    uint8_t* copy = (uint8_t*)imgw_malloc(backend->info.size);
    if (!copy) {
        imgw_set_last_error(IMGW_STATUS_ERR_OUT_OF_MEMORY);
        return NULL;
    }
    memcpy(copy, backend->pixels, backend->info.size);
    if (args) {
        args->width = backend->info.width;
        args->height = backend->info.height;
        args->ch = 1u + (uint32_t)backend->info.format;
        args->size = backend->info.size;
    }
    return copy;
}

static uint8_t* reader_steal(imgw_reader_backend_t* be, uint32_t* size) {
    imgw_return_val_if_fail(be, NULL);
    imgw_reader_backend_stb_t* backend = (imgw_reader_backend_stb_t*)be;
    uint8_t* pixels = backend->pixels;
    if (size) *size = backend->info.size;
    backend->pixels = NULL;
    imgw_free(backend);
    return pixels;
}

imgw_reader_backend_t* imgw_reader_backend_stb_new(const uint8_t* buff, uint32_t size) {
    const imgw_codec_format_e codec = probe(buff, size);
    if (IMGW_CODEC_FORMAT_UNKNOW == codec) return NULL;
    int width = 0, height = 0, channels = 0;
    uint8_t* pixels = stbi_load_from_memory(buff, (int)size, &width, &height, &channels, 0);
    if (!pixels || !width || !height || !channels) {
        if (pixels) imgw_free(pixels);
        imgw_set_last_error(IMGW_STATUS_ERR_DECODE_FAILED);
        return NULL;
    }
    const uint64_t total = (uint64_t)width * (uint64_t)height * (uint64_t)channels;
    if (UINT32_MAX < total) {
        imgw_free(pixels);
        imgw_set_last_error(IMGW_STATUS_ERR_OUT_OF_RANGE);
        return NULL;
    }
    imgw_reader_backend_stb_t* backend = (imgw_reader_backend_stb_t*)imgw_return_val_if_malloc_fail(sizeof(imgw_reader_backend_stb_t), NULL);
    if (!backend) {
        imgw_free(pixels);
        imgw_set_last_error(IMGW_STATUS_ERR_OUT_OF_MEMORY);
        return NULL;
    }
    memset(backend, 0, sizeof(imgw_reader_backend_stb_t));
    backend->parent.notify = reader_free;
    backend->parent.query = reader_query;
    backend->parent.read_frame = reader_read_frame;
    backend->parent.steal = reader_steal;
    backend->parent.codec = codec;
    backend->parent.frames = 1;
    backend->parent.duration = 0;
    backend->info.format = (channels - 1) & 0b11;
    backend->info.width = (uint32_t)width;
    backend->info.height = (uint32_t)height;
    backend->info.size = (uint32_t)total;
    backend->pixels = pixels;
    return (imgw_reader_backend_t*)backend;
}

#pragma endregion // reader
#pragma region writer

typedef struct _imgw_writer_backend_stb {
    imgw_writer_backend_t parent;
    imgw_codec_format_e codec;
    uint32_t channels;   // 像素的通道数，由 writer args 的 format 决定
    uint8_t* data;
    uint32_t size;
} imgw_writer_backend_stb_t;

typedef struct _imgw_stb_buffer {
    uint8_t* data;
    uint32_t size, capacity;
    bool failed;
} imgw_stb_buffer_t;

static void write_callback(void* context, void* data, int size) {
    imgw_stb_buffer_t* buffer = (imgw_stb_buffer_t*)context;
    if (size <= 0 || buffer->failed) return;
    const uint32_t need = buffer->size + (uint32_t)size;
    if (need < buffer->size) {
        buffer->failed = true;
        return;
    }
    if (need > buffer->capacity) {
        uint32_t capacity = buffer->capacity ? buffer->capacity : 4096;
        while (capacity < need) capacity = capacity > UINT32_MAX / 2 ? need : capacity * 2;
        uint8_t* next = (uint8_t*)imgw_realloc(buffer->data, capacity);
        if (!next) {
            buffer->failed = true;
            return;
        }
        buffer->data = next;
        buffer->capacity = capacity;
    }
    memcpy(buffer->data + buffer->size, data, (uint32_t)size);
    buffer->size = need;
}

static void writer_free(void* be) {
    imgw_writer_backend_stb_t* backend = (imgw_writer_backend_stb_t*)be;
    if (backend) {
        imgw_free(backend->data);
        imgw_free(backend);
    }
}

// bmp 和 tga 都只有一帧
static imgw_status_e writer_write(imgw_writer_backend_t* be, const imgw_frame_args_t* args, const uint8_t* frame) {
    imgw_return_val_if_fail(be && args && frame, IMGW_STATUS_ERR_BAD_ARGUMENT);
    imgw_writer_backend_stb_t* backend = (imgw_writer_backend_stb_t*)be;
    if (backend->data) {
        imgw_error("stb: the format does not support more than one frame");
        imgw_set_last_error(IMGW_STATUS_ERR_UNSUPPORTED);
        return IMGW_STATUS_ERR_UNSUPPORTED;
    }
    uint32_t channels = backend->channels;
    if (!channels || 4 < channels) {
        imgw_set_last_error(IMGW_STATUS_ERR_BAD_ARGUMENT);
        return IMGW_STATUS_ERR_BAD_ARGUMENT;
    }
    const uint64_t count64 = (uint64_t)args->width * args->height;
    if (!count64 || count64 > UINT32_MAX) {
        imgw_set_last_error(IMGW_STATUS_ERR_OUT_OF_RANGE);
        return IMGW_STATUS_ERR_OUT_OF_RANGE;
    }
    // bmp 只有 rgb 和 rgba 两种，灰度要先转成 rgb
    uint8_t* converted = NULL;
    const uint8_t* pixels = frame;
    if (IMGW_CODEC_FORMAT_BMP == backend->codec && 3 > channels) {
        pixels = converted = (2 == channels) ? imgw_misc_ga_to_rgb(frame, (uint32_t)count64)
                                             : imgw_misc_g_to_rgb(frame, (uint32_t)count64);
        channels = 3;
    }
    if (!pixels) return IMGW_STATUS_ERR_OUT_OF_MEMORY;

    imgw_stb_buffer_t buffer = { 0 };
    int ok = 0;
    if (IMGW_CODEC_FORMAT_BMP == backend->codec)
        ok = stbi_write_bmp_to_func(write_callback, &buffer, (int)args->width,
            (int)args->height, (int)channels, pixels);
    else
        ok = stbi_write_tga_to_func(write_callback, &buffer, (int)args->width,
            (int)args->height, (int)channels, pixels);
    imgw_free(converted);
    if (!ok || buffer.failed || !buffer.data) {
        imgw_free(buffer.data);
        imgw_set_last_error(IMGW_STATUS_ERR_ENCODE_FAILED);
        return IMGW_STATUS_ERR_ENCODE_FAILED;
    }
    backend->data = buffer.data;
    backend->size = buffer.size;
    return IMGW_STATUS_OK;
}

static uint8_t* writer_finish(imgw_writer_backend_t* be, uint32_t* size) {
    imgw_return_val_if_fail(be, NULL);
    imgw_writer_backend_stb_t* backend = (imgw_writer_backend_stb_t*)be;
    uint8_t* data = backend->data;
    if (!data || !backend->size) {
        imgw_set_last_error(IMGW_STATUS_ERR_ENCODE_FAILED);
        return NULL;
    }
    if (size) *size = backend->size;
    backend->data = NULL;
    backend->size = 0;
    return data;
}

imgw_writer_backend_t* imgw_writer_backend_stb_new(const imgw_writer_args_t* args) {
    if (!args) return NULL;
    const imgw_codec_format_e codec = args->codec;
    if (IMGW_CODEC_FORMAT_BMP != codec && IMGW_CODEC_FORMAT_TGA != codec) return NULL;
    imgw_writer_backend_stb_t* backend = (imgw_writer_backend_stb_t*)imgw_return_val_if_malloc_fail(sizeof(imgw_writer_backend_stb_t), NULL);
    if (!backend) return NULL;
    // imgw_malloc 不会清零，后端靠 data / size 判断是不是已经写过
    memset(backend, 0, sizeof(imgw_writer_backend_stb_t));
    backend->parent.notify = writer_free;
    backend->parent.write = writer_write;
    backend->parent.finish = writer_finish;
    backend->codec = codec;
    backend->channels = 1u + (uint32_t)args->format;
    return (imgw_writer_backend_t*)backend;
}

#pragma endregion // writer
