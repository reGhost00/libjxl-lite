/* QOI reader/writer backend. */
#define QOI_IMPLEMENTATION

#include "imgw.h"
#include "inner.h"
#include "qoi.h"
#include <string.h>

#define QOI_OP_INDEX 0x00u
#define QOI_OP_DIFF  0x40u
#define QOI_OP_LUMA  0x80u
#define QOI_OP_RUN   0xc0u
#define QOI_OP_RGB   0xfeu
#define QOI_OP_RGBA  0xffu
#define QOI_MASK     0xc0u

typedef struct _qoi_pixel { uint8_t r, g, b, a; } qoi_pixel_t;

static uint32_t qoi_hash(const qoi_pixel_t* p) {
    return (p->r * 3u + p->g * 5u + p->b * 7u + p->a * 11u) & 63u;
}
static bool qoi_equal(qoi_pixel_t a, qoi_pixel_t b) {
    return a.r == b.r && a.g == b.g && a.b == b.b && a.a == b.a;
}
static uint32_t qoi_read32(const uint8_t* p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}
static void qoi_write32(uint8_t* p, uint32_t v) {
    p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v;
}

#pragma region reader

typedef struct _imgw_reader_backend_qoi {
    imgw_reader_backend_t parent;
    imgw_pixel_info_t info;
    uint8_t* pixels;
} imgw_reader_backend_qoi_t;

static void reader_free(void* be) {
    imgw_reader_backend_qoi_t* backend = (imgw_reader_backend_qoi_t*)be;
    if (backend) {
        imgw_free(backend->pixels);
        imgw_free(backend);
    }
}
static bool reader_query(imgw_reader_backend_t* be, imgw_pixel_info_t* info) {
    imgw_return_val_if_fail(be && info, false);
    memcpy(info, &((imgw_reader_backend_qoi_t*)be)->info, sizeof(imgw_pixel_info_t));
    return true;
}
// 第 idx 帧的像素，返回的是一份拷贝，调用者要用 imgw_free 释放它
static const uint8_t* reader_read_frame(imgw_reader_backend_t* be, uint32_t idx, imgw_frame_args_t* args) {
    imgw_return_val_if_fail(be, NULL);
    imgw_reader_backend_qoi_t* backend = (imgw_reader_backend_qoi_t*)be;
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
    imgw_reader_backend_qoi_t* backend = (imgw_reader_backend_qoi_t*)be;
    uint8_t* pixels = backend->pixels;
    if (size) *size = backend->info.size;
    backend->pixels = NULL;
    imgw_free(backend);
    return pixels;
}

imgw_reader_backend_t* imgw_reader_backend_qoi_new(const uint8_t* buff, uint32_t size) {
    static const uint8_t marker[8] = { 0, 0, 0, 0, 0, 0, 0, 1 };
    if (!buff || size < 22 || memcmp(buff, "qoif", 4)) return NULL;
    if (memcmp(buff + size - 8, marker, 8)) goto invalid;
    uint32_t width = qoi_read32(buff + 4), height = qoi_read32(buff + 8);
    uint32_t channels = buff[12];
    if (!width || !height || (channels != 3 && channels != 4) || buff[13] > 1) goto invalid;
    uint64_t count64 = (uint64_t)width * height;
    uint64_t bytes64 = count64 * channels;
    if (!count64 || bytes64 > UINT32_MAX) {
        imgw_set_last_error(IMGW_STATUS_ERR_OUT_OF_RANGE);
        return NULL;
    }
    uint8_t* pixels = (uint8_t*)imgw_malloc((size_t)bytes64);
    if (!pixels) {
        imgw_set_last_error(IMGW_STATUS_ERR_OUT_OF_MEMORY);
        return NULL;
    }
    qoi_pixel_t index[64] = { 0 }, px = { 0, 0, 0, 255 };
    uint32_t pos = 14, end = size - 8, pixel = 0, count = (uint32_t)count64;
    while (pixel < count) {
        if (pos >= end) goto invalid_pixels;
        uint8_t b1 = buff[pos++];
        if (b1 == QOI_OP_RGB) {
            if (pos + 3 > end) goto invalid_pixels;
            px.r = buff[pos++]; px.g = buff[pos++]; px.b = buff[pos++];
        } else if (b1 == QOI_OP_RGBA) {
            if (pos + 4 > end) goto invalid_pixels;
            px.r = buff[pos++]; px.g = buff[pos++]; px.b = buff[pos++]; px.a = buff[pos++];
        } else if ((b1 & QOI_MASK) == QOI_OP_INDEX) {
            px = index[b1 & 63u];
        } else if ((b1 & QOI_MASK) == QOI_OP_DIFF) {
            px.r += ((b1 >> 4) & 3u) - 2; px.g += ((b1 >> 2) & 3u) - 2; px.b += (b1 & 3u) - 2;
        } else if ((b1 & QOI_MASK) == QOI_OP_LUMA) {
            if (pos >= end) goto invalid_pixels;
            uint8_t b2 = buff[pos++];
            int vg = (b1 & 63u) - 32;
            px.r += vg + (int)((b2 >> 4) & 15u) - 8;
            px.g += vg;
            px.b += vg + (int)(b2 & 15u) - 8;
        } else {
            uint32_t run = (b1 & 63u) + 1u;
            if (run > count - pixel) goto invalid_pixels;
            while (run--) {
                uint8_t* dst = pixels + (size_t)pixel * channels;
                dst[0] = px.r; dst[1] = px.g; dst[2] = px.b;
                if (channels == 4) dst[3] = px.a;
                ++pixel;
            }
            index[qoi_hash(&px)] = px;
            continue;
        }
        index[qoi_hash(&px)] = px;
        uint8_t* dst = pixels + (size_t)pixel * channels;
        dst[0] = px.r; dst[1] = px.g; dst[2] = px.b;
        if (channels == 4) dst[3] = px.a;
        ++pixel;
    }
    imgw_reader_backend_qoi_t* backend = (imgw_reader_backend_qoi_t*)imgw_return_val_if_malloc_fail(sizeof(imgw_reader_backend_qoi_t), NULL);
    if (!backend) {
        imgw_free(pixels);
        imgw_set_last_error(IMGW_STATUS_ERR_OUT_OF_MEMORY);
        return NULL;
    }
    memset(backend, 0, sizeof(imgw_reader_backend_qoi_t));
    backend->parent.notify = reader_free;
    backend->parent.query = reader_query;
    backend->parent.read_frame = reader_read_frame;
    backend->parent.steal = reader_steal;
    backend->parent.codec = IMGW_CODEC_FORMAT_QOI;
    backend->parent.frames = 1;
    backend->parent.duration = 0;
    backend->info.format = (channels - 1) & 0b11;
    backend->info.width = width; backend->info.height = height; backend->info.size = (uint32_t)bytes64;
    backend->pixels = pixels;
    return (imgw_reader_backend_t*)backend;
invalid:
    imgw_set_last_error(IMGW_STATUS_ERR_DECODE_FAILED);
    return NULL;
invalid_pixels:
    imgw_free(pixels);
    imgw_set_last_error(IMGW_STATUS_ERR_DECODE_FAILED);
    return NULL;
}

#pragma endregion // reader
#pragma region writer

typedef struct _imgw_writer_backend_qoi {
    imgw_writer_backend_t parent;
    uint32_t channels;   // 像素的通道数，由 writer args 的 format 决定
    uint8_t* data;
    uint32_t size;
} imgw_writer_backend_qoi_t;

static void writer_free(void* be) {
    imgw_writer_backend_qoi_t* backend = (imgw_writer_backend_qoi_t*)be;
    if (backend) {
        imgw_free(backend->data);
        imgw_free(backend);
    }
}

// qoi 只有一帧
static imgw_status_e writer_write(imgw_writer_backend_t* be, const imgw_frame_args_t* args, const uint8_t* frame) {
    imgw_return_val_if_fail(be && args && frame, IMGW_STATUS_ERR_BAD_ARGUMENT);
    imgw_writer_backend_qoi_t* backend = (imgw_writer_backend_qoi_t*)be;
    if (backend->data) {
        imgw_error("qoi: the format does not support more than one frame");
        imgw_set_last_error(IMGW_STATUS_ERR_UNSUPPORTED);
        return IMGW_STATUS_ERR_UNSUPPORTED;
    }
    const uint32_t input_channels = backend->channels;
    if (!input_channels || 4 < input_channels) {
        imgw_set_last_error(IMGW_STATUS_ERR_BAD_ARGUMENT);
        return IMGW_STATUS_ERR_BAD_ARGUMENT;
    }
    uint64_t count64 = (uint64_t)args->width * args->height;
    // qoi 只有 rgb 和 rgba 两种
    const uint32_t channels = (input_channels == 2 || input_channels == 4) ? 4 : 3;
    const uint64_t max64 = 22ull + count64 * (channels + 1ull);
    if (!count64 || count64 > UINT32_MAX || max64 > UINT32_MAX) {
        imgw_set_last_error(IMGW_STATUS_ERR_OUT_OF_RANGE);
        return IMGW_STATUS_ERR_OUT_OF_RANGE;
    }
    const uint32_t count = (uint32_t)count64;
    uint8_t* converted = NULL;
    const uint8_t* pixels = frame;
    if (input_channels == 1) pixels = converted = imgw_misc_g_to_rgb(frame, count);
    else if (input_channels == 2) pixels = converted = imgw_misc_ga_to_rgba(frame, count);
    if (!pixels) return IMGW_STATUS_ERR_OUT_OF_MEMORY;

    uint8_t* encoded = (uint8_t*)imgw_malloc((size_t)max64);
    if (!encoded) {
        imgw_free(converted);
        imgw_set_last_error(IMGW_STATUS_ERR_OUT_OF_MEMORY);
        return IMGW_STATUS_ERR_OUT_OF_MEMORY;
    }
    memcpy(encoded, "qoif", 4);
    qoi_write32(encoded + 4, args->width); qoi_write32(encoded + 8, args->height);
    encoded[12] = (uint8_t)channels; encoded[13] = 1;
    qoi_pixel_t index[64] = { 0 }, prev = { 0, 0, 0, 255 };
    uint32_t pos = 14, run = 0;
    for (uint32_t i = 0; i < count; ++i) {
        const uint8_t* p = pixels + (size_t)i * channels;
        qoi_pixel_t px = { p[0], p[1], p[2], channels == 4 ? p[3] : 255 };
        if (qoi_equal(px, prev)) {
            if (++run == 62 || i == count - 1) { encoded[pos++] = (uint8_t)(QOI_OP_RUN | (run - 1)); run = 0; }
            continue;
        }
        if (run) { encoded[pos++] = (uint8_t)(QOI_OP_RUN | (run - 1)); run = 0; }
        uint32_t slot = qoi_hash(&px);
        if (qoi_equal(index[slot], px)) encoded[pos++] = (uint8_t)slot;
        else {
            index[slot] = px;
            if (px.a != prev.a) {
                encoded[pos++] = QOI_OP_RGBA;
                encoded[pos++] = px.r; encoded[pos++] = px.g; encoded[pos++] = px.b; encoded[pos++] = px.a;
            } else {
                int vr = (int)px.r - prev.r, vg = (int)px.g - prev.g, vb = (int)px.b - prev.b;
                int vrg = vr - vg, vbg = vb - vg;
                if (vr >= -2 && vr <= 1 && vg >= -2 && vg <= 1 && vb >= -2 && vb <= 1)
                    encoded[pos++] = (uint8_t)(QOI_OP_DIFF | ((vr + 2) << 4) | ((vg + 2) << 2) | (vb + 2));
                else if (vg >= -32 && vg <= 31 && vrg >= -8 && vrg <= 7 && vbg >= -8 && vbg <= 7) {
                    encoded[pos++] = (uint8_t)(QOI_OP_LUMA | (vg + 32));
                    encoded[pos++] = (uint8_t)(((vrg + 8) << 4) | (vbg + 8));
                } else {
                    encoded[pos++] = QOI_OP_RGB; encoded[pos++] = px.r; encoded[pos++] = px.g; encoded[pos++] = px.b;
                }
            }
        }
        prev = px;
    }
    memset(encoded + pos, 0, 7); encoded[pos + 7] = 1; pos += 8;
    imgw_free(converted);
    backend->data = encoded;
    backend->size = pos;
    return IMGW_STATUS_OK;
}

static uint8_t* writer_finish(imgw_writer_backend_t* be, uint32_t* size) {
    imgw_return_val_if_fail(be, NULL);
    imgw_writer_backend_qoi_t* backend = (imgw_writer_backend_qoi_t*)be;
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

imgw_writer_backend_t* imgw_writer_backend_qoi_new(const imgw_writer_args_t* args) {
    if (!args || IMGW_CODEC_FORMAT_QOI != args->codec) return NULL;
    imgw_writer_backend_qoi_t* backend = (imgw_writer_backend_qoi_t*)imgw_return_val_if_malloc_fail(sizeof(imgw_writer_backend_qoi_t), NULL);
    if (!backend) return NULL;
    // imgw_malloc 不会清零，后端靠 data / size 判断是不是已经写过
    memset(backend, 0, sizeof(imgw_writer_backend_qoi_t));
    backend->parent.notify = writer_free;
    backend->parent.write = writer_write;
    backend->parent.finish = writer_finish;
    backend->channels = 1u + (uint32_t)args->format;
    return (imgw_writer_backend_t*)backend;
}

#pragma endregion // writer
