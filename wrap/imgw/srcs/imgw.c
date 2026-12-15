/*
 * imgw - dispatch layer.
 *
 * Responsibilities:
 *   - the default allocator and the allocator bridge
 *   - the file / memory VFS
 *   - the format probing and the dispatch to the backends
 *   - lifetime management of the readers / writers
 *
 * The dispatch layer never touches the pixels itself, it only routes to the
 * backends and normalizes the error codes.
 *
 * The decoders are tried one after the other (see g_decoders), the first one
 * that recognizes the stream and decodes it wins.  The fallback (stb_image)
 * is the last one, it is able to read the formats that have no dedicated
 * backend.
 */
#include <stdarg.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cter.h"
#include "imgw.h"
#include "inner.h"
#include "jxlw.h"
#include "wpl.h"

#pragma region misc
#pragma region misc_platform_specific
#ifndef _WIN32
#include <fcntl.h>
#include <unistd.h>
#include <pthread.h>
void imgw_rec_mutex_init(imgw_rec_mutex_t* mtx) {
    pthread_mutexattr_t attr;
    pthread_mutexattr_init(&attr);
    pthread_mutexattr_settype(&attr, PTHREAD_MUTEX_RECURSIVE);
    if (pthread_mutex_init(mtx, &attr)) {
        imgw_error("failed to initialize rec mutex");
    }
    pthread_mutexattr_destroy(&attr);
}
#endif  // _win32
#pragma endregion // misc_platform_specific
#pragma region misc_alloc
typedef enum _imgw_allocator_state : uint_fast32_t {
    E_IMGW_ALLOC_STATE_NONE,
    E_IMGW_ALLOC_STATE_PADDING,
    E_IMGW_ALLOC_STATE_DONE
} imgw_allocator_state_e;

static atomic_uint_fast32_t g_alloc_state = E_IMGW_ALLOC_STATE_NONE;

static void* imgw_default_malloc(size_t size);
static void* imgw_default_realloc(void* ptr, size_t size);
#ifdef IMGW_DEBUG
#include "sc_map.h"

static struct sc_map_64 g_tracker_table;
static atomic_uint_fast32_t g_tracker_table_cnt = 0;
static imgw_rec_mutex_t g_tracker_table_mtx;
static void imgw_tracker_free(void* ptr);

static imgw_allocator_t g_allocator = {
    .malloc = imgw_default_malloc,
    .realloc = imgw_default_realloc,
    .free = imgw_tracker_free
};

static void imgw_tracker_report_leak() { 
    const uint32_t cnt = atomic_load_explicit(&g_tracker_table_cnt, memory_order_relaxed);
    if (cnt) {
        uint64_t addr;
        size_t size, total = 0;
        sc_map_foreach(&g_tracker_table, addr, size)
        {
            imgw_log(IMGW_LOG_LEVEL_WARNING, "[imgw] Memory leak: %p %zu bytes", (void*)addr, size);
            total += size;
            free((void*)addr);
        }

        if (total)
            imgw_log(IMGW_LOG_LEVEL_WARNING, "[imgw] Memory leak: %d blocks %zu bytes", cnt, total);
    }
    if (cnt || atomic_load_explicit(&g_alloc_state, memory_order_relaxed))
        sc_map_term_64(&g_tracker_table);
}

static void* imgw_tracker_malloc(size_t size) {
    imgw_return_val_if_fail(size, NULL);
    imgw_rec_mutex_lock(&g_tracker_table_mtx);
    imgw_atomic_increase(&g_tracker_table_cnt);
    void* ptr = malloc(size);
    sc_map_put_64(&g_tracker_table, (uint64_t)ptr, size);
    imgw_rec_mutex_unlock(&g_tracker_table_mtx);
    return ptr;
}

static void* imgw_tracker_realloc(void* ptr, size_t size) {
    imgw_return_val_if_fail(size, NULL);
    if (!ptr) return imgw_tracker_malloc(size);
    imgw_rec_mutex_lock(&g_tracker_table_mtx);
    sc_map_del_64(&g_tracker_table, (uint64_t)ptr);
    if (sc_map_found(&g_tracker_table))
        imgw_atomic_decrease(&g_tracker_table_cnt);
    ptr = realloc(ptr, size);
    sc_map_put_64(&g_tracker_table, (uint64_t)ptr, size);
    imgw_rec_mutex_unlock(&g_tracker_table_mtx);
    return ptr;
}

static void imgw_tracker_free(void* ptr) {
    imgw_return_if_fail(ptr);
    imgw_rec_mutex_lock(&g_tracker_table_mtx);
    sc_map_del_64(&g_tracker_table, (uint64_t)ptr);
    if (sc_map_found(&g_tracker_table))
        imgw_atomic_decrease(&g_tracker_table_cnt);
    free(ptr);
    imgw_rec_mutex_unlock(&g_tracker_table_mtx);
}

static bool imgw_allocator_set_status() {
    imgw_allocator_state_e exp = E_IMGW_ALLOC_STATE_NONE;
    if (imgw_atomic_compare_exchange(&g_alloc_state, &exp, E_IMGW_ALLOC_STATE_PADDING)) {
        imgw_rec_mutex_init(&g_tracker_table_mtx);
        sc_map_init_64(&g_tracker_table, 0, 0);
        atexit(imgw_tracker_report_leak);
        g_allocator.malloc = imgw_tracker_malloc;
        g_allocator.realloc = imgw_tracker_realloc;

        // 底层的库用同一个分配器，它们的缓冲区才能用 imgw_free 释放
        c_set_allocator((const c_allocator_t*)&g_allocator);
        jxlw_misc_set_allocator((const jxlw_allocator_t*)&g_allocator);
        wpl_misc_set_allocator((const wpl_misc_allocator_t*)&g_allocator);
        return true;
    }
    return false;
}

#undef imgw_return_val_if_malloc_fail
#undef imgw_return_val_if_realloc_fail

#define imgw_return_val_if_malloc_fail(size, val) ({\
    void* ret = imgw_malloc(size);\
    if (!ret) {\
        g_last_status = IMGW_STATUS_ERR_OUT_OF_MEMORY;\
        return val;}\
    ret;})

#define imgw_return_val_if_realloc_fail(ptr, size, val) ({\
    void* next = imgw_realloc(ptr, size);\
    if (!next) {\
        g_last_status = IMGW_STATUS_ERR_OUT_OF_MEMORY;\
        return val;}\
    next;})
#else // IMGW_DEBUG
static imgw_allocator_t g_allocator = {
    .malloc = imgw_default_malloc,
    .realloc = imgw_default_realloc,
    .free = free
};

static bool imgw_allocator_set_status() {
    imgw_allocator_state_e exp = E_IMGW_ALLOC_STATE_NONE;
    if (imgw_atomic_compare_exchange(&g_alloc_state, &exp, E_IMGW_ALLOC_STATE_PADDING)) {
        g_allocator.malloc = malloc;
        g_allocator.realloc = realloc;

        // 底层的库用同一个分配器，它们的缓冲区才能用 imgw_free 释放
        c_set_allocator((const c_allocator_t*)&g_allocator);
        jxlw_misc_set_allocator((const jxlw_allocator_t*)&g_allocator);
        wpl_misc_set_allocator((const wpl_misc_allocator_t*)&g_allocator);
        return true;
    }
    return false;
}
#endif // IMGW_DEBUG
static void* imgw_default_malloc(size_t size) {
    if (imgw_allocator_set_status()) {
        atomic_store_explicit(&g_alloc_state, E_IMGW_ALLOC_STATE_DONE, memory_order_release);
        return g_allocator.malloc(size);
    }
    abort();
}

static void* imgw_default_realloc(void* ptr, size_t size) {
    if (imgw_allocator_set_status()) {
        atomic_store_explicit(&g_alloc_state, E_IMGW_ALLOC_STATE_DONE, memory_order_release);
        return g_allocator.realloc(ptr, size);
    }
    abort();
}

IMGW_API bool imgw_misc_set_allocator(const imgw_allocator_t* alloc) {
    // 不完整的分配器表不能用，NULL 表示恢复默认的
    if (alloc && !(alloc->malloc && alloc->realloc && alloc->free))
        return false;
    uint_fast32_t exp = E_IMGW_ALLOC_STATE_NONE;
    if (imgw_atomic_compare_exchange(&g_alloc_state, &exp, E_IMGW_ALLOC_STATE_PADDING)) {
        if (alloc) {
            memcpy(&g_allocator, alloc, sizeof(imgw_allocator_t));
        } else {
            g_allocator.malloc = malloc;
            g_allocator.realloc = realloc;
            g_allocator.free = free;
        }
        // 底层的库用同一个分配器，它们的缓冲区才能用 imgw_free 释放
        c_set_allocator((const c_allocator_t*)&g_allocator);
        jxlw_misc_set_allocator((const jxlw_allocator_t*)&g_allocator);
        wpl_misc_set_allocator((const wpl_misc_allocator_t*)&g_allocator);
        return true;
    }
    return false;
}

IMGW_API void* imgw_malloc(size_t size) {
    return g_allocator.malloc(size);
}

IMGW_API void* imgw_realloc(void* ptr, size_t size) {
    return g_allocator.realloc(ptr, size);
}

IMGW_API void imgw_free(void* ptr) {
    if (ptr) g_allocator.free(ptr);
}

#pragma endregion // misc_alloc
#pragma region misc_log
static _Thread_local imgw_status_e g_last_status = IMGW_STATUS_OK;

static void imgw_log_default_handler(imgw_log_level_e level, const char* buffer, void* usd) {
    (void)usd;
    if (IMGW_LOG_LEVEL_CRITICAL == level) {
        fprintf(stderr, "\x1b[1;41m%s\x1b[0;49m\n", buffer);
        abort();
    }
    if (IMGW_LOG_LEVEL_ERROR == level) {
        fprintf(stderr, "\x1b[91m%s\x1b[0m\n", buffer);
        return;
    }
    if (IMGW_LOG_LEVEL_WARNING == level) {
        fprintf(stderr, "\x1b[93m%s\x1b[0m\n", buffer);
        return;
    }
    if (IMGW_LOG_LEVEL_INFO == level) {
        fprintf(stderr, "\x1b[96m%s\x1b[0m\n", buffer);
        return;
    }
    fprintf(stderr, "%s\n", buffer);
}

static pfn_imgw_log_handler g_logger = imgw_log_default_handler;
static void* g_logger_usd = NULL;

void imgw_log(imgw_log_level_e level, const char* format, ...) {
    static _Thread_local char buff[3131];
    va_list args;
    va_start(args, format);
    memset(buff, 0, sizeof(buff));
    vsnprintf(buff, sizeof(buff) - 1, format, args);
    va_end(args);
    if (!g_logger) g_logger = imgw_log_default_handler;
    g_logger(level, buff, g_logger_usd);
}

void imgw_set_last_error(imgw_status_e status) {
    g_last_status = status;
}

IMGW_API imgw_status_e imgw_get_last_error() {
    imgw_status_e st = g_last_status;
    g_last_status = IMGW_STATUS_OK;
    return st;
}

/** A short human readable name of a status code, never NULL. */
IMGW_API const char* imgw_get_status_string(imgw_status_e status) {
    switch (status) {
    case IMGW_STATUS_OK: return "ok";
    case IMGW_STATUS_ERR_BAD_ARGUMENT: return "bad argument";
    case IMGW_STATUS_ERR_DECODE_FAILED: return "decode failed";
    case IMGW_STATUS_ERR_ENCODE_FAILED: return "encode failed";
    case IMGW_STATUS_ERR_IO: return "io error";
    case IMGW_STATUS_ERR_OPERATION_FAILED: return "operation failed";
    case IMGW_STATUS_ERR_OUT_OF_MEMORY: return "out of memory";
    case IMGW_STATUS_ERR_OUT_OF_RANGE: return "out of range";
    case IMGW_STATUS_ERR_UNAVAILABLE: return "operation unavailable";
    case IMGW_STATUS_ERR_UNKNOW_FORMAT: return "unknown format";
    case IMGW_STATUS_ERR_UNSUPPORTED: return "operation unsupported";
    default: break;
    }
    return "unknown error";
}

IMGW_API void imgw_set_log_handler(pfn_imgw_log_handler handler, void* usd) {
    g_logger = handler ? handler : imgw_log_default_handler;
    g_logger_usd = usd;
}
#pragma endregion // misc_log
#pragma region misc_vfs

typedef enum _imgw_file_source_mode : uint32_t {
    E_FILE_SOURCE_READ,
    E_FILE_SOURCE_WRITE,
    E_FILE_SOURCE_CNT,
} imgw_file_source_mode_e;

#ifdef _WIN32
#include <windows.h>
typedef struct _imgw_file_source {
    imgw_vfs_source_t core;
    HANDLE hwnd;
} imgw_file_source_t;

static int32_t imgw_file_source_read(uint8_t* buff, uint32_t bytes, void* usd) {
    if (!bytes) return 0;
    imgw_file_source_t* src = (imgw_file_source_t*)usd;
    if (buff && src && INVALID_HANDLE_VALUE != src->hwnd) {
        DWORD got = 0;
        if (ReadFile(src->hwnd, buff, (DWORD)bytes, &got, NULL))
            return (int32_t)got;
    }
    g_last_status = IMGW_STATUS_ERR_IO;
    return -1;
}

static int32_t imgw_file_source_write(const uint8_t* buff, uint32_t bytes, void* usd) {
    if (!bytes) return 0;
    imgw_file_source_t* src = (imgw_file_source_t*)usd;
    if (buff && src && INVALID_HANDLE_VALUE != src->hwnd) {
        DWORD wrote = 0;
        if (WriteFile(src->hwnd, buff, (DWORD)bytes, &wrote, NULL))
            return (int32_t)wrote;
    }
    g_last_status = IMGW_STATUS_ERR_IO;
    return -1;
}

static int32_t imgw_file_source_seek(int32_t offset, imgw_file_seek_e whence, void* usd) {
    imgw_file_source_t* src = (imgw_file_source_t*)usd;
    if (src && INVALID_HANDLE_VALUE != src->hwnd) {
        LARGE_INTEGER res, target = { .QuadPart = offset };
        if (SetFilePointerEx(src->hwnd, target, &res, whence)) {
            // vfs 的接口是 32 位的，太大的文件没有办法处理
            if (res.QuadPart < 0 || INT32_MAX < res.QuadPart) {
                g_last_status = IMGW_STATUS_ERR_OUT_OF_RANGE;
                return -1;
            }
            return (int32_t)(res.QuadPart & ~0u);
        }
    }
    g_last_status = IMGW_STATUS_ERR_IO;
    return -1;
}

static int32_t imgw_file_source_tell(void* usd) {
    imgw_file_source_t* src = (imgw_file_source_t*)usd;
    if (src && INVALID_HANDLE_VALUE != src->hwnd) {
        LARGE_INTEGER pos1, pos2 = { 0 };
        if (SetFilePointerEx(src->hwnd, pos2, &pos1, FILE_CURRENT)) {
            if (pos1.QuadPart < 0 || INT32_MAX < pos1.QuadPart) {
                g_last_status = IMGW_STATUS_ERR_OUT_OF_RANGE;
                return -1;
            }
            return (int32_t)pos1.QuadPart;
        }
    }
    g_last_status = IMGW_STATUS_ERR_IO;
    return -1;
}

static int32_t imgw_file_source_query(void* usd) {
    imgw_file_source_t* src = (imgw_file_source_t*)usd;
    if (src && INVALID_HANDLE_VALUE != src->hwnd) {
        LARGE_INTEGER sz;
        if (GetFileSizeEx(src->hwnd, &sz)) {
            if (sz.QuadPart < 0 || INT32_MAX < sz.QuadPart) {
                g_last_status = IMGW_STATUS_ERR_OUT_OF_RANGE;
                return -1;
            }
            return (int32_t)sz.QuadPart;
        }
    }
    g_last_status = IMGW_STATUS_ERR_IO;
    return -1;
}

// 关闭文件句柄，结构体本身由调用者管理（它可能是栈上的变量）
static void imgw_file_source_destroy(void* usd) {
    imgw_file_source_t* src = (imgw_file_source_t*)usd;
    if (src && INVALID_HANDLE_VALUE != src->hwnd) {
        CloseHandle(src->hwnd);
        src->hwnd = INVALID_HANDLE_VALUE;
    }
}

static bool imgw_file_source_init(imgw_file_source_t* src, const char* path, imgw_file_source_mode_e mode) {
    int wl = 0;
    if (src && path) {
        wl = MultiByteToWideChar(CP_UTF8, 0, path, -1, NULL, 0);
        if (0 < wl) goto step2;
        g_last_status = IMGW_STATUS_ERR_UNDEFINED;
    }
    else
        g_last_status = IMGW_STATUS_ERR_BAD_ARGUMENT;
    return false;
step2: 
    wchar_t* wp = imgw_return_val_if_malloc_fail(wl * sizeof(wchar_t), false);
    MultiByteToWideChar(CP_UTF8, 0, path, -1, wp, wl);

    DWORD access = GENERIC_READ;
    DWORD flag = OPEN_EXISTING;
    DWORD share = FILE_SHARE_READ;
    if (E_FILE_SOURCE_READ != mode) {
        access = GENERIC_WRITE;
        flag = CREATE_ALWAYS;
        share = FILE_SHARE_READ | FILE_SHARE_WRITE;
    }
    HANDLE hwnd = CreateFileW(wp, access, share, NULL, flag, 0, NULL);
    imgw_free(wp);
    if (INVALID_HANDLE_VALUE != hwnd) {
        static const imgw_vfs_source_t defs = {
            .read = imgw_file_source_read,
            .write = imgw_file_source_write,
            .seek = imgw_file_source_seek,
            .tell = imgw_file_source_tell,
            .query = imgw_file_source_query,
            // .close = imgw_file_source_close,
        };
        memcpy(src, &defs, sizeof(imgw_vfs_source_t));
        src->hwnd = hwnd;
        return true;
    }
    g_last_status = IMGW_STATUS_ERR_IO;
    return false;
}

#else //  _WIN32

typedef struct _imgw_file_source {
    imgw_vfs_source_t core;
    int fd;
} imgw_file_source_t;

static int32_t imgw_file_source_read(uint8_t* buff, uint32_t bytes, void* usd) {
    if (!bytes) return 0;
    imgw_file_source_t* src = (imgw_file_source_t*)usd;
    if (src && 0 <= src->fd)
        return (int32_t)read(src->fd, buff, (size_t)bytes);
    g_last_status = IMGW_STATUS_ERR_IO;
    return -1;
}

static int32_t imgw_file_source_write(const uint8_t* buff, uint32_t bytes, void* usd) {
    if (!bytes) return 0;
    imgw_file_source_t* src = (imgw_file_source_t*)usd;
    if (src && 0 <= src->fd)
        return (int32_t)write(src->fd, buff, (size_t)bytes);
    g_last_status = IMGW_STATUS_ERR_IO;
    return -1;
}

static int32_t imgw_file_source_seek(int32_t offset, imgw_file_seek_e whence, void* usd) {
    imgw_file_source_t* src = (imgw_file_source_t*)usd;
    if (src && 0 <= src->fd)
        return (int32_t)lseek(src->fd, (off_t)offset, whence);
    g_last_status = IMGW_STATUS_ERR_IO;
    return -1;
}

static int32_t imgw_file_source_tell(void* usd) {
    imgw_file_source_t* src = (imgw_file_source_t*)usd;
    if (src && 0 <= src->fd)
        return (int32_t)lseek(src->fd, 0, SEEK_CUR);
    g_last_status = IMGW_STATUS_ERR_IO;
    return -1;
}

static int32_t imgw_file_source_query(void* usd) {
    imgw_file_source_t* src = (imgw_file_source_t*)usd;
    if (src && 0 <= src->fd) {
        off_t cur = lseek(src->fd, 0, SEEK_CUR);
        if (0 <= cur) {
            off_t end = lseek(src->fd, 0, SEEK_END);
            lseek(src->fd, cur, SEEK_SET);
            return (int32_t)end;
        }
    }
    g_last_status = IMGW_STATUS_ERR_IO;
    return -1;
}

// 关闭文件句柄，结构体本身由调用者管理（它可能是栈上的变量）
static void imgw_file_source_close(void* usd) {
    imgw_file_source_t* src = (imgw_file_source_t*)usd;
    if (src && 0 <= src->fd) {
        close(src->fd);
        src->fd = -1;
    }
}

static bool imgw_file_source_init(imgw_file_source_t* src, const char* path, imgw_file_source_mode_e mode) {
    if (src && path) {
        if (E_FILE_SOURCE_READ != mode)
            src->fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0666);
        else
            src->fd = open(path, O_RDONLY);
        if (0 <= src->fd)
            goto step2;
        g_last_status = IMGW_STATUS_ERR_IO;
    }
    else
        g_last_status = IMGW_STATUS_ERR_BAD_ARGUMENT;
    return false;
step2: {
    static const imgw_vfs_source_t defs = {
        .read = imgw_file_source_read,
        .write = imgw_file_source_write,
        .seek = imgw_file_source_seek,
        .tell = imgw_file_source_tell,
        .query = imgw_file_source_query,
        .close = imgw_file_source_close,
    };
    memcpy(src, &defs, sizeof(imgw_vfs_source_t));
    return true;
}
}

#endif //  _WIN32

typedef struct _imgw_mem_source {
    imgw_vfs_source_t core;
    uint8_t* buff;
    uint32_t size, pos;
} imgw_mem_source_t;

static int32_t imgw_mem_source_read(uint8_t* buff, uint32_t bytes, void* usd) {
    if (!bytes) return 0;
    imgw_mem_source_t* src = (imgw_mem_source_t*)usd;
    if (buff && src) {
        if (bytes > src->size - src->pos)
            bytes = src->size - src->pos;
        memcpy(buff, src->buff + src->pos, bytes);
        src->pos += bytes;
        return (int32_t)bytes;
    }
    return -1;
}

static int32_t imgw_mem_source_write(const uint8_t* buff, uint32_t bytes, void* usd) {
    if (!bytes) return 0;
    imgw_mem_source_t* src = (imgw_mem_source_t*)usd;
    if (buff && src) {
        if (UINT32_MAX - src->pos < bytes) {
            g_last_status = IMGW_STATUS_ERR_OUT_OF_RANGE;
            return -1;
        }
        uint32_t need = src->pos + bytes;
        if (need > src->size && UINT32_MAX - 15 > need) {
            need = imgw_calc_align_size(need);
            uint8_t* next = (uint8_t*)imgw_realloc(src->buff, need);
            if (!next) {
                g_last_status = IMGW_STATUS_ERR_OUT_OF_MEMORY;
                return -1;
            }
            src->buff = next;
            src->size = need;
        }
        memcpy(src->buff + src->pos, buff, bytes);
        src->pos += bytes;
        return (int32_t)bytes;
    }
    g_last_status = IMGW_STATUS_ERR_BAD_ARGUMENT;
    return -1;
}

static int32_t imgw_mem_source_seek(int32_t offset, imgw_file_seek_e whence, void* usd) {
    imgw_mem_source_t* src = (imgw_mem_source_t*)usd;
    if (src && src->buff) {
        if (IMGW_FILE_SEEK_SET == whence) {
            if (0 <= offset && offset <= (int32_t)src->size) {
                src->pos = (uint32_t)offset;
                return offset;
            }
        }
        else if (IMGW_FILE_SEEK_CUR == whence) {
            int32_t next = (int32_t) src->pos + offset;
            if (0 <= next && next <= (int32_t)src->size) {
                src->pos = next;
                return next;
            }
        }
        else if (IMGW_FILE_SEEK_END == whence) {
            int32_t next = (int32_t)src->size + offset;
            if (0 <= next && next <= (int32_t)src->size) {
                src->pos = next;
                return next;
            }
        }
        // int32_t next = offset;
        // if (IMGW_FILE_SEEK_SET == whence) next = offset;
        // else if (IMGW_FILE_SEEK_CUR == whence) next = (int32_t)src->pos + offset;
        // else if (IMGW_FILE_SEEK_END == whence) next = (int32_t)src->size + offset;
        // if (0 <= next && next <= (int32_t)src->size) {
        //     src->pos = (uint32_t)next;
        //     return next;
        // }
    }
    g_last_status = IMGW_STATUS_ERR_BAD_ARGUMENT;
    return -1;
}

static int32_t imgw_mem_source_tell(void* usd) {
    imgw_mem_source_t* src = (imgw_mem_source_t*)usd;
    if (src && src->buff)
        return (int32_t)src->pos;
    g_last_status = IMGW_STATUS_ERR_BAD_ARGUMENT;
    return -1;
}

static int32_t imgw_mem_source_query(void* usd) {
    imgw_mem_source_t* src = (imgw_mem_source_t*)usd;
    if (src && src->buff)
        return (int32_t)src->size;
    g_last_status = IMGW_STATUS_ERR_BAD_ARGUMENT;
    return -1;
}

static void imgw_mem_source_destroy(imgw_mem_source_t* src) {
    if (src && src->buff) {
        imgw_free(src->buff);
        memset(src, 0, sizeof(imgw_mem_source_t));
    }
}

static bool imgw_mem_source_init_take(imgw_mem_source_t* src, uint8_t* buff, uint32_t size) {
    if (!src) {
        g_last_status = IMGW_STATUS_ERR_BAD_ARGUMENT;
        return false;
    }
    static const imgw_vfs_source_t defs = {
        .read = imgw_mem_source_read,
        .write = imgw_mem_source_write,
        .seek = imgw_mem_source_seek,
        .tell = imgw_mem_source_tell,
        .query = imgw_mem_source_query,
    };
    memcpy(src, &defs, sizeof(imgw_vfs_source_t));
    src->buff = buff;
    src->size = size;
    src->pos = 0;
    return true;
}

static bool imgw_mem_source_init(imgw_mem_source_t* src, const uint8_t* buff, uint32_t size) {
    if (buff && size) {
        uint8_t* copy = imgw_return_val_if_malloc_fail(size, false);
        memcpy(copy, buff, size);
        return imgw_mem_source_init_take(src, copy, size);
    }
    return imgw_mem_source_init_take(src, NULL, 0);
}

/**
 * Write a buffer into a file.
 */
static imgw_status_e imgw_write_file(const char* path, const uint8_t* data, uint32_t size) {
    if (!path || (!data && size)) {
        g_last_status = IMGW_STATUS_ERR_BAD_ARGUMENT;
        return g_last_status;
    }
    imgw_file_source_t src;
    if (!imgw_file_source_init(&src, path, E_FILE_SOURCE_WRITE))
        return g_last_status;
    int32_t wrote = 0;
    if (src.core.write)
        wrote = src.core.write(data, size, &src);
    imgw_file_source_destroy(&src);
    if (wrote != (int32_t)size) {
        g_last_status = IMGW_STATUS_ERR_IO;
        return g_last_status;
    }
    g_last_status = IMGW_STATUS_OK;
    return g_last_status;
}

static bool imgw_vfs_source_read_prepare(const imgw_vfs_source_t* src, void* usd) { 
    if (!(src && src->read)) {
        g_last_status = IMGW_STATUS_ERR_BAD_ARGUMENT;
        return false;
    }
    if (src->open && !src->open(usd)) {
        g_last_status = IMGW_STATUS_ERR_OPERATION_FAILED;
        return false;
    }
    return true;
}

static bool imgw_vfs_source_general_prepare(const imgw_vfs_source_t* src, void* usd) { 
    if (!(src && src->read && src->write)) {
        g_last_status = IMGW_STATUS_ERR_BAD_ARGUMENT;
        return false;
    }
    if (src->open && !src->open(usd)) {
        g_last_status = IMGW_STATUS_ERR_OPERATION_FAILED;
        return false;
    }
    return true;
}

static uint8_t* imgw_vfs_source_read(const imgw_vfs_source_t* src, void* usd, uint32_t* size) {
    if (src->seek) {
        uint8_t* res = NULL;
        const int32_t len = src->seek(0, IMGW_FILE_SEEK_END, usd);
        if (0 < len) {
            const uint32_t total = (uint32_t)len;
            uint8_t* buff = imgw_return_val_if_malloc_fail(imgw_calc_align_size(total), NULL);
            if (!buff) return NULL;
            if (0 > src->seek(0, IMGW_FILE_SEEK_SET, usd)) {
                imgw_free(buff);
                g_last_status = IMGW_STATUS_ERR_IO;
                return NULL;
            }
            // 一次不一定读得完，要一直读到满或者读不出东西为止
            uint32_t got = 0;
            while (got < total) {
                const int32_t n = src->read(buff + got, total - got, usd);
                if (0 >= n) break;
                got += (uint32_t)n;
            }
            if (got) {
                *size = got;
                res = buff;
            }
            else {
                imgw_free(buff);
                g_last_status = IMGW_STATUS_ERR_IO;
            }
        }
        else
            g_last_status = IMGW_STATUS_ERR_IO;
        return res;
    }

    uint8_t chunk[IMGW_DEF_BUFF_SIZE];
    c_byte_array_t* arr = c_byte_array_sized_new(IMGW_DEF_BUFF_SIZE);
    if (!arr) {
        g_last_status = IMGW_STATUS_ERR_OUT_OF_MEMORY;
        return NULL;
    }
    while (UINT32_MAX > arr->len) {
        int32_t got = src->read(chunk, IMGW_DEF_BUFF_SIZE, usd);
        if (0 >= got) break;
        c_byte_array_append(arr, chunk, (uint32_t)got);
    }
    if (arr->len) {
        *size = arr->len;
        return c_byte_array_free(arr, false);
    }
    c_byte_array_free(arr, true);
    return NULL;
}

#pragma endregion // misc_vfs

IMGW_API imgw_codec_format_e imgw_probe(const uint8_t* buff, uint32_t size) {
    if (!(buff && 4 <= size)) return IMGW_CODEC_FORMAT_UNKNOW;
    // jpeg
    if (0xff == buff[0] && 0xd8 == buff[1]) return IMGW_CODEC_FORMAT_JPEG;
    // png
    if (0x89 == buff[0] && 'P' == buff[1] && 'N' == buff[2] && 'G' == buff[3]) return IMGW_CODEC_FORMAT_PNG;
    // qoi
    if (0 == memcmp(buff, "qoif", 4)) return IMGW_CODEC_FORMAT_QOI;
    // webp
    if (12 <= size && 0 == memcmp(buff, "RIFF", 4) && 0 == memcmp(buff + 8, "WEBP", 4)) return IMGW_CODEC_FORMAT_WEBP;
    // bmp
    if ('B' == buff[0] && 'M' == buff[1]) return IMGW_CODEC_FORMAT_BMP;
    // jxl
    if (JXLW_CODEC_FORMAT_JXL == jxlw_probe(buff, size)) return IMGW_CODEC_FORMAT_JXL;
    return IMGW_CODEC_FORMAT_UNKNOW;
}



IMGW_API uint32_t imgw_format_channels(imgw_color_format_e format) {
    switch (format) {
    case IMGW_COLOR_FORMAT_GRAY: return 1;
    case IMGW_COLOR_FORMAT_GRAYA: return 2;
    case IMGW_COLOR_FORMAT_RGB: return 3;
    case IMGW_COLOR_FORMAT_RGBA: return 4;
    default: break;
    }
    return 0;
}

uint32_t imgw_frame_calc_bytes(uint32_t width, uint32_t height, imgw_color_format_e format) {
    const uint32_t channels = imgw_format_channels(format);
    if (!channels || !width || !height) return 0;
    // 先算宽高，乘通道数的时候不能溢出
    if (UINT32_MAX / height < width) return 0;
    const uint64_t count = (uint64_t)width * (uint64_t)height;
    if (UINT32_MAX / channels < count) return 0;
    return (uint32_t)(count * channels);
}

imgw_color_format_e imgw_format_from_channels(uint32_t channels) {
    switch (channels) {
    case 1: return IMGW_COLOR_FORMAT_GRAY;
    case 2: return IMGW_COLOR_FORMAT_GRAYA;
    case 3: return IMGW_COLOR_FORMAT_RGB;
    case 4: return IMGW_COLOR_FORMAT_RGBA;
    default: break;
    }
    return IMGW_COLOR_FORMAT_CNT;
}


#define impl_clamp(name, type) type name(type val, type min, type max) { \
    if (val < min) return min;\
    if (val > max) return max;\
    return val;}
#define impl_max(name, type) type name(type a, type b) { return a > b ? a : b; }
#define impl_min(name, type) type name(type a, type b) { return a < b ? a : b; }

impl_clamp(imgw_clampu, uint32_t)
impl_clamp(imgw_clampi, int32_t)
impl_clamp(imgw_clampf, float)

impl_max(imgw_maxu, uint32_t)
impl_max(imgw_maxi, int32_t)
impl_max(imgw_maxf, float)

impl_min(imgw_minu, uint32_t)
impl_min(imgw_mini, int32_t)
impl_min(imgw_minf, float)

#undef impl_clamp
#undef impl_max
#undef impl_min

//
// 灰度+alpha -> rgb+alpha 的转换。
// 有些机器上有 avx2 或者 sse4.2，转换会快一点，
// 但是代码要先编译成对应的指令集，运行时再检查 cpu 有没有支持。

static uint8_t* imgw_misc_g_to_rgb_scaler(const uint8_t* src, uint32_t stride) {
    uint8_t* dst = imgw_return_val_if_malloc_fail(imgw_calc_align_size((size_t)stride * 3), NULL);
    const uint8_t *ps;
    uint8_t *pd;
    for (uint32_t i = 0; i < stride; i++) {
        ps = src + i;
        pd = dst + (size_t)i * 3;
        pd[0] = ps[0];
        pd[1] = ps[0];
        pd[2] = ps[0];
    }
    return dst;
}

static uint8_t* imgw_misc_ga_to_rgb_scaler(const uint8_t* src, uint32_t stride) {
    uint8_t* dst = imgw_return_val_if_malloc_fail(imgw_calc_align_size((size_t)stride * 3), NULL);
    const uint8_t *ps;
    uint8_t *pd;
    for (uint32_t i = 0; i < stride; i++) {
        ps = src + (size_t)i * 2;
        pd = dst + (size_t)i * 3;
        pd[0] = ps[0];
        pd[1] = ps[0];
        pd[2] = ps[0];
    }
    return dst;
}

static uint8_t* imgw_misc_ga_to_rgba_scaler(const uint8_t* src, uint32_t stride) {
    uint8_t* dst = imgw_return_val_if_malloc_fail(imgw_calc_align_size((size_t)stride * 4), NULL);
    const uint8_t *ps;
    uint8_t *pd;
    for (uint32_t i = 0; i < stride; i++) {
        ps = src + (size_t)i * 2;
        pd = dst + (size_t)i * 4;
        pd[0] = ps[0];
        pd[1] = ps[0];
        pd[2] = ps[0];
        pd[3] = ps[1];
    }
    return dst;
}

#if defined(__x86_64__) || defined(_M_X64) || defined(__i386__) || defined(_M_IX86)
#include <immintrin.h>
// 一个像素是 2 个字节（灰度+alpha），转换之后是 4 个字节
static const uint8_t g_ga_shuf[16] = {
    0, 0, 0, 1,
    2, 2, 2, 3,
    4, 4, 4, 5,
    6, 6, 6, 7
};

// g -> rgb：16 个像素进（16 字节），48 字节出，拆成 3 个 16 字节的块
// 第 j 个输出字节就是第 j/3 个像素的灰度值
static const uint8_t g_g_to_rgb_shuf0[16] = {
    0, 0, 0, 1, 1, 1, 2, 2, 2, 3, 3, 3, 4, 4, 4, 5
};
static const uint8_t g_g_to_rgb_shuf1[16] = {
    5, 5, 6, 6, 6, 7, 7, 7, 8, 8, 8, 9, 9, 9, 10, 10
};
static const uint8_t g_g_to_rgb_shuf2[16] = {
    10, 11, 11, 11, 12, 12, 12, 13, 13, 13, 14, 14, 14, 15, 15, 15
};

// ga -> rgb：8 个像素进（16 字节），24 字节出（16 + 8），alpha 丢掉
// 像素 p 的灰度在 2*p
static const uint8_t g_ga_to_rgb_shuf0[16] = {
    0, 0, 0, 2, 2, 2, 4, 4, 4, 6, 6, 6, 8, 8, 8, 10
};
static const uint8_t g_ga_to_rgb_shuf1[16] = {
    10, 10, 12, 12, 12, 14, 14, 14, 0, 0, 0, 0, 0, 0, 0, 0
};

__attribute__((target("avx2")))
static uint8_t* imgw_misc_g_to_rgb_avx2(const uint8_t* src, uint32_t stride) {
    const __m256i m0 = _mm256_broadcastsi128_si256(_mm_loadu_si128((const __m128i*)g_g_to_rgb_shuf0));
    const __m256i m1 = _mm256_broadcastsi128_si256(_mm_loadu_si128((const __m128i*)g_g_to_rgb_shuf1));
    const __m256i m2 = _mm256_broadcastsi128_si256(_mm_loadu_si128((const __m128i*)g_g_to_rgb_shuf2));
    uint8_t* dst = imgw_return_val_if_malloc_fail(imgw_calc_align_size((size_t)stride * 3 + 16), NULL);
    if (!dst) return NULL;
    uint32_t i = 0;
    // 一次 32 个像素，两个 lane 各处理 16 个， shuffle 表完全一样
    for (; i + 32 <= stride; i += 32) {
        __m256i x = _mm256_loadu_si256((const __m256i*)(src + i));
        uint8_t* pd0 = dst + (size_t)i * 3;
        uint8_t* pd1 = dst + (size_t)(i + 16) * 3;
        __m256i r0 = _mm256_shuffle_epi8(x, m0);
        __m256i r1 = _mm256_shuffle_epi8(x, m1);
        __m256i r2 = _mm256_shuffle_epi8(x, m2);
        _mm_storeu_si128((__m128i*)(pd0), _mm256_castsi256_si128(r0));
        _mm_storeu_si128((__m128i*)(pd1), _mm256_extracti128_si256(r0, 1));
        _mm_storeu_si128((__m128i*)(pd0 + 16), _mm256_castsi256_si128(r1));
        _mm_storeu_si128((__m128i*)(pd1 + 16), _mm256_extracti128_si256(r1, 1));
        _mm_storeu_si128((__m128i*)(pd0 + 32), _mm256_castsi256_si128(r2));
        _mm_storeu_si128((__m128i*)(pd1 + 32), _mm256_extracti128_si256(r2, 1));
    }
    for (; i < stride; i++) {
        const uint8_t* ps = src + i;
        uint8_t* pd = dst + (size_t)i * 3;
        pd[0] = ps[0];
        pd[1] = ps[0];
        pd[2] = ps[0];
    }
    return dst;
}

__attribute__((target("sse4.2")))
static uint8_t* imgw_misc_g_to_rgb_sse42(const uint8_t* src, uint32_t stride) {
    const __m128i m0 = _mm_loadu_si128((const __m128i*)g_g_to_rgb_shuf0);
    const __m128i m1 = _mm_loadu_si128((const __m128i*)g_g_to_rgb_shuf1);
    const __m128i m2 = _mm_loadu_si128((const __m128i*)g_g_to_rgb_shuf2);
    uint8_t* dst = imgw_return_val_if_malloc_fail(imgw_calc_align_size((size_t)stride * 3 + 16), NULL);
    if (!dst) return NULL;
    uint32_t i = 0;
    for (; i + 16 <= stride; i += 16) {
        __m128i x = _mm_loadu_si128((const __m128i*)(src + i));
        uint8_t* pd = dst + (size_t)i * 3;
        _mm_storeu_si128((__m128i*)(pd), _mm_shuffle_epi8(x, m0));
        _mm_storeu_si128((__m128i*)(pd + 16), _mm_shuffle_epi8(x, m1));
        _mm_storeu_si128((__m128i*)(pd + 32), _mm_shuffle_epi8(x, m2));
    }
    for (; i < stride; i++) {
        const uint8_t* ps = src + i;
        uint8_t* pd = dst + (size_t)i * 3;
        pd[0] = ps[0];
        pd[1] = ps[0];
        pd[2] = ps[0];
    }
    return dst;
}

__attribute__((target("avx2")))
static uint8_t* imgw_misc_ga_to_rgb_avx2(const uint8_t* src, uint32_t stride) {
    const __m256i m0 = _mm256_broadcastsi128_si256(_mm_loadu_si128((const __m128i*)g_ga_to_rgb_shuf0));
    const __m256i m1 = _mm256_broadcastsi128_si256(_mm_loadu_si128((const __m128i*)g_ga_to_rgb_shuf1));
    uint8_t* dst = imgw_return_val_if_malloc_fail(imgw_calc_align_size((size_t)stride * 3 + 16), NULL);
    if (!dst) return NULL;
    uint32_t i = 0;
    // 一次 16 个像素，每个 lane 8 个像素（16 字节进，24 字节出）
    for (; i + 16 <= stride; i += 16) {
        __m256i x = _mm256_loadu_si256((const __m256i*)(src + (size_t)i * 2));
        uint8_t* pd0 = dst + (size_t)i * 3;
        uint8_t* pd1 = dst + (size_t)(i + 8) * 3;
        __m256i r0 = _mm256_shuffle_epi8(x, m0);
        __m256i r1 = _mm256_shuffle_epi8(x, m1);
        _mm_storeu_si128((__m128i*)(pd0), _mm256_castsi256_si128(r0));
        _mm_storeu_si128((__m128i*)(pd1), _mm256_extracti128_si256(r0, 1));
        _mm_storel_epi64((__m128i*)(pd0 + 16), _mm256_castsi256_si128(r1));
        _mm_storel_epi64((__m128i*)(pd1 + 16), _mm256_extracti128_si256(r1, 1));
    }
    for (; i < stride; i++) {
        const uint8_t* ps = src + (size_t)i * 2;
        uint8_t* pd = dst + (size_t)i * 3;
        pd[0] = ps[0];
        pd[1] = ps[0];
        pd[2] = ps[0];
    }
    return dst;
}

__attribute__((target("sse4.2")))
static uint8_t* imgw_misc_ga_to_rgb_sse42(const uint8_t* src, uint32_t stride) {
    const __m128i m0 = _mm_loadu_si128((const __m128i*)g_ga_to_rgb_shuf0);
    const __m128i m1 = _mm_loadu_si128((const __m128i*)g_ga_to_rgb_shuf1);
    uint8_t* dst = imgw_return_val_if_malloc_fail(imgw_calc_align_size((size_t)stride * 3 + 16), NULL);
    if (!dst) return NULL;
    uint32_t i = 0;
    for (; i + 8 <= stride; i += 8) {
        __m128i x = _mm_loadu_si128((const __m128i*)(src + (size_t)i * 2));
        uint8_t* pd = dst + (size_t)i * 3;
        _mm_storeu_si128((__m128i*)(pd), _mm_shuffle_epi8(x, m0));
        _mm_storel_epi64((__m128i*)(pd + 16), _mm_shuffle_epi8(x, m1));
    }
    for (; i < stride; i++) {
        const uint8_t* ps = src + (size_t)i * 2;
        uint8_t* pd = dst + (size_t)i * 3;
        pd[0] = ps[0];
        pd[1] = ps[0];
        pd[2] = ps[0];
    }
    return dst;
}

__attribute__((target("avx2")))
static uint8_t* imgw_misc_ga_to_rgba_avx2(const uint8_t* src, uint32_t stride) {
    const __m128i mask = _mm_loadu_si128((const __m128i*)g_ga_shuf);
    uint8_t* dst = imgw_return_val_if_malloc_fail(imgw_calc_align_size((size_t)stride * 4), NULL);
    uint32_t i = 0;
    for (; i + 8 <= stride; i += 8) {
        // 两个 128 位的块， shuffle 之后是连续的
        __m128i lo = _mm_loadu_si128((const __m128i*)(src + (size_t)i * 2));
        __m128i hi = _mm_loadu_si128((const __m128i*)(src + (size_t)i * 2 + 8));
        _mm_storeu_si128((__m128i*)(dst + (size_t)i * 4), _mm_shuffle_epi8(lo, mask));
        _mm_storeu_si128((__m128i*)(dst + (size_t)i * 4 + 16), _mm_shuffle_epi8(hi, mask));
    }
    for (; i < stride; i++) {
        const uint8_t* ps = src + (size_t)i * 2;
        uint8_t* pd = dst + (size_t)i * 4;
        pd[0] = ps[0];
        pd[1] = ps[0];
        pd[2] = ps[0];
        pd[3] = ps[1];
    }
    return dst;
}

__attribute__((target("sse4.2")))
static uint8_t* imgw_misc_ga_to_rgba_sse42(const uint8_t* src, uint32_t stride) {
    const __m128i mask = _mm_loadu_si128((const __m128i*)g_ga_shuf);
    uint8_t* dst = imgw_return_val_if_malloc_fail(imgw_calc_align_size((size_t)stride * 4), NULL);
    uint32_t i = 0;
    for (; i + 4 <= stride; i += 4) {
        __m128i x = _mm_loadu_si128((const __m128i*)(src + (size_t)i * 2));
        _mm_storeu_si128((__m128i*)(dst + (size_t)i * 4), _mm_shuffle_epi8(x, mask));
    }
    for (; i < stride; i++) {
        const uint8_t* ps = src + (size_t)i * 2;
        uint8_t* pd = dst + (size_t)i * 4;
        pd[0] = ps[0];
        pd[1] = ps[0];
        pd[2] = ps[0];
        pd[3] = ps[1];
    }
    return dst;
}

uint8_t* imgw_misc_g_to_rgb(const uint8_t* src, uint32_t stride) {
    imgw_return_val_if_fail(src && stride, NULL);
    uint64_t size = (uint64_t)stride * 3ul;
    if (UINT32_MAX < size) {
        imgw_warning("%s: out of range", __func__);
        return NULL;
    }
    if (IMGW_DEF_BUFF_SIZE < stride) {
        if (__builtin_cpu_supports("avx2"))
            return imgw_misc_g_to_rgb_avx2(src, stride);
        if (__builtin_cpu_supports("sse4.2"))
            return imgw_misc_g_to_rgb_sse42(src, stride);
    }
    return imgw_misc_g_to_rgb_scaler(src, stride);
}

uint8_t* imgw_misc_ga_to_rgb(const uint8_t* src, uint32_t stride) {
    imgw_return_val_if_fail(src && stride, NULL);
    uint64_t size = (uint64_t)stride * 3ul;
    if (UINT32_MAX < size) {
        imgw_warning("%s: out of range", __func__);
        return NULL;
    }
    if (IMGW_DEF_BUFF_SIZE < stride) {
        if (__builtin_cpu_supports("avx2"))
            return imgw_misc_ga_to_rgb_avx2(src, stride);
        if (__builtin_cpu_supports("sse4.2"))
            return imgw_misc_ga_to_rgb_sse42(src, stride);
    }
    return imgw_misc_ga_to_rgb_scaler(src, stride);
}

uint8_t* imgw_misc_ga_to_rgba(const uint8_t* src, uint32_t stride) {
    imgw_return_val_if_fail(src && stride, NULL);
    uint64_t size = (uint64_t)stride * 4ul;
    if (UINT32_MAX < size) {
        imgw_warning("%s: out of range", __func__);
        return NULL;
    }
    if (IMGW_DEF_BUFF_SIZE < stride) {
        if (__builtin_cpu_supports("avx2"))
            return imgw_misc_ga_to_rgba_avx2(src, stride);
        if (__builtin_cpu_supports("sse4.2"))
            return imgw_misc_ga_to_rgba_sse42(src, stride);
    }
#else // x86
uint8_t* imgw_misc_g_to_rgb(const uint8_t* src, uint32_t stride) {
    imgw_return_val_if_fail(src && stride, NULL);
    uint64_t size = (uint64_t)stride * 3ul;
    if (UINT32_MAX < size) {
        imgw_warning("%s: out of range", __func__);
        return NULL;
    }

    return imgw_misc_g_to_rgb_scaler(src, stride);
}

uint8_t* imgw_misc_ga_to_rgb(const uint8_t* src, uint32_t stride) {
    imgw_return_val_if_fail(src && stride, NULL);
    uint64_t size = (uint64_t)stride * 3ul;
    if (UINT32_MAX < size) {
        imgw_warning("%s: out of range", __func__);
        return NULL;
    }

    return imgw_misc_ga_to_rgb_scaler(src, stride);
}

uint8_t* imgw_misc_ga_to_rgba(const uint8_t* src, uint32_t stride) {
    imgw_return_val_if_fail(src && stride, NULL);
    uint64_t size = (uint64_t)stride * 4ull;
    if (UINT32_MAX < size) {
        imgw_warning("%s: out of range", __func__);
        return NULL;
    }
#endif // x86
    return imgw_misc_ga_to_rgba_scaler(src, stride);
}

#pragma endregion // misc
#pragma region // reader

typedef struct _imgw_reader {
    imgw_reader_backend_t* be;
    uint8_t* raw;
    uint32_t size;
    atomic_uint_fast32_t ref;
} imgw_reader_t;

// 一个后端的初始化函数
typedef bool (*pfn_imgw_readerb)(imgw_reader_t*);

static uint8_t* imgw_reader_read_all(const imgw_vfs_source_t* src, void* usd, uint32_t* size) {
    if (imgw_vfs_source_read_prepare(src, usd)) {
        uint8_t* res = imgw_vfs_source_read(src, usd, size);
        if (src->close) src->close(usd);
        return res;
    }
    return NULL;
}

static void imgw_reader_free_core(imgw_reader_t* rd) {
    if (!rd) return;
    imgw_free(rd->raw);
    imgw_free(rd);
}

static imgw_reader_t* imgw_reader_new_core(const imgw_vfs_source_t* src, void* usd) {
    imgw_reader_t* rd = (imgw_reader_t*)imgw_return_val_if_malloc_fail(sizeof(imgw_reader_t), NULL);
    if (!rd) return NULL;
    memset(rd, 0, sizeof(imgw_reader_t));
    rd->raw = imgw_reader_read_all(src, usd, &rd->size);
    if (rd->raw && rd->size) {
        atomic_init(&rd->ref, 1);
        return rd;
    }
    imgw_free(rd->raw);
    imgw_free(rd);
    if (IMGW_STATUS_OK == g_last_status) g_last_status = IMGW_STATUS_ERR_IO;
    return NULL;
}

static bool imgw_reader_init_jxlw(imgw_reader_t* rd) {
    if (!(rd && rd->raw && rd->size)) return false;
    rd->be = imgw_reader_backend_jxlw_new(rd->raw, rd->size);
    return NULL != rd->be;
}

static bool imgw_reader_init_png(imgw_reader_t* rd) {
    if (!(rd && rd->raw && rd->size)) return false;
    rd->be = imgw_reader_backend_png_new(rd->raw, rd->size);
    return NULL != rd->be;
}

static bool imgw_reader_init_qoi(imgw_reader_t* rd) {
    if (!(rd && rd->raw && rd->size)) return false;
    rd->be = imgw_reader_backend_qoi_new(rd->raw, rd->size);
    return NULL != rd->be;
}

static bool imgw_reader_init_webp(imgw_reader_t* rd) {
    if (!(rd && rd->raw && rd->size)) return false;
    rd->be = imgw_reader_backend_webp_new(rd->raw, rd->size);
    return NULL != rd->be;
}

static bool imgw_reader_init_stb(imgw_reader_t* rd) {
    if (!(rd && rd->raw && rd->size)) return false;
    rd->be = imgw_reader_backend_stb_new(rd->raw, rd->size);
    return NULL != rd->be;
}

/**
 * Create a reader with one specific backend.
 */
static imgw_reader_t* imgw_reader_new_with(const imgw_vfs_source_t* src, void* usd, pfn_imgw_readerb init) {
    imgw_return_val_if_fail_status(src && src->read && init, IMGW_STATUS_ERR_BAD_ARGUMENT, NULL);
    g_last_status = IMGW_STATUS_OK;
    imgw_reader_t* rd = imgw_reader_new_core(src, usd);
    if (rd && init(rd))
        return rd;
    imgw_reader_free_core(rd);
    // 后端不认识这个格式的时候不会留下错误的状态
    if (IMGW_STATUS_OK == g_last_status) g_last_status = IMGW_STATUS_ERR_UNKNOW_FORMAT;
    return NULL;
}

IMGW_API void imgw_reader_free(imgw_reader_t* rd) {
    // 和 unref 的区别是不看引用计数，reader 一定会被销毁
    if (!rd) return;
    if (rd->be) {
        rd->be->notify(rd->be);
        rd->be = NULL;
    }
    imgw_reader_free_core(rd);
}

IMGW_API void imgw_reader_unref(imgw_reader_t* rd) {
    if (!rd) return;
    if (1 < imgw_atomic_decrease(&rd->ref)) return;
    imgw_reader_free(rd);
}

IMGW_API imgw_reader_t* imgw_reader_ref(imgw_reader_t* rd) {
    imgw_return_val_if_fail_status(rd, IMGW_STATUS_ERR_BAD_ARGUMENT, NULL);
    imgw_atomic_increase(&rd->ref);
    return rd;
}

IMGW_API uint8_t* imgw_reader_read_frame(imgw_reader_t* rd, uint32_t idx, imgw_frame_args_t* args) {
    imgw_return_val_if_fail_status(rd && rd->be, IMGW_STATUS_ERR_BAD_ARGUMENT, NULL);
    // 后端交出来的是一份拷贝，调用者要用 imgw_free 释放它
    const uint8_t* pixels = rd->be->read_frame(rd->be, idx, args);
    if (!pixels) {
        if (IMGW_STATUS_OK == g_last_status) g_last_status = IMGW_STATUS_ERR_OPERATION_FAILED;
        return NULL;
    }
    return (uint8_t*)pixels;
}

IMGW_API bool imgw_reader_query_info(imgw_reader_t* rd, imgw_reader_info_t* out) {
    imgw_return_val_if_fail_status(rd && rd->be && out, IMGW_STATUS_ERR_BAD_ARGUMENT, false);
    imgw_pixel_info_t info;
    memset(&info, 0, sizeof(info));
    if (!rd->be->query(rd->be, &info)) {
        g_last_status = IMGW_STATUS_ERR_OPERATION_FAILED;
        return false;
    }
    out->codec = rd->be->codec;
    out->color = info.format;
    out->width = info.width;
    out->height = info.height;
    out->frames = rd->be->frames ? rd->be->frames : 1u;
    out->duration = rd->be->duration;
    return true;
}

IMGW_API uint8_t* imgw_reader_unref_to_blob(imgw_reader_t* rd, uint32_t* size) {
    imgw_return_val_if_fail_status(rd, IMGW_STATUS_ERR_BAD_ARGUMENT, NULL);
    if (1 < imgw_atomic_decrease(&rd->ref)) {
        // 还有别人在用这个 reader，给一份拷贝
        imgw_frame_args_t args = {};
        const uint8_t* pixels = rd->be ? rd->be->read_frame(rd->be, 0, &args) : NULL;
        if (!pixels || !args.size) {
            g_last_status = IMGW_STATUS_ERR_OPERATION_FAILED;
            return NULL;
        }
        uint8_t* copy = (uint8_t*)imgw_return_val_if_malloc_fail(args.size, NULL);
        if (!copy) return NULL;
        memcpy(copy, pixels, args.size);
        if (size) *size = args.size;
        return copy;
    }
    uint8_t* blob = NULL;
    if (rd->be) {
        // steal 会把像素拿走，同时销毁后端
        if (rd->be->steal) blob = rd->be->steal(rd->be, size);
        rd->be = NULL;
    }
    imgw_reader_free_core(rd);
    if (!blob && IMGW_STATUS_OK == g_last_status) g_last_status = IMGW_STATUS_ERR_OPERATION_FAILED;
    return blob;
}

IMGW_API imgw_reader_t* imgw_reader_new_jxlw(const imgw_vfs_source_t* src, void* usd) {
    return imgw_reader_new_with(src, usd, imgw_reader_init_jxlw);
}

IMGW_API imgw_reader_t* imgw_reader_new_png(const imgw_vfs_source_t* src, void* usd) {
    return imgw_reader_new_with(src, usd, imgw_reader_init_png);
}

IMGW_API imgw_reader_t* imgw_reader_new_qoi(const imgw_vfs_source_t* src, void* usd) {
    return imgw_reader_new_with(src, usd, imgw_reader_init_qoi);
}

IMGW_API imgw_reader_t* imgw_reader_new_webp(const imgw_vfs_source_t* src, void* usd) {
    return imgw_reader_new_with(src, usd, imgw_reader_init_webp);
}

IMGW_API imgw_reader_t* imgw_reader_new(const imgw_vfs_source_t* src, void* usd) {
    imgw_return_val_if_fail_status(src && src->read, IMGW_STATUS_ERR_BAD_ARGUMENT, NULL);
    const pfn_imgw_readerb backends[] = {
        imgw_reader_init_jxlw,
        imgw_reader_init_png,
        imgw_reader_init_qoi,
        imgw_reader_init_webp,
        // 兜底的后端，它认识很多格式，但是没有专属的后端
        imgw_reader_init_stb,
    };
    imgw_reader_t* rd = imgw_reader_new_core(src, usd);
    if (!rd) return NULL;
    // 记下第一个具体的错误，后面的后端不覆盖它
    imgw_status_e err = IMGW_STATUS_OK;
    for (uint32_t i = 0; i < imgw_array_len(backends); i++) {
        g_last_status = IMGW_STATUS_OK;
        if (backends[i](rd))
            return rd;
        if (IMGW_STATUS_OK == err && IMGW_STATUS_OK != g_last_status)
            err = g_last_status;
    }
    imgw_reader_free_core(rd);
    // 没有一个后端认识这个格式
    g_last_status = (IMGW_STATUS_OK == err) ? IMGW_STATUS_ERR_UNKNOW_FORMAT : err;
    return NULL;
}

IMGW_API imgw_reader_t* imgw_reader_new_from_file(const char* path) {
    imgw_return_val_if_fail_status(path, IMGW_STATUS_ERR_BAD_ARGUMENT, NULL);
    imgw_file_source_t src = {};
    if (imgw_file_source_init(&src, path, E_FILE_SOURCE_READ)) {
        imgw_reader_t* rd = imgw_reader_new(&src.core, &src);
        imgw_file_source_destroy(&src);
        return rd;
    }
    return NULL;
}

IMGW_API imgw_reader_t* imgw_reader_new_from_memory(const uint8_t* buff, uint32_t size) {
    imgw_return_val_if_fail_status(buff && size, IMGW_STATUS_ERR_BAD_ARGUMENT, NULL);
    imgw_mem_source_t src = {};
    if (imgw_mem_source_init(&src, buff, size)) {
        imgw_reader_t* rd = imgw_reader_new(&src.core, &src);
        imgw_mem_source_destroy(&src);
        return rd;
    }
    return NULL;
}

// 旧的名字，保留是为了兼容之前的代码
IMGW_API imgw_reader_t* imgw_reader_new_from_path(const char* path) {
    return imgw_reader_new_from_file(path);
}

IMGW_API imgw_reader_t* imgw_reader_new_from_blob(const uint8_t* buff, uint32_t size) {
    return imgw_reader_new_from_memory(buff, size);
}

#pragma endregion // reader
#pragma region // writer

typedef struct _imgw_writer {
    imgw_writer_backend_t* be;
    imgw_writer_args_t args;
    uint8_t* dst;
    uint32_t size;
    atomic_uint_fast32_t ref;
} imgw_writer_t;

IMGW_API void imgw_writer_free(imgw_writer_t* wr) {
    // 和 unref 的区别是不看引用计数，writer 一定会被销毁
    if (!wr) return;
    if (wr->be) {
        wr->be->notify(wr->be);
        wr->be = NULL;
    }
    imgw_free(wr->dst);
    imgw_free(wr);
}

IMGW_API imgw_writer_t* imgw_writer_new(const imgw_writer_args_t* args) {
    imgw_return_val_if_fail_status(args && IMGW_CODEC_FORMAT_UNKNOW != args->codec && IMGW_CODEC_FORMAT_CNT != args->codec, IMGW_STATUS_ERR_BAD_ARGUMENT, NULL);
    imgw_writer_backend_t* be = NULL;
    switch (args->codec) {
    case IMGW_CODEC_FORMAT_JPEG:
    case IMGW_CODEC_FORMAT_JXL: be = imgw_writer_backend_jxlw_new(args); break;
    case IMGW_CODEC_FORMAT_PNG: be = imgw_writer_backend_png_new(args); break;
    case IMGW_CODEC_FORMAT_QOI: be = imgw_writer_backend_qoi_new(args); break;
    case IMGW_CODEC_FORMAT_WEBP: be = imgw_writer_backend_webp_new(args); break;
    case IMGW_CODEC_FORMAT_BMP:
    case IMGW_CODEC_FORMAT_TGA: be = imgw_writer_backend_stb_new(args); break;
    default: break;
    }
    if (!be) {
        g_last_status = IMGW_STATUS_ERR_UNSUPPORTED;
        return NULL;
    }
    imgw_writer_t* wr = (imgw_writer_t*)imgw_return_val_if_malloc_fail(sizeof(imgw_writer_t), NULL);
    if (!wr) {
        be->notify(be);
        return NULL;
    }
    memset(wr, 0, sizeof(imgw_writer_t));
    atomic_init(&wr->ref, 1);
    wr->be = be;
    wr->args = *args;
    return wr;
}

IMGW_API imgw_writer_t* imgw_writer_ref(imgw_writer_t* wr) {
    imgw_return_val_if_fail_status(wr, IMGW_STATUS_ERR_BAD_ARGUMENT, NULL);
    imgw_atomic_increase(&wr->ref);
    return wr;
}

IMGW_API imgw_status_e imgw_writer_add_frame(imgw_writer_t* wr, imgw_frame_args_t* args, const uint8_t* buff) {
    imgw_return_val_if_fail_status(wr && wr->be && args && buff, IMGW_STATUS_ERR_BAD_ARGUMENT, IMGW_STATUS_ERR_BAD_ARGUMENT);
    // 像素的通道数由 writer args 的 format 决定，ch 是可选的，填了就要对得上
    const uint32_t channels = 1u + (uint32_t)wr->args.format;
    if (!args->width || !args->height || !channels || 4 < channels) {
        g_last_status = IMGW_STATUS_ERR_BAD_ARGUMENT;
        return g_last_status;
    }
    if (args->ch && args->ch != channels) {
        g_last_status = IMGW_STATUS_ERR_BAD_ARGUMENT;
        return g_last_status;
    }
    const uint64_t need = (uint64_t)args->width * (uint64_t)args->height * (uint64_t)channels;
    if (UINT32_MAX < need || args->size < need) {
        g_last_status = IMGW_STATUS_ERR_BAD_ARGUMENT;
        return g_last_status;
    }
    g_last_status = wr->be->write(wr->be, args, buff);
    return g_last_status;
}

/**
 * Encode the collected frames, write them to `src` and release the writer.
 */
IMGW_API imgw_status_e imgw_writer_unref(imgw_writer_t* wr, imgw_vfs_source_t* src, void* usd) {
    imgw_return_val_if_fail_status(wr, IMGW_STATUS_ERR_BAD_ARGUMENT, IMGW_STATUS_ERR_BAD_ARGUMENT);
    if (src && src->write) {
        if (!wr->dst) {
            // 只有第一次调用才真的编码，后面的调用复用结果
            wr->dst = wr->be->finish(wr->be, &wr->size);
            if (!wr->dst) {
                g_last_status = IMGW_STATUS_ERR_ENCODE_FAILED;
                goto done;
            }
        }
        if (src->open && !src->open(usd)) {
            g_last_status = IMGW_STATUS_ERR_OPERATION_FAILED;
            goto done;
        }
        // 注意：用户数据是 usd，不是 src 自己
        const int wrote = src->write(wr->dst, wr->size, usd);
        if (wrote != (int)wr->size)
            g_last_status = IMGW_STATUS_ERR_IO;
        else
            g_last_status = IMGW_STATUS_OK;
        if (src->close) src->close(usd);
    }
    else {
        // 没有目标的时候只释放 writer，不做编码
        g_last_status = IMGW_STATUS_OK;
    }
done:
    if (1 >= imgw_atomic_decrease(&wr->ref)) {
        imgw_writer_free(wr);
    }
    return g_last_status;
}

IMGW_API imgw_status_e imgw_writer_unref_to_file(imgw_writer_t* wr, const char* path) {
    imgw_return_val_if_fail_status(wr && path, IMGW_STATUS_ERR_BAD_ARGUMENT, IMGW_STATUS_ERR_BAD_ARGUMENT);
    imgw_file_source_t src = {};
    if (imgw_file_source_init(&src, path, E_FILE_SOURCE_WRITE)) {
        const imgw_status_e st = imgw_writer_unref(wr, &src.core, &src);
        imgw_file_source_destroy(&src);
        return st;
    }
    g_last_status = IMGW_STATUS_ERR_IO;
    return g_last_status;
}

IMGW_API uint8_t* imgw_writer_unref_to_bytes(imgw_writer_t* wr, uint32_t* size) {
    if (size) *size = 0;
    imgw_return_val_if_fail_status(wr, IMGW_STATUS_ERR_BAD_ARGUMENT, NULL);
    imgw_mem_source_t src = {};
    if (!imgw_mem_source_init(&src, NULL, 0)) {
        g_last_status = IMGW_STATUS_ERR_OUT_OF_MEMORY;
        return NULL;
    }
    const imgw_status_e st = imgw_writer_unref(wr, &src.core, &src);
    // 缓冲区的所有权交给调用方，这里不能释放
    uint8_t* buff = src.buff;
    // size 是对齐之后的容量，pos 才是写进去的长度
    const uint32_t len = src.pos;
    src.buff = NULL;
    src.size = 0;
    imgw_mem_source_destroy(&src);

    if (IMGW_STATUS_OK != st || !buff || !len) {
        imgw_free(buff);
        if (IMGW_STATUS_OK == st) g_last_status = IMGW_STATUS_ERR_ENCODE_FAILED;
        return NULL;
    }
    if (size) *size = len;
    return buff;
}

#pragma endregion // writer
