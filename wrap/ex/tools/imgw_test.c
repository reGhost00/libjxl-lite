/*
 * imgw_test - a small self test of the imgw library.
 *
 * It does not need any test framework: every check prints a line and the
 * program returns a non zero value when something went wrong.
 *
 *   imgw_test [the name of a single test]
 */

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../img.h"

static int g_failed = 0;
static int g_checks = 0;

#define CHECK(cond, ...)                       \
    do {                                       \
        g_checks++;                            \
        if (!(cond)) {                         \
            g_failed++;                        \
            printf("FAIL: ");                  \
            printf(__VA_ARGS__);               \
            printf(" (%s:%d)\n", __FILE__, __LINE__); \
        }                                      \
    } while (0)

#pragma region misc
// 一个会数着块数的分配器，用来看有没有漏掉的内存
static int g_alloc_count = 0;

static void* test_malloc(size_t size) {
    g_alloc_count++;
    return malloc(size);
}

static void* test_realloc(void* ptr, size_t size) {
    if (!ptr) g_alloc_count++;
    return realloc(ptr, size);
}

static void test_free(void* ptr) {
    if (ptr) g_alloc_count--;
    free(ptr);
}

static const char* imgw_codec_name(imgw_codec_format_e codec) {
    switch (codec) {
    case IMGW_CODEC_FORMAT_JPEG: return "jpeg";
    case IMGW_CODEC_FORMAT_JXL: return "jxl";
    case IMGW_CODEC_FORMAT_PNG: return "png";
    case IMGW_CODEC_FORMAT_QOI: return "qoi";
    case IMGW_CODEC_FORMAT_BMP: return "bmp";
    case IMGW_CODEC_FORMAT_TGA: return "tga";
    default: break;
    }
    return "unknown";
}

static const char* imgw_color_name(imgw_color_format_e color) {
    switch (color) {
    case IMGW_COLOR_FORMAT_GRAY: return "gray";
    case IMGW_COLOR_FORMAT_GRAYA: return "gray+alpha";
    case IMGW_COLOR_FORMAT_RGB: return "rgb";
    case IMGW_COLOR_FORMAT_RGBA: return "rgb+alpha";
    default: break;
    }
    return "unknown";
}

/**
 * Make a picture with a gradient, the alpha channel is a gradient too.
 */
static uint8_t* make_pixels(uint32_t width, uint32_t height, uint32_t channels) {
    uint8_t* pixels = (uint8_t*)malloc((size_t)width * height * channels);
    if (!pixels) return NULL;
    for (uint32_t y = 0; y < height; y++) {
        for (uint32_t x = 0; x < width; x++) {
            uint8_t* p = pixels + ((size_t)y * width + x) * channels;
            p[0] = (uint8_t)(x * 255 / (width ? width - 1 : 1));
            p[1] = (uint8_t)(y * 255 / (height ? height - 1 : 1));
            p[2] = (uint8_t)((x + y) & 0xFF);
            if (4 <= channels) p[3] = (uint8_t)(0xFF - (x & 0xFF));
            if (3 > channels) p[1] = p[0];
        }
    }
    return pixels;
}

// 一个像素的颜色，灰度的图被展开的时候三个通道都是一样的
static void get_pixel(const uint8_t* p, imgw_color_format_e format, int* r, int* g, int* b, int* a) {
    switch (format) {
    case IMGW_COLOR_FORMAT_GRAY: *r = *g = *b = p[0]; *a = 255; break;
    case IMGW_COLOR_FORMAT_GRAYA: *r = *g = *b = p[0]; *a = p[1]; break;
    case IMGW_COLOR_FORMAT_RGB: *r = p[0]; *g = p[1]; *b = p[2]; *a = 255; break;
    case IMGW_COLOR_FORMAT_RGBA: *r = p[0]; *g = p[1]; *b = p[2]; *a = p[3]; break;
    default: *r = *g = *b = *a = 0; break;
    }
}

/**
 * The biggest difference between the two pictures.
 *
 * The gray pictures are expanded to rgb, the pictures without an alpha
 * channel are compared with an opaque alpha channel.
 */
static int max_diff(const uint8_t* src, imgw_color_format_e src_format, const uint8_t* dst, imgw_color_format_e dst_format, size_t count) {
    const uint32_t src_channels = imgw_format_channels(src_format);
    const uint32_t dst_channels = imgw_format_channels(dst_format);
    int diff = 0;
    for (size_t i = 0; i < count; i++) {
        int r = 0, g = 0, b = 0, a = 0;
        get_pixel(src + i * src_channels, src_format, &r, &g, &b, &a);
        const uint8_t* d = dst + i * dst_channels;
        const int expect[4] = { r, g, b, a };
        for (uint32_t c = 0; c < dst_channels; c++) {
            // 灰度的目标只有一个通道，比较的是灰度值
            const int want = (1 == dst_channels) ? r : expect[c];
            const int delta = want - (int)d[c];
            const int abs_delta = delta < 0 ? -delta : delta;
            if (abs_delta > diff) diff = abs_delta;
        }
    }
    return diff;
}

/**
 * The color format of the picture after the round trip.
 *
 * Some of the formats cannot keep every color format: qoi only knows about
 * rgb, the fallback backend always gives back rgb+alpha and jpeg drops the
 * alpha channel.
 */
static imgw_color_format_e expected_color(imgw_codec_format_e codec, imgw_color_format_e color) {
    switch (codec) {
    case IMGW_CODEC_FORMAT_QOI:
        if (IMGW_COLOR_FORMAT_GRAY == color) return IMGW_COLOR_FORMAT_RGB;
        if (IMGW_COLOR_FORMAT_GRAYA == color) return IMGW_COLOR_FORMAT_RGBA;
        return color;
    case IMGW_CODEC_FORMAT_BMP:
    case IMGW_CODEC_FORMAT_TGA:
        return IMGW_COLOR_FORMAT_RGBA;
    case IMGW_CODEC_FORMAT_JPEG:
        if (IMGW_COLOR_FORMAT_RGBA == color) return IMGW_COLOR_FORMAT_RGB;
        if (IMGW_COLOR_FORMAT_GRAYA == color) return IMGW_COLOR_FORMAT_GRAY;
        return color;
    default: break;
    }
    return color;
}
#pragma endregion // misc
#pragma region roundtrip

/**
 * Encode a picture, decode it again and compare the pixels.
 */
static void test_roundtrip(const char* name, imgw_codec_format_e codec, imgw_color_format_e color, int tolerance) {
    const uint32_t width = 64, height = 48;
    const uint32_t channels = imgw_format_channels(color);
    uint8_t* pixels = make_pixels(width, height, channels);
    CHECK(pixels != NULL, "%s: cannot create the picture", name);
    if (!pixels) return;

    imgw_writer_t* wr = imgw_writer_new(codec);
    CHECK(wr != NULL, "%s: cannot create the writer: %s", name, imgw_get_status_string(imgw_get_last_error()));
    if (!wr) {
        free(pixels);
        return;
    }
    imgw_writer_args_u args;
    memset(&args, 0, sizeof(args));
    args.input.quality = IMGW_WRITER_QUALITY_DEFAULT;
    args.input.width = width;
    args.input.height = height;
    args.input.channels = channels;

    uint32_t size = 0;
    uint8_t* blob = imgw_writer_write_with_blob(wr, pixels, &size, &args);
    CHECK(blob != NULL && 0 < size, "%s: cannot encode the picture: %s", name, imgw_get_status_string(imgw_get_last_error()));
    imgw_writer_unref(wr);
    if (!blob) {
        free(pixels);
        return;
    }

    imgw_info_t info;
    memset(&info, 0, sizeof(info));
    imgw_reader_t* rd = imgw_reader_new_from_blob(blob, size);
    CHECK(rd != NULL, "%s: cannot decode the picture: %s", name, imgw_get_status_string(imgw_get_last_error()));
    if (!rd) {
        imgw_free(blob);
        free(pixels);
        return;
    }
    CHECK(imgw_reader_query_info(rd, &info), "%s: cannot read the info", name);

    const imgw_color_format_e expected = expected_color(codec, color);

    uint32_t psize = 0;
    uint8_t* decoded = imgw_reader_unref_to_blob(rd, &psize);
    CHECK(decoded != NULL, "%s: cannot read the pixels", name);
    CHECK(info.width == width, "%s: wrong width: %u", name, info.width);
    CHECK(info.height == height, "%s: wrong height: %u", name, info.height);
    CHECK(info.codec == codec, "%s: wrong codec: %s", name, imgw_codec_name(info.codec));
    CHECK(info.color == expected, "%s: wrong color format: %s (expected %s)", name, imgw_color_name(info.color), imgw_color_name(expected));

    if (decoded) {
        // 负的容差表示不比较像素
        if (0 <= tolerance) {
            const int diff = max_diff(pixels, color, decoded, expected, (size_t)width * height);
            CHECK(diff <= tolerance, "%s: the pixels are different: %d (max %d)", name, diff, tolerance);
            printf("%s: %ux%u %s %u bytes, the max difference is %d\n", name, info.width, info.height, imgw_color_name(info.color), size, diff);
        }
        else {
            printf("%s: %ux%u %s %u bytes\n", name, info.width, info.height, imgw_color_name(info.color), size);
        }
        imgw_free(decoded);
    }
    imgw_free(blob);
    free(pixels);
}

/**
 * Write a picture into a file and read it back.
 */
static void test_file(const char* name, imgw_codec_format_e codec, int tolerance) {
    const uint32_t width = 32, height = 16;
    uint8_t* pixels = make_pixels(width, height, 3);
    CHECK(pixels != NULL, "%s: cannot create the picture", name);
    if (!pixels) return;

    imgw_writer_t* wr = imgw_writer_new(codec);
    CHECK(wr != NULL, "%s: cannot create the writer", name);
    if (!wr) {
        free(pixels);
        return;
    }
    imgw_writer_args_u args;
    memset(&args, 0, sizeof(args));
    args.input.quality = IMGW_WRITER_QUALITY_DEFAULT;
    args.input.width = width;
    args.input.height = height;
    args.input.channels = 3;

    const char* path = "imgw_test_tmp.bin";
    const imgw_status_e st = imgw_writer_write_with_path(wr, pixels, path, &args);
    CHECK(IMGW_STATUS_OK == st, "%s: cannot write the file: %s", name, imgw_get_status_string(st));
    imgw_writer_unref(wr);

    imgw_info_t info;
    memset(&info, 0, sizeof(info));
    imgw_reader_t* rd = imgw_reader_new_from_path(path);
    CHECK(rd != NULL, "%s: cannot read the file: %s", name, imgw_get_status_string(imgw_get_last_error()));
    if (rd) {
        // 先问信息，reader 在 unref 之后就不能用了
        CHECK(imgw_reader_query_info(rd, &info), "%s: cannot read the info of the file", name);
        CHECK(info.width == width && info.height == height, "%s: wrong size: %ux%u", name, info.width, info.height);
        uint32_t psize = 0;
        uint8_t* decoded = imgw_reader_unref_to_blob(rd, &psize);
        CHECK(decoded != NULL, "%s: cannot read the pixels of the file", name);
        if (decoded) {
            const int diff = max_diff(pixels, IMGW_COLOR_FORMAT_RGB, decoded, info.color, (size_t)width * height);
            CHECK(diff <= tolerance, "%s: the pixels of the file are different: %d (max %d)", name, diff, tolerance);
            imgw_free(decoded);
        }
    }
    remove(path);
    free(pixels);
}
#pragma endregion // roundtrip
#pragma region errors

/**
 * The broken files must not crash the library.
 */
static void test_broken(void) {
    static const uint8_t garbage[64] = { 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08 };
    imgw_info_t info;
    memset(&info, 0, sizeof(info));

    imgw_reader_t* rd = imgw_reader_new_from_blob(garbage, sizeof(garbage));
    CHECK(!rd, "broken: the garbage was decoded");
    CHECK(IMGW_STATUS_OK != imgw_get_last_error(), "broken: there is no error status");
    if (rd) imgw_reader_unref(rd);

    // 一个只有头部的 png
    static const uint8_t png_head[8] = { 0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A };
    rd = imgw_reader_new_from_blob(png_head, sizeof(png_head));
    CHECK(!rd, "broken: the truncated png was decoded");
    if (rd) imgw_reader_unref(rd);

    // 一个只有头部的 jpeg
    static const uint8_t jpeg_head[2] = { 0xFF, 0xD8 };
    rd = imgw_reader_new_from_blob(jpeg_head, sizeof(jpeg_head));
    CHECK(!rd, "broken: the truncated jpeg was decoded");
    if (rd) imgw_reader_unref(rd);

    // 一个只有头部的 qoi
    static const uint8_t qoi_head[14] = { 'q', 'o', 'i', 'f', 0, 0, 0, 1, 0, 0, 0, 1, 3, 0 };
    rd = imgw_reader_new_from_blob(qoi_head, sizeof(qoi_head));
    CHECK(!rd, "broken: the truncated qoi was decoded");
    if (rd) imgw_reader_unref(rd);

    // 不存在的文件
    rd = imgw_reader_new_from_path("this_file_does_not_exist.png");
    CHECK(!rd, "broken: the missing file was opened");
    if (rd) imgw_reader_unref(rd);

    // 参数不对
    CHECK(!imgw_reader_new_from_blob(NULL, 0), "broken: a null buffer was accepted");
    CHECK(!imgw_reader_new_from_path(NULL), "broken: a null path was accepted");
    CHECK(!imgw_writer_new(IMGW_CODEC_FORMAT_UNKNOW), "broken: an unknown writer format was accepted");
    CHECK(!imgw_writer_new(IMGW_CODEC_FORMAT_CNT), "broken: an invalid writer format was accepted");
}

/**
 * 读取的时候不能修改源缓冲区的内容。
 */
static void test_read_only(void) {
    const uint32_t width = 16, height = 16;
    uint8_t* pixels = make_pixels(width, height, 3);
    if (!pixels) return;

    imgw_writer_t* wr = imgw_writer_new(IMGW_CODEC_FORMAT_PNG);
    CHECK(wr != NULL, "read only: cannot create the writer");
    if (!wr) {
        free(pixels);
        return;
    }
    imgw_writer_args_u args;
    memset(&args, 0, sizeof(args));
    args.input.quality = IMGW_WRITER_QUALITY_DEFAULT;
    args.input.width = width;
    args.input.height = height;
    args.input.channels = 3;

    uint32_t size = 0;
    uint8_t* blob = imgw_writer_write_with_blob(wr, pixels, &size, &args);
    imgw_writer_unref(wr);
    CHECK(blob != NULL, "read only: cannot encode");
    if (!blob) {
        free(pixels);
        return;
    }

    uint8_t* copy = (uint8_t*)malloc(size);
    memcpy(copy, blob, size);
    imgw_reader_t* rd = imgw_reader_new_from_blob(blob, size);
    CHECK(rd != NULL, "read only: cannot decode");
    if (rd) {
        imgw_info_t info;
        memset(&info, 0, sizeof(info));
        uint32_t psize = 0;
        uint8_t* decoded = imgw_reader_unref_to_blob(rd, &psize);
        CHECK(decoded != NULL, "read only: cannot read the pixels");
        if (decoded) imgw_free(decoded);
    }
    CHECK(0 == memcmp(copy, blob, size), "read only: the source buffer was modified");
    free(copy);
    imgw_free(blob);
    free(pixels);
}
#pragma endregion // errors

#pragma region vfs
// 一个只能顺序读的源，用来测试没有 seek 的情况
typedef struct _test_source {
    const uint8_t* data;
    uint32_t size, pos;
    int opened, closed;
} test_source_t;

static bool test_source_open(void* usd) {
    test_source_t* src = (test_source_t*)usd;
    if (!src) return false;
    src->opened++;
    return true;
}

static int32_t test_source_read(uint8_t* buff, uint32_t bytes, void* usd) {
    test_source_t* src = (test_source_t*)usd;
    if (!src || !src->data) return -1;
    if (bytes > src->size - src->pos) bytes = src->size - src->pos;
    memcpy(buff, src->data + src->pos, bytes);
    src->pos += bytes;
    return (int32_t)bytes;
}

static void test_source_close(void* usd) {
    test_source_t* src = (test_source_t*)usd;
    if (src) src->closed++;
}

/**
 * 用自己的 vfs 读一个图片。
 */
static void test_vfs(void) {
    const uint32_t width = 24, height = 12;
    uint8_t* pixels = make_pixels(width, height, 3);
    if (!pixels) return;

    imgw_writer_t* wr = imgw_writer_new(IMGW_CODEC_FORMAT_PNG);
    CHECK(wr != NULL, "vfs: cannot create the writer");
    if (!wr) {
        free(pixels);
        return;
    }
    imgw_writer_args_u args;
    memset(&args, 0, sizeof(args));
    args.input.quality = IMGW_WRITER_QUALITY_DEFAULT;
    args.input.width = width;
    args.input.height = height;
    args.input.channels = 3;

    uint32_t size = 0;
    uint8_t* blob = imgw_writer_write_with_blob(wr, pixels, &size, &args);
    imgw_writer_unref(wr);
    CHECK(blob != NULL, "vfs: cannot encode");
    if (!blob) {
        free(pixels);
        return;
    }

    test_source_t src = { .data = blob, .size = size };
    const imgw_vfs_source_t vs = {
        .open = test_source_open,
        .read = test_source_read,
        .close = test_source_close,
    };
    imgw_info_t info;
    memset(&info, 0, sizeof(info));
    imgw_reader_t* rd = imgw_reader_new(&vs, &src);
    CHECK(rd != NULL, "vfs: cannot decode: %s", imgw_get_status_string(imgw_get_last_error()));
    if (rd) {
        // 先问信息，reader 在 unref 之后就不能用了
        CHECK(imgw_reader_query_info(rd, &info), "vfs: cannot read the info");
        CHECK(info.width == width && info.height == height, "vfs: wrong size: %ux%u", info.width, info.height);
        uint32_t psize = 0;
        uint8_t* decoded = imgw_reader_unref_to_blob(rd, &psize);
        CHECK(decoded != NULL, "vfs: cannot read the pixels");
        if (decoded) {
            CHECK(0 == memcmp(pixels, decoded, (size_t)width * height * 3), "vfs: the pixels are different");
            imgw_free(decoded);
        }
    }
    CHECK(1 == src.opened, "vfs: the source was not opened");
    CHECK(1 == src.closed, "vfs: the source was not closed");

    imgw_free(blob);
    free(pixels);
}
#pragma endregion // vfs

#pragma region api
// 一个可以 seek 的内存源，用来测试那些只认一种格式的 reader
typedef struct _test_mem_source {
    const uint8_t* data;
    uint32_t size, pos;
} test_mem_source_t;

static int32_t test_mem_read(uint8_t* buff, uint32_t bytes, void* usd) {
    test_mem_source_t* src = (test_mem_source_t*)usd;
    if (!src || !src->data) return -1;
    if (bytes > src->size - src->pos) bytes = src->size - src->pos;
    memcpy(buff, src->data + src->pos, bytes);
    src->pos += bytes;
    return (int32_t)bytes;
}

/**
 * 一些接口的边界情况。
 */
static void test_api(void) {
    // 不知道的格式
    static const uint8_t garbage[16] = { 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88 };
    imgw_reader_t* rd = imgw_reader_new_from_blob(garbage, sizeof(garbage));
    CHECK(!rd, "api: the garbage was decoded");
    CHECK(IMGW_STATUS_ERR_UNKNOW_FORMAT == imgw_get_last_error(), "api: the garbage is not reported as an unknown format");
    if (rd) imgw_reader_unref(rd);

    // 每一个格式都要有自己的 reader
    const uint32_t width = 16, height = 16;
    uint8_t* pixels = make_pixels(width, height, 3);
    if (!pixels) return;

    imgw_writer_args_u args;
    memset(&args, 0, sizeof(args));
    args.input.quality = IMGW_WRITER_QUALITY_DEFAULT;
    args.input.width = width;
    args.input.height = height;
    args.input.channels = 3;

    struct {
        imgw_codec_format_e codec;
        imgw_reader_t* (*create)(const imgw_vfs_source_t*, void*);
    } cases[] = {
        { IMGW_CODEC_FORMAT_PNG, imgw_reader_new_png },
        { IMGW_CODEC_FORMAT_QOI, imgw_reader_new_qoi },
        { IMGW_CODEC_FORMAT_JPEG, imgw_reader_new_jxlw },
        { IMGW_CODEC_FORMAT_JXL, imgw_reader_new_jxlw },
    };
    for (uint32_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        imgw_writer_t* wr = imgw_writer_new(cases[i].codec);
        CHECK(wr != NULL, "api: cannot create the writer of %s", imgw_codec_name(cases[i].codec));
        if (!wr) continue;
        uint32_t size = 0;
        uint8_t* blob = imgw_writer_write_with_blob(wr, pixels, &size, &args);
        imgw_writer_unref(wr);
        CHECK(blob != NULL && 0 < size, "api: cannot encode %s", imgw_codec_name(cases[i].codec));
        if (!blob) continue;

        // 什么格式都能读的 reader
        imgw_reader_t* rd2 = imgw_reader_new_from_blob(blob, size);
        CHECK(rd2 != NULL, "api: cannot decode %s", imgw_codec_name(cases[i].codec));
        if (rd2) {
            imgw_info_t info;
            memset(&info, 0, sizeof(info));
            CHECK(imgw_reader_query_info(rd2, &info), "api: cannot read the info of %s", imgw_codec_name(cases[i].codec));
            CHECK(info.codec == cases[i].codec, "api: wrong codec: %s", imgw_codec_name(info.codec));
            CHECK(info.width == width && info.height == height, "api: wrong size: %ux%u", info.width, info.height);
            uint32_t psize = 0;
            uint8_t* decoded = imgw_reader_unref_to_blob(rd2, &psize);
            CHECK(decoded != NULL, "api: cannot read the pixels of %s", imgw_codec_name(cases[i].codec));
            if (decoded) imgw_free(decoded);
        }

        // 只认一种格式的 reader
        test_mem_source_t msrc = { .data = blob, .size = size };
        const imgw_vfs_source_t vs = { .read = test_mem_read };
        imgw_reader_t* rd3 = cases[i].create(&vs, &msrc);
        CHECK(rd3 != NULL, "api: the special reader of %s failed", imgw_codec_name(cases[i].codec));
        if (rd3) {
            uint32_t psize = 0;
            uint8_t* decoded = imgw_reader_unref_to_blob(rd3, &psize);
            CHECK(decoded != NULL, "api: cannot read the pixels of %s", imgw_codec_name(cases[i].codec));
            if (decoded) imgw_free(decoded);
        }

        imgw_free(blob);
    }

    // 专门给 png 用的 reader 不能读 qoi
    imgw_writer_t* wr = imgw_writer_new(IMGW_CODEC_FORMAT_QOI);
    CHECK(wr != NULL, "api: cannot create the writer of qoi");
    if (wr) {
        uint32_t size = 0;
        uint8_t* blob = imgw_writer_write_with_blob(wr, pixels, &size, &args);
        imgw_writer_unref(wr);
        if (blob) {
            test_mem_source_t msrc = { .data = blob, .size = size };
            const imgw_vfs_source_t vs = { .read = test_mem_read };
            imgw_reader_t* rd4 = imgw_reader_new_png(&vs, &msrc);
            CHECK(!rd4, "api: the png reader read a qoi picture");
            if (rd4) imgw_reader_unref(rd4);
            imgw_free(blob);
        }
    }
    free(pixels);
}

/**
 * reader 的引用计数：free_to_blob 一定会销毁 reader。
 */
static void test_refcount(void) {
    const uint32_t width = 16, height = 16;
    uint8_t* pixels = make_pixels(width, height, 3);
    if (!pixels) return;

    imgw_writer_t* wr = imgw_writer_new(IMGW_CODEC_FORMAT_PNG);
    if (!wr) {
        free(pixels);
        return;
    }
    imgw_writer_args_u args;
    memset(&args, 0, sizeof(args));
    args.input.quality = IMGW_WRITER_QUALITY_DEFAULT;
    args.input.width = width;
    args.input.height = height;
    args.input.channels = 3;

    uint32_t size = 0;
    uint8_t* blob = imgw_writer_write_with_blob(wr, pixels, &size, &args);
    imgw_writer_unref(wr);
    if (!blob) {
        free(pixels);
        return;
    }

    const int before = g_alloc_count;
    imgw_reader_t* rd = imgw_reader_new_from_blob(blob, size);
    CHECK(rd != NULL, "refcount: cannot decode");
    if (rd) {
        imgw_reader_ref(rd);
        uint32_t psize = 0;
        uint8_t* decoded = imgw_reader_free_to_blob(rd, &psize);
        CHECK(decoded != NULL, "refcount: cannot read the pixels");
        if (decoded) imgw_free(decoded);
        // reader 已经被销毁了，不能再用了
        CHECK(before == g_alloc_count, "refcount: the reader was not destroyed");
    }
    imgw_free(blob);
    free(pixels);
}
#pragma endregion // api

int main(int argc, char** argv) {
    const char* only = (1 < argc) ? argv[1] : NULL;

    // 装一个会数着块数的分配器，最后看看有没有漏掉的内存
    const imgw_allocator_t alloc = {
        .malloc = test_malloc,
        .realloc = test_realloc,
        .free = test_free,
    };
    CHECK(imgw_misc_set_allocator(&alloc), "cannot install the allocator");

    if (!only || 0 == strcmp(only, "roundtrip")) {
        // 无损的格式：像素必须一模一样
        test_roundtrip("png-rgb", IMGW_CODEC_FORMAT_PNG, IMGW_COLOR_FORMAT_RGB, 0);
        test_roundtrip("png-rgba", IMGW_CODEC_FORMAT_PNG, IMGW_COLOR_FORMAT_RGBA, 0);
        test_roundtrip("png-gray", IMGW_CODEC_FORMAT_PNG, IMGW_COLOR_FORMAT_GRAY, 0);
        test_roundtrip("png-graya", IMGW_CODEC_FORMAT_PNG, IMGW_COLOR_FORMAT_GRAYA, 0);
        test_roundtrip("qoi-rgb", IMGW_CODEC_FORMAT_QOI, IMGW_COLOR_FORMAT_RGB, 0);
        test_roundtrip("qoi-rgba", IMGW_CODEC_FORMAT_QOI, IMGW_COLOR_FORMAT_RGBA, 0);
        test_roundtrip("qoi-gray", IMGW_CODEC_FORMAT_QOI, IMGW_COLOR_FORMAT_GRAY, 0);
        test_roundtrip("qoi-graya", IMGW_CODEC_FORMAT_QOI, IMGW_COLOR_FORMAT_GRAYA, 0);
        test_roundtrip("bmp-rgb", IMGW_CODEC_FORMAT_BMP, IMGW_COLOR_FORMAT_RGB, 0);
        test_roundtrip("bmp-rgba", IMGW_CODEC_FORMAT_BMP, IMGW_COLOR_FORMAT_RGBA, 0);
        test_roundtrip("tga-rgb", IMGW_CODEC_FORMAT_TGA, IMGW_COLOR_FORMAT_RGB, 0);
        test_roundtrip("tga-rgba", IMGW_CODEC_FORMAT_TGA, IMGW_COLOR_FORMAT_RGBA, 0);
        // 有损的格式：允许一点误差
        test_roundtrip("jpeg-rgb", IMGW_CODEC_FORMAT_JPEG, IMGW_COLOR_FORMAT_RGB, 40);
        test_roundtrip("jpeg-rgba", IMGW_CODEC_FORMAT_JPEG, IMGW_COLOR_FORMAT_RGBA, 40);
        test_roundtrip("jpeg-gray", IMGW_CODEC_FORMAT_JPEG, IMGW_COLOR_FORMAT_GRAY, 40);
        test_roundtrip("jpeg-graya", IMGW_CODEC_FORMAT_JPEG, IMGW_COLOR_FORMAT_GRAYA, 40);
        test_roundtrip("jxl-rgb", IMGW_CODEC_FORMAT_JXL, IMGW_COLOR_FORMAT_RGB, 40);
        test_roundtrip("jxl-rgba", IMGW_CODEC_FORMAT_JXL, IMGW_COLOR_FORMAT_RGBA, 40);
    }
    if (!only || 0 == strcmp(only, "file")) {
        test_file("png", IMGW_CODEC_FORMAT_PNG, 0);
        test_file("qoi", IMGW_CODEC_FORMAT_QOI, 0);
        test_file("jpeg", IMGW_CODEC_FORMAT_JPEG, 40);
        test_file("jxl", IMGW_CODEC_FORMAT_JXL, 40);
    }
    if (!only || 0 == strcmp(only, "broken")) {
        test_broken();
        test_read_only();
    }
    if (!only || 0 == strcmp(only, "vfs")) {
        test_vfs();
    }
    if (!only || 0 == strcmp(only, "api")) {
        test_api();
        test_refcount();
    }

    CHECK(0 == g_alloc_count, "%d blocks of memory were not released", g_alloc_count);
    printf("%d checks, %d failed\n", g_checks, g_failed);
    return g_failed ? 1 : 0;
}
