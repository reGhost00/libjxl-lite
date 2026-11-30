/*
 * imgw - the internal interface shared by the dispatch layer (img.c) and the
 * backends (jxlw.c, png.c, qoi.c, fallback.c).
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
#pragma region misc
#pragma region misc_platform_specific
#ifdef _WIN32
#include <windows.h>

typedef SRWLOCK imgw_mutex_t;
typedef CRITICAL_SECTION imgw_rec_mutex_t;
#define imgw_mutex_define(name) static SRWLOCK name = SRWLOCK_INIT

#define imgw_mutex_destroy(mtx)
#define imgw_mutex_init(mtx) InitializeSRWLock(mtx)
#define imgw_mutex_lock(mtx) AcquireSRWLockExclusive(mtx)
#define imgw_mutex_unlock(mtx) ReleaseSRWLockExclusive(mtx)

#define imgw_rec_mutex_destroy(mtx) DeleteCriticalSection(mtx)
#define imgw_rec_mutex_init(mtx) InitializeCriticalSection(mtx)
#define imgw_rec_mutex_lock(mtx) EnterCriticalSection(mtx)
#define imgw_rec_mutex_trylock(mtx) TryEnterCriticalSection(mtx)
#define imgw_rec_mutex_unlock(mtx) LeaveCriticalSection(mtx)
#else // _WIN32
#include <pthread.h>

typedef pthread_mutex_t imgw_mutex_t;
typedef pthread_mutex_t imgw_rec_mutex_t;
#define imgw_mutex_define(name) static pthread_mutex_t name = PTHREAD_MUTEX_INITIALIZER

#define imgw_mutex_destroy(mtx) ((void)pthread_mutex_destroy(mtx))
#define imgw_mutex_init(mtx) ((void)pthread_mutex_init(mtx, NULL))
#define imgw_mutex_lock(mtx) (!pthread_mutex_lock(mtx))
#define imgw_mutex_unlock(mtx) ((void)pthread_mutex_unlock(mtx))

#define imgw_rec_mutex_destroy(mtx) ((void)pthread_mutex_destroy(mtx))
void imgw_rec_mutex_init(imgw_rec_mutex_t* mtx);
#define imgw_rec_mutex_lock(mtx) ((void)pthread_mutex_lock(mtx))
#define imgw_rec_mutex_trylock(mtx) (!pthread_mutex_trylock(mtx))
#define imgw_rec_mutex_unlock(mtx) ((void)pthread_mutex_unlock(mtx))
#endif // _WIN32
#pragma endregion // misc_platform_specific
#pragma region misc_log
#ifdef IMGW_DEBUG
#define imgw_critical(message, ...) imgw_log(IMGW_LOG_LEVEL_CRITICAL, message, ##__VA_ARGS__)
#define imgw_error(message, ...) imgw_log(IMGW_LOG_LEVEL_ERROR, message, ##__VA_ARGS__)
#define imgw_warning(message, ...) imgw_log(IMGW_LOG_LEVEL_WARNING, message, ##__VA_ARGS__)
#define imgw_info(message, ...) imgw_log(IMGW_LOG_LEVEL_INFO, message, ##__VA_ARGS__)
#define imgw_debug(message, ...) imgw_log(IMGW_LOG_LEVEL_DEBUG, message, ##__VA_ARGS__)

#define imgw_return_if_fail(expr) do {\
    if (!(expr)) {\
        imgw_warning("%s: %s", __func__, #expr);\
        return;\
    }} while (0)

#define imgw_return_if_true(expr) do {\
    if (expr) {\
        imgw_warning("%s: %s", __func__, #expr);\
        return;\
    }} while (0)

#define imgw_return_val_if_fail(expr, val) do {\
    if (!(expr)) {\
        imgw_warning("%s: %s", __func__, #expr);\
        return val;\
    }} while (0)

#define imgw_return_val_if_true(expr, val) do {\
    if (expr) {\
        imgw_warning("%s: %s", __func__, #expr);\
        return val;\
    }} while (0)

#define imgw_return_val_if_malloc_fail(size, val) ({\
    void* ret = imgw_malloc(size);\
    if (!ret) {\
        imgw_set_last_error(IMGW_STATUS_ERR_OUT_OF_MEMORY);\
        return val;}\
    ret;})

#define imgw_return_val_if_realloc_fail(ptr, size, val) ({\
    void* next = imgw_realloc(ptr, size);\
    if (!next) {\
        imgw_set_last_error(IMGW_STATUS_ERR_OUT_OF_MEMORY);\
        return val;}\
    next;})

#else
#define imgw_critical(message, ...) imgw_log(IMGW_LOG_LEVEL_CRITICAL, message, ##__VA_ARGS__)
#define imgw_error(message, ...) imgw_log(IMGW_LOG_LEVEL_ERROR, message, ##__VA_ARGS__)
#define imgw_warning(message, ...)
#define imgw_info(message, ...)
#define imgw_debug(message, ...)
#define imgw_return_if_fail(expr)
#define imgw_return_if_true(expr)
#define imgw_return_val_if_fail(expr, val)
#define imgw_return_val_if_true(expr, val)
#define imgw_return_val_if_malloc_fail(size, val) ({\
    void* ret = imgw_malloc(size);\
    if (!ret) {\
        imgw_critical("%s: OOM", __func__);\
        return val;}\
    ret;})

#define imgw_return_val_if_realloc_fail(ptr, size, val) ({\
    void* next = imgw_realloc(ptr, size);\
    if (!next) {\
        imgw_critical("%s: OOM", __func__);\
        return val;}\
    next;})

#endif
void imgw_log(imgw_log_level_e level, const char* message, ...);
// 记下上一次操作的状态码（img.c 里面的那个是私有的）
void imgw_set_last_error(imgw_status_e status);

#pragma endregion // misc_log
#pragma region misc_frame

// 一帧图片的字节数：width * height * 通道数
uint32_t imgw_frame_calc_bytes(uint32_t width, uint32_t height, imgw_color_format_e format);
// 通道数 -> 颜色格式，通道数不对的时候返回 IMGW_COLOR_FORMAT_CNT
imgw_color_format_e imgw_format_from_channels(uint32_t channels);

#pragma endregion // misc_frame
typedef struct _imgw_pixel_info {
    imgw_color_format_e format;
    uint32_t width, height, size;
} imgw_pixel_info_t;

#define imgw_calc_align_size(size) (((size) + 15) & ~15)
#define imgw_array_len(arr) (sizeof(arr) / sizeof(arr[0]))
#define imgw_atomic_increase(obj) atomic_fetch_add_explicit(obj, 1u, memory_order_acquire)
#define imgw_atomic_decrease(obj) atomic_fetch_sub_explicit(obj, 1u, memory_order_release)
#define imgw_atomic_compare_exchange(obj, exp, des) atomic_compare_exchange_strong_explicit(obj, exp, des, memory_order_acquire, memory_order_relaxed)

uint32_t imgw_clampu(uint32_t val, uint32_t min, uint32_t max);
int32_t imgw_clampi(int32_t val, int32_t min, int32_t max);
float imgw_clampf(float val, float min, float max);

uint32_t imgw_maxu(uint32_t a, uint32_t b);
int32_t imgw_maxi(int32_t a, int32_t b);
float imgw_maxf(float a, float b);

uint32_t imgw_minu(uint32_t a, uint32_t b);
int32_t imgw_mini(int32_t a, int32_t b);
float imgw_minf(float a, float b);

uint8_t* imgw_misc_g_to_rgb(const uint8_t* src, uint32_t stride);
uint8_t* imgw_misc_ga_to_rgb(const uint8_t* src, uint32_t stride);
// 把灰度+alpha 的像素变成 rgb+alpha，stride 是像素的个数
uint8_t* imgw_misc_ga_to_rgba(const uint8_t* src, uint32_t stride);

#pragma endregion // misc
#pragma region backend
#define IMGW_DEF_BUFF_SIZE 16384
#define IMGW_DEF_BUFF_SIZE_MIN 16
#pragma region backend_reader

typedef struct _imgw_reader_backend imgw_reader_backend_t;
// 把解码好的像素交出来（像素还是后端的所有物）
typedef const uint8_t* (*pfn_imgw_reader_backend_decode)(imgw_reader_backend_t* be, uint32_t* size);
// 填写图片的信息
typedef bool (*pfn_imgw_reader_backend_query)(imgw_reader_backend_t* be, imgw_pixel_info_t* info);
// 把像素的所有权拿走，同时销毁后端
typedef uint8_t* (*pfn_imgw_reader_backend_steal)(imgw_reader_backend_t* be, uint32_t* size);
//
// 后端的约定：
//   - 后端是饿汉模式的：创建的时候整个码流就解码完了，
//     read 只是把已经解码好的像素交出来，
//   - steal 把像素的所有权交给调用方，同时销毁后端，
//   - notify 销毁后端，像素也会被一起释放。
typedef struct _imgw_reader_backend {
    pfn_imgw_notify notify;
    pfn_imgw_reader_backend_query query;
    pfn_imgw_reader_backend_decode read;
    pfn_imgw_reader_backend_steal steal;
    // 这个后端认识的是哪种格式（用来填写 imgw_info_t::codec）
    imgw_codec_format_e codec;
} imgw_reader_backend_t;

// 后端认识这个格式就创建，失败返回 NULL
imgw_reader_backend_t* imgw_reader_backend_jxlw_new(const uint8_t* buff, uint32_t size);
imgw_reader_backend_t* imgw_reader_backend_png_new(const uint8_t* buff, uint32_t size);
imgw_reader_backend_t* imgw_reader_backend_qoi_new(const uint8_t* buff, uint32_t size);
imgw_reader_backend_t* imgw_reader_backend_stb_new(const uint8_t* buff, uint32_t size);

#pragma endregion // backend_reader

#pragma region backend_writer
typedef struct _imgw_writer_backend imgw_writer_backend_t;
// 把像素编码成目标格式，返回的缓冲区归调用方所有，大小写入 args->output.size
typedef uint8_t* (*pfn_imgw_writer_backend_encode)(imgw_writer_backend_t* be, const uint8_t* src, imgw_writer_args_u* args);
typedef struct _imgw_writer_backend {
    pfn_imgw_notify notify;
    pfn_imgw_writer_backend_encode encode;
} imgw_writer_backend_t;

imgw_writer_backend_t* imgw_writer_backend_jxlw_new(imgw_codec_format_e codec);
imgw_writer_backend_t* imgw_writer_backend_png_new(imgw_codec_format_e codec);
imgw_writer_backend_t* imgw_writer_backend_qoi_new(imgw_codec_format_e codec);
imgw_writer_backend_t* imgw_writer_backend_stb_new(imgw_codec_format_e codec);

#pragma endregion // backend_writer
#pragma endregion // backend
