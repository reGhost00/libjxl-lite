/*
 * fallback - the backend of last resort, built on top of stb_image and
 * stb_image_write.
 *
 * Support read: bmp, gif, psd, pnm, hdr, tga
 *  
 * The stb libraries are compiled here with static linkage, they are an
 * implementation detail of this file.
 */

#include <limits.h>
#include <string.h>

#include "cter.h"
#include "img.h"
#include "inner.h"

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

static imgw_codec_format_e imgw_stb_probe(const uint8_t* buff, uint32_t size) {
    if (buff && IMGW_DEF_BUFF_SIZE_MIN < size) {
        if (!memcmp(buff, "BM", 2)) return IMGW_CODEC_FORMAT_BMP;
        const uint8_t type = buff[2];
        if (1 == type || 2 == type || 3 == type || 9 == type || 10 == type || 11 == type) {
            const uint8_t depth = buff[16];
            if (8 == depth || 15 == depth || 16 == depth || 24 == depth || 32 == depth)
                return IMGW_CODEC_FORMAT_TGA;
        }
    }
    return IMGW_CODEC_FORMAT_UNKNOW;
}

#pragma endregion // misc
#pragma region reader

typedef struct _imgw_reader_backend_stb {
    imgw_reader_backend_t parent;
    imgw_pixel_info_t info;
    uint8_t* pixels;
} imgw_reader_backend_stb_t;

static void imgw_reader_backend_stb_free(void* be) {
    if (!be) return;
    imgw_reader_backend_stb_t* fbe = (imgw_reader_backend_stb_t*)be;
    if (fbe->pixels) imgw_free(fbe->pixels);
    imgw_free(be);
}

static bool imgw_reader_backend_stb_query(imgw_reader_backend_t* be, imgw_pixel_info_t* info) {
    imgw_return_val_if_fail(be && info, false);
    imgw_reader_backend_stb_t* fbe = (imgw_reader_backend_stb_t*)be;
    memcpy(info, &fbe->info, sizeof(imgw_pixel_info_t));
    return true;
}

static const uint8_t* imgw_reader_backend_stb_read(imgw_reader_backend_t* be, uint32_t* size) {
    imgw_return_val_if_fail(be, NULL);
    imgw_reader_backend_stb_t* fbe = (imgw_reader_backend_stb_t*)be;
    if (!fbe->pixels) return NULL;
    if (size) *size = fbe->info.size;
    return fbe->pixels;
}

static uint8_t* imgw_reader_backend_stb_steal(imgw_reader_backend_t* be, uint32_t* size) {
    imgw_return_val_if_fail(be, NULL);
    imgw_reader_backend_stb_t* fbe = (imgw_reader_backend_stb_t*)be;
    if (size) *size = fbe->info.size;
    uint8_t* pixels = fbe->pixels;
    // 像素的所有权交给了调用方，后端在这里被销毁
    fbe->pixels = NULL;
    imgw_free(be);
    return pixels;
}

imgw_reader_backend_t* imgw_reader_backend_stb_new(const uint8_t* buff, uint32_t size) {
    imgw_return_val_if_fail(buff && size, NULL);
    int w = 0, h = 0, ch = 0;
    // 总是解成 rgb+alpha，这样调用方不用管源图片的格式
    stbi_uc* pixels = stbi_load_from_memory(buff, (int)size, &w, &h, &ch, 4);
    if (pixels) {
        if (w && h && ch) goto step2;
        imgw_free(pixels);
    }
    imgw_error("fallback: cannot decode the picture");
    imgw_set_last_error(IMGW_STATUS_ERR_DECODE_FAILED);
    return NULL;
step2:
    imgw_reader_backend_stb_t* fbe = imgw_malloc(sizeof(imgw_reader_backend_stb_t));
    if (fbe) {
        fbe->parent.notify = imgw_reader_backend_stb_free;
        fbe->parent.query = imgw_reader_backend_stb_query;
        fbe->parent.read = imgw_reader_backend_stb_read;
        fbe->parent.steal = imgw_reader_backend_stb_steal;
        fbe->parent.codec = imgw_stb_probe(buff, size);

        fbe->info.format = IMGW_COLOR_FORMAT_RGBA;
        fbe->info.width = (uint32_t)w;
        fbe->info.height = (uint32_t)h;
        fbe->info.size = (uint32_t)w * (uint32_t)h * 4u;
        fbe->pixels = pixels;
        return (imgw_reader_backend_t*)fbe;
    }
    imgw_free(pixels);
    imgw_set_last_error(IMGW_STATUS_ERR_OUT_OF_MEMORY);
    return NULL;
}

#pragma endregion // reader
#pragma region writer

typedef struct _imgw_writer_backend_stb {
    imgw_writer_backend_t core;
    imgw_codec_format_e codec;
} imgw_writer_backend_stb_t;

static void imgw_writer_backend_stb_free(void* be) {
    if (!be) return;
    imgw_free(be);
}

static void imgw_writer_write_cb(void* arr, void* data, int size) {
    if (arr && data && 0 < size) 
        c_byte_array_append(arr, data, size);
}

static uint8_t* imgw_writer_backend_stb_write(imgw_writer_backend_stb_t* sbe, const uint8_t* src, imgw_writer_args_u* args, uint32_t channels) {
    c_byte_array_t* arr = c_byte_array_sized_new((size_t)args->input.width * args->input.height * channels);
    if (!arr) {
        imgw_error("stb: out of memory");
        imgw_set_last_error(IMGW_STATUS_ERR_OUT_OF_MEMORY);
        return NULL;
    }
    int ok = 0;
    if (IMGW_CODEC_FORMAT_BMP == sbe->codec)
        ok = stbi_write_bmp_to_func(imgw_writer_write_cb, arr, (int)args->input.width, (int)args->input.height, (int)channels, src);
    else
        ok = stbi_write_tga_to_func(imgw_writer_write_cb, arr, (int)args->input.width, (int)args->input.height, (int)channels, src);
    if (!ok) {
        imgw_error("stb: cannot encode the picture");
        c_byte_array_free(arr, true);
        imgw_set_last_error(IMGW_STATUS_ERR_ENCODE_FAILED);
        return NULL;
    }
    args->output.size = arr->len;
    args->output.width = args->input.width;
    args->output.height = args->input.height;
    return (uint8_t*)c_byte_array_free(arr, false);
}

static uint8_t* imgw_writer_backend_stb_encode(imgw_writer_backend_t* be, const uint8_t* src, imgw_writer_args_u* args) {
    imgw_return_val_if_fail(be && src && args, NULL);
    if (!args->input.channels || 4 < args->input.channels) {
        imgw_error("stb: unsupported number of channels: %u", args->input.channels);
        imgw_set_last_error(IMGW_STATUS_ERR_UNSUPPORTED);
        return NULL;
    }
    uint64_t size = (uint64_t)args->input.width * args->input.height * 4ul;
    if (!size || UINT32_MAX < size) {
        imgw_error("stb: the size of the source is out of range");
        imgw_set_last_error(IMGW_STATUS_ERR_OUT_OF_RANGE);
        return NULL;
    }
    imgw_writer_backend_stb_t* sbe = (imgw_writer_backend_stb_t*)be;
    uint32_t stride = args->input.width * args->input.height;
    if (3 > args->input.channels) {
        uint8_t* tmp = 2 != args->input.channels ? imgw_misc_g_to_rgb(src, stride) : imgw_misc_ga_to_rgb(src, stride);
        if (tmp) {
            uint8_t* blob = imgw_writer_backend_stb_write(sbe, tmp, args, 3);
            imgw_free(tmp);
            return blob;
        }
        return NULL;
    }
    return imgw_writer_backend_stb_write(sbe, src, args, args->input.channels);
}

imgw_writer_backend_t* imgw_writer_backend_stb_new(imgw_codec_format_e codec) {
    imgw_return_val_if_fail(IMGW_CODEC_FORMAT_BMP == codec || IMGW_CODEC_FORMAT_TGA == codec, NULL);
    imgw_writer_backend_stb_t* fbe = imgw_return_val_if_malloc_fail(sizeof(imgw_writer_backend_stb_t), NULL);
    fbe->core.notify = imgw_writer_backend_stb_free;
    fbe->core.encode = imgw_writer_backend_stb_encode;
    fbe->codec = codec;
    return (imgw_writer_backend_t*)fbe;
}

#pragma endregion // writer
