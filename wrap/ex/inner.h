/*
 * imgw - the internal interface shared by the dispatch layer (img.c) and the
 * backends (jxll.c, png.c, qoi.c, fallback.c).
 *
 * The layout of this file mirrors the one of the wrap library (wrap/srcs):
 *   - the log helpers,
 *   - the description of the reader / writer backends,
 *   - the creation of the backends.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "img.h"

#pragma region misc_log

#define imgw_critical(message, ...) imgw_log(IMGW_LOG_LEVEL_CRITICAL, message, ##__VA_ARGS__)
#define imgw_error(message, ...) imgw_log(IMGW_LOG_LEVEL_ERROR, message, ##__VA_ARGS__)
#define imgw_warning(message, ...) imgw_log(IMGW_LOG_LEVEL_WARNING, message, ##__VA_ARGS__)
#define imgw_info(message, ...) imgw_log(IMGW_LOG_LEVEL_INFO, message, ##__VA_ARGS__)
#define imgw_debug(message, ...) imgw_log(IMGW_LOG_LEVEL_DEBUG, message, ##__VA_ARGS__)

void imgw_log(imgw_log_level_e level, const char* message, ...);
// 记下上一次操作的状态码（img.c 里面的那个是私有的）
void imgw_set_last_error(imgw_status_e status);

#pragma endregion // misc_log
#pragma region misc_frame
#define imgw_calc_align_size(size) (((size) + 15) & ~15)

// 一帧图片的字节数：width * height * 通道数
uint32_t imgw_frame_calc_bytes(uint32_t width, uint32_t height, imgw_color_format_e format);
// 通道数：gray=1，gray+alpha=2，rgb=3，rgb+alpha=4
uint32_t imgw_format_channels(imgw_color_format_e format);

#pragma endregion // misc_frame
#pragma region backend
#define IMGW_DEF_BUFF_SIZE 16384

#pragma region backend_reader

typedef struct _imgw_reader_backend {
    // 释放后端自己分配的东西（解码出来的像素也在里面）
    pfn_imgw_notify notify;
    // 解码之后才能确定的流信息
    imgw_codec_format_e codec;
    imgw_color_format_e format;
    uint32_t width, height;
    uint8_t* pixel; // 解码出来的像素
    uint32_t size;  // 像素的字节数
} imgw_reader_backend_t;

// 探测码流格式，不是这个格式就返回 false（不是错误）
bool imgw_probe_jxl(const uint8_t* buff, uint32_t size);
bool imgw_probe_jpeg(const uint8_t* buff, uint32_t size);
bool imgw_probe_png(const uint8_t* buff, uint32_t size);
bool imgw_probe_qoi(const uint8_t* buff, uint32_t size);
bool imgw_probe_fallback(const uint8_t* buff, uint32_t size);
//
// 后端是饿汉模式的：创建的时候就把整个码流解码完，
// 之后拿到的只是已经解码好的像素，失败返回 NULL。
imgw_reader_backend_t* imgw_reader_jxll_backend_new(const uint8_t* buff, uint32_t size);
imgw_reader_backend_t* imgw_reader_png_backend_new(const uint8_t* buff, uint32_t size);
imgw_reader_backend_t* imgw_reader_qoi_backend_new(const uint8_t* buff, uint32_t size);
imgw_reader_backend_t* imgw_reader_fallback_backend_new(const uint8_t* buff, uint32_t size);

#pragma endregion // backend_reader

#pragma region backend_writer

typedef struct _imgw_writer_backend {
    // 写入一帧像素
    imgw_status_e (*write)(struct _imgw_writer_backend* be, uint32_t width, uint32_t height, const uint8_t* pixel);
    // 结束编码，取出结果（所有权交给调用方），结果大小写入 size
    uint8_t* (*finish)(struct _imgw_writer_backend* be, uint32_t* size);
    pfn_imgw_notify notify;
} imgw_writer_backend_t;

// frames 是将要写入的帧数，用来决定是否编码成动画
imgw_writer_backend_t* imgw_writer_jxll_backend_new(const imgw_writer_args_t* args);
imgw_writer_backend_t* imgw_writer_png_backend_new(const imgw_writer_args_t* args);
imgw_writer_backend_t* imgw_writer_qoi_backend_new(const imgw_writer_args_t* args);
imgw_writer_backend_t* imgw_writer_fallback_backend_new(const imgw_writer_args_t* args);

#pragma endregion // backend_writer
#pragma endregion // backend
