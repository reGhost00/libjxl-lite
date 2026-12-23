#pragma once
#include "webplite.h"

#pragma region misc
#define WPL_LIKELY(expr) __builtin_expect(!!(expr), 1)
#define WPL_UNLIKELY(expr) __builtin_expect(!!(expr), 0)
#define wpl_calc_align_size(size) (((size) + 15) & ~15)
#define wpl_atomic_increase(obj) atomic_fetch_add_explicit(obj, 1u, memory_order_acquire)
#define wpl_atomic_decrease(obj) atomic_fetch_sub_explicit(obj, 1u, memory_order_release)

typedef struct _wpl_frame {
    uint32_t width, height, ch, size;
    uint8_t* pixs;
} wpl_frame_t;

uint32_t wpl_clampu(uint32_t val, uint32_t min, uint32_t max);
int32_t wpl_clampi(int32_t val, int32_t min, int32_t max);
float wpl_clampf(float val, float min, float max);

uint32_t wpl_maxu(uint32_t a, uint32_t b);
int32_t wpl_maxi(int32_t a, int32_t b);
float wpl_maxf(float a, float b);

uint32_t wpl_minu(uint32_t a, uint32_t b);
int32_t wpl_mini(int32_t a, int32_t b);
float wpl_minf(float a, float b);

uint8_t* wpl_misc_g_to_rgb(const uint8_t* src, uint32_t stride);
uint8_t* wpl_misc_ga_to_rgba(const uint8_t* src, uint32_t stride);
#pragma region misc_alloc
void* wpl_malloc(size_t size);
void* wpl_realloc(void* ptr, size_t size);
void* wpl_calloc(size_t count, size_t size);

#pragma endregion misc_alloc
#pragma region misc_log
#ifdef WPL_DEBUG
#define wpl_critical(message, ...) wpl_log(WPL_LOG_LEVEL_CRITICAL, message, ##__VA_ARGS__)
#define wpl_error(message, ...)    wpl_log(WPL_LOG_LEVEL_ERROR, message, ##__VA_ARGS__)
#define wpl_warning(message, ...)  wpl_log(WPL_LOG_LEVEL_WARNING, message, ##__VA_ARGS__)
#define wpl_info(message, ...)     wpl_log(WPL_LOG_LEVEL_INFO, message, ##__VA_ARGS__)
#define wpl_debug(message, ...)    wpl_log(WPL_LOG_LEVEL_DEBUG, message, ##__VA_ARGS__)

#define wpl_return_if_fail(expr) do {\
    if (__builtin_expect(!(expr), 0)) {\
        wpl_warning("%s: %s", __func__, #expr);\
        return;\
    }} while (0)

#define wpl_return_if_true(expr) do {\
    if (__builtin_expect(!!(expr), 0)) {\
        wpl_warning("%s: %s", __func__, #expr);\
        return;\
    }} while (0)

#define wpl_return_val_if_fail(expr, val) do {\
    if (__builtin_expect(!(expr), 0)) {\
        wpl_warning("%s: %s", __func__, #expr);\
        return val;\
    }} while (0)

#define wpl_return_val_if_true(expr, val) do {\
    if (__builtin_expect(!!(expr), 0)) {\
        wpl_warning("%s: %s", __func__, #expr);\
        return val;\
    }} while (0)
#else // WPL_DEBUG
#define wpl_critical(message, ...) wpl_log(WPL_LOG_LEVEL_CRITICAL, message, ##__VA_ARGS__)
#define wpl_error(message, ...)    wpl_log(WPL_LOG_LEVEL_ERROR, message, ##__VA_ARGS__)
#define wpl_warning(message, ...)
#define wpl_info(message, ...)
#define wpl_debug(message, ...)
#define wpl_return_if_fail(expr)
#define wpl_return_if_true(expr)
#define wpl_return_val_if_fail(expr, val)
#define wpl_return_val_if_true(expr, val)
#endif // WPL_DEBUG
#define wpl_return_val_if_malloc_fail(size, val) ({\
    void* ret = wpl_malloc(size);\
    if (__builtin_expect(!ret, 0)) {\
        wpl_set_last_error(WPL_STATUS_ERR_OUT_OF_MEMORY);\
        return val;}\
    ret;})

#define wpl_return_val_if_realloc_fail(ptr, size, val) ({\\n    void* next = wpl_realloc(ptr, size);\
    if (__builtin_expect(!next, 0)) {\
        wpl_set_last_error(WPL_STATUS_ERR_OUT_OF_MEMORY);\
        return val;}\
    next;})
void wpl_log(wpl_log_level_e level, const char* message, ...);
wpl_status_e wpl_set_last_error(wpl_status_e status);
#pragma endregion misc_log
#pragma region misc_file
wpl_status_e wpl_read_file(const char* path, uint8_t** buff, uint32_t* size);
wpl_status_e wpl_write_file(const char* path, const uint8_t* data, uint32_t size);
#pragma endregion misc_file
#pragma endregion misc
