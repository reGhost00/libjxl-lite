#pragma once
#include <atomic>
#include <cstdint>

#include "jxlw.h"

#pragma region misc
#pragma region misc_log
#ifdef JXLW_DEBUG
#define jxlw_critical(message, ...) jxlw_log(JXLW_LOG_LEVEL_CRITICAL, message, ##__VA_ARGS__)
#define jxlw_error(message, ...) jxlw_log(JXLW_LOG_LEVEL_ERROR, message, ##__VA_ARGS__)
#define jxlw_warning(message, ...) jxlw_log(JXLW_LOG_LEVEL_WARNING, message, ##__VA_ARGS__)
#define jxlw_info(message, ...) jxlw_log(JXLW_LOG_LEVEL_INFO, message, ##__VA_ARGS__)
#define jxlw_debug(message, ...) jxlw_log(JXLW_LOG_LEVEL_DEBUG, message, ##__VA_ARGS__)

#define jxlw_return_if_fail(expr) do {\
    if (!(expr)) [[unlikely]] {\
        jxlw_warning("%s: %s\n", __func__, #expr);\
        return;\
    }} while (0)

#define jxlw_return_if_true(expr) do {\
    if (expr) [[unlikely]] {\
        jxlw_warning("%s: %s\n", __func__, #expr);\
        return;\
    }} while (0)

#define jxlw_return_val_if_fail(expr, val) do {\
    if (!(expr)) [[unlikely]] {\
        jxlw_warning("%s: %s\n", __func__, #expr);\
        return val;\
    }} while (0)

#define jxlw_return_val_if_true(expr, val) do {\
    if (expr) [[unlikely]] {\
        jxlw_warning("%s: %s\n", __func__, #expr);\
        return val;\
    }} while (0)

#else
#define jxlw_critical(message, ...) jxlw_log(JXLW_LOG_LEVEL_CRITICAL, message, ##__VA_ARGS__)
#define jxlw_error(message, ...) jxlw_log(JXLW_LOG_LEVEL_ERROR, message, ##__VA_ARGS__)
#define jxlw_warning(message, ...)
#define jxlw_info(message, ...)
#define jxlw_debug(message, ...)
#define jxlw_return_if_fail(expr)
#define jxlw_return_if_true(expr)
#define jxlw_return_val_if_fail(expr, val)
#define jxlw_return_val_if_true(expr, val)
#endif
// malloc + 检查：分配失败的时候记下状态码，然后直接从调用者返回 val
#define jxlw_return_val_if_malloc_fail(size, val) ({\
    void* ret = jxlw_malloc(size);\
    if (!ret) [[unlikely]] {\
        jxlw_set_last_error(JXLW_STATUS_ERR_OUT_OF_MEMORY);\
        return val;}\
    ret;})
#define jxlw_return_val_if_realloc_fail(ptr, size, val) ({\
    void* next = jxlw_realloc(ptr, size);\
    if (!next) [[unlikely]] {\
        jxlw_set_last_error(JXLW_STATUS_ERR_OUT_OF_MEMORY);\
        return val;}\
    next;})
// 和上面一样，但是按类型分配，返回的就是 type*
#define jxlw_return_val_if_malloc_type_fail(type) ({\
    type* ret = (type*)jxlw_malloc(sizeof(type));\
    if (!ret) [[unlikely]] {\
        jxlw_set_last_error(JXLW_STATUS_ERR_OUT_OF_MEMORY);\
        return NULL;}\
    ret;})

void jxlw_log(jxlw_log_level_e level, const char* message, ...);
// 记下上一次操作的状态码（jxlimg.cc 里面的那个是私有的）
void jxlw_set_last_error(jxlw_status_e status);

#pragma endregion // misc_log
#pragma region misc_frame

typedef struct _jxlw_frame {
    uint8_t* pixel;
    uint32_t width, height, size;
    jxlw_color_format_e format;
    std::atomic_int_fast32_t ref;
} jxlw_frame_t;

void jxlw_frame_free(jxlw_frame_t* frame);
void jxlw_frame_unref(jxlw_frame_t* frame);
jxlw_frame_t* jxlw_frame_ref(jxlw_frame_t* frame);
// 用一段已经分配好的像素创建一个帧，缓冲区的所有权转移给帧
jxlw_frame_t* jxlw_frame_new_take(jxlw_color_format_e format, const jxlw_frame_args_t* args, uint8_t* buff);
// 复制一段像素创建一个帧
jxlw_frame_t* jxlw_frame_new(jxlw_color_format_e format, const jxlw_frame_args_t* args, const uint8_t* buff);
// 一帧像素的字节数：width * height * 通道数
uint32_t jxlw_frame_calc_bytes(jxlw_frame_t* f);

#pragma endregion // misc_frame

// 把像素转换成 rgb，stride 是像素的个数（整帧就是 width * height）
// 返回的缓冲要用 jxlw_free 释放，失败返回 NULL
uint8_t* jxlw_misc_g_to_rgb(const uint8_t* src, uint32_t stride);
uint8_t* jxlw_misc_ga_to_rgb(const uint8_t* src, uint32_t stride);
uint8_t* jxlw_misc_rgba_to_rgb(const uint8_t* src, uint32_t stride);

#define jxlw_calc_align_size(size) (((size) + 15) & ~15)

#pragma endregion // misc
#pragma region backend
#define JXLW_DEF_BUFF_SIZE 16384
#define JXLW_DEF_BUFF_SIZE_MIN 16
#pragma region backend_reader

typedef struct _jxlw_reader_backend {
    // 读取已经解码好的第 idx 帧，返回的帧需要 jxlw_frame_unref
    jxlw_frame_t* (*read)(struct _jxlw_reader_backend* be, uint32_t idx, jxlw_status_e* err);
    pfn_jxlw_notify notify;
    // 解码之后才能确定的流信息
    jxlw_color_format_e color;
    uint32_t width, height;
    uint32_t frames;
    uint32_t duration; // 动画总时长（ms）
    bool decoded;     // 是否已经解码过
} jxlw_reader_backend_t;

// 探测码流格式，不是这个格式就返回 false（不是错误）
bool jxlw_reader_jxl_probe(const uint8_t* buff, uint32_t size);
bool jxlw_reader_jpeg_probe(const uint8_t* buff, uint32_t size);
//
// 后端是饿汉模式的：创建的时候就把整个码流解码完，
// 之后 read 只是把已经解码好的帧取出来，失败返回 NULL。
jxlw_reader_backend_t* jxlw_reader_jxl_backend_new(const uint8_t* buff, uint32_t size);
jxlw_reader_backend_t* jxlw_reader_jpeg_backend_new(const uint8_t* buff, uint32_t size);

#pragma endregion // backend_reader

#pragma region backend_writer

typedef struct _jxlw_writer_backend jxlw_writer_backend_t;
typedef jxlw_status_e (*pfn_jxlw_writer_backend_write)(jxlw_writer_backend_t* be, const jxlw_frame_args_t* args, const uint8_t* frame);
typedef uint8_t* (*pfn_jxlw_writer_backend_finish)(jxlw_writer_backend_t* be, uint32_t* size);

typedef struct _jxlw_writer_backend {
    pfn_jxlw_notify notify;
    pfn_jxlw_writer_backend_write write;
    pfn_jxlw_writer_backend_finish finish;
} jxlw_writer_backend_t;

// using pfn_backend_writer_write = decltype(&jxlw_backend_writer_t::write);
// typedef jxlw_status_e (*pfn_backend_writer_write)(struct _jxlw_backend_writer* be, const uint8_t* frame, const jxlw_frame_args_t* args);

// frames 是将要写入的帧数，用来决定是否编码成动画
jxlw_writer_backend_t* jxlw_writer_backend_jpg_new(const jxlw_writer_args_t* args);
jxlw_writer_backend_t* jxlw_writer_backend_jxl_new(const jxlw_writer_args_t* args);

#pragma endregion // backend_writer
#pragma endregion // backend
