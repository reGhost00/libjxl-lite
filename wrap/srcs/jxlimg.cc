/*
 * jxlw - dispatch layer.
 *
 * Responsibilities:
 *   - the default allocator and the allocator bridge
 *   - the file / memory VFS
 *   - format probing (JPEG vs JXL)
 *   - lifetime management of the readers / writers
 *
 * The dispatch layer never touches the pixels itself, it only routes to the
 * backends and normalizes the error codes.
 */

#include <atomic>
#include <cstdarg>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include <jxl/decode.h>

#include "cter.h"
#include "inner.h"
#include "jxlw.h"

#pragma region misc
#pragma region misc_alloc
typedef enum _jxlw_allocator_state : uint32_t {
    E_JXLW_ALLOC_STATE_NONE,
    E_JXLW_ALLOC_STATE_PADDING,
    E_JXLW_ALLOC_STATE_DONE
} jxlw_allocator_state_e;

static std::atomic<jxlw_allocator_state_e> def_alloc_state = E_JXLW_ALLOC_STATE_NONE;
#if defined(JXLW_BUILD_WITH_HOARD)
#include "slim/alloc.h"
#define misc_malloc hoard_malloc
#define misc_realloc hoard_realloc
#define misc_free hoard_free
#elif defined(JXLW_BUILD_WITH_RPMALLOC)
#include "alloc/rpmalloc.h"
#define misc_malloc rpmalloc
#define misc_realloc rprealloc
#define misc_free rpfree
#else // no memory pool
#define misc_malloc std::malloc
#define misc_realloc std::realloc
#define misc_free std::free
#endif
#ifdef JXLW_DEBUG
#include <map>
#include <mutex>

static void* jxlw_default_malloc_wrap(size_t size);
static void* jxlw_default_realloc_wrap(void* ptr, size_t size);
static void jxlw_default_free(void* ptr);
static void* jxlw_tracker_track_with_init(void* p, size_t size);
static decltype(&jxlw_tracker_track_with_init) jxlw_alloc_track = jxlw_tracker_track_with_init;

static jxlw_allocator_t def_allocator = {
    .malloc = jxlw_default_malloc_wrap,
    .realloc = jxlw_default_realloc_wrap,
    .free = jxlw_default_free,
};

static std::map<void*, uint64_t> def_tracker_table;
static std::recursive_mutex def_tracker_mtx;

static void jxlw_tracker_track_leak() {
    uint32_t cnt = def_tracker_table.size();
    if (cnt) {
        uint64_t total = 0;
        for (auto& it : def_tracker_table) {
            total += it.second;
            std::printf("[jxlw] Memory leak: %p %zu bytes\n", it.first, it.second);
            jxlw_free(it.first);
        }
        std::printf("[jxlw] Memory leak: %u blocks %zu bytes\n", (uint32_t)def_tracker_table.size(), total);
    }
}

static void* jxlw_tracker_track(void* p, size_t size) {
    std::lock_guard<std::recursive_mutex> lock(def_tracker_mtx);
    def_tracker_table[p] = size;
    return p;
}

static void* jxlw_tracker_track_with_init(void* p, size_t size)
{
    std::lock_guard<std::recursive_mutex> lock(def_tracker_mtx);
    std::atexit(jxlw_tracker_track_leak);
    jxlw_alloc_track = jxlw_tracker_track;
    return jxlw_tracker_track(p, size);
}

static void* jxlw_default_malloc(size_t size) {
    return jxlw_alloc_track(misc_malloc(size), size);
}

static void* jxlw_default_realloc(void* ptr, size_t size) {
    if (!ptr) return jxlw_alloc_track(misc_malloc(size), size);
    std::lock_guard<std::recursive_mutex> lock(def_tracker_mtx);
    auto it = def_tracker_table.find(ptr);
    if (it != def_tracker_table.end())
        def_tracker_table.erase(it);
    return jxlw_alloc_track(misc_realloc(ptr, size), size);
}

static void jxlw_default_free(void* ptr) {
    if (!ptr) return;
    std::lock_guard<std::recursive_mutex> lock(def_tracker_mtx);
    auto it = def_tracker_table.find(ptr);
    if (it != def_tracker_table.end()) {
        misc_free(it->first);
        def_tracker_table.erase(it);
    }
}

static bool jxlw_allocator_set_status() {
    jxlw_allocator_state_e exp = E_JXLW_ALLOC_STATE_NONE;
    if (def_alloc_state.compare_exchange_strong(exp, E_JXLW_ALLOC_STATE_PADDING, std::memory_order_acquire, std::memory_order_relaxed)) [[likely]] {
        def_allocator.malloc = jxlw_default_malloc;
        def_allocator.realloc = jxlw_default_realloc;
        return true;
    }
    return false;
}

static void* jxlw_default_malloc_wrap(size_t size) {
    if (jxlw_allocator_set_status()) [[likely]] {
        void* ptr = jxlw_default_malloc(size);
        def_alloc_state.store(E_JXLW_ALLOC_STATE_DONE, std::memory_order_relaxed);
        return ptr;
    }
    throw std::bad_alloc();
}

static void* jxlw_default_realloc_wrap(void* ptr, size_t size) {
    if (jxlw_allocator_set_status()) [[likely]] {
        ptr = jxlw_default_realloc(ptr, size);
        def_alloc_state.store(E_JXLW_ALLOC_STATE_DONE, std::memory_order_relaxed);
        return ptr;
    }
    throw std::bad_alloc();
}

#else   //  JXLW_DEBUG

static void* jxlw_default_malloc(size_t size);
static void* jxlw_default_realloc(void* ptr, size_t size);

static jxlw_allocator_t def_allocator = {
    .malloc = jxlw_default_malloc,
    .realloc = jxlw_default_realloc,
    .free = misc_free,
};

static bool jxlw_allocator_set_status() {
    jxlw_allocator_state_e exp = E_JXLW_ALLOC_STATE_NONE;
    if (def_alloc_state.compare_exchange_strong(exp, E_JXLW_ALLOC_STATE_PADDING, std::memory_order_acquire, std::memory_order_relaxed)) [[likely]] {
        def_allocator.malloc = misc_malloc;
        def_allocator.realloc = misc_realloc;
        return true;
    }
    return false;
}

static void* jxlw_default_malloc(size_t size) {
    if (jxlw_allocator_set_status()) [[likely]] {
        def_alloc_state.store(E_JXLW_ALLOC_STATE_DONE, std::memory_order_relaxed);
        return misc_malloc(size);
    }
    throw std::bad_alloc();
}

static void* jxlw_default_realloc(void* ptr, size_t size) {
    if (jxlw_allocator_set_status()) [[likely]] {
        def_alloc_state.store(E_JXLW_ALLOC_STATE_DONE, std::memory_order_relaxed);
        return misc_realloc(ptr, size);
    }
    throw std::bad_alloc();
}
#endif
JXLW_API bool jxlw_misc_set_allocator(const jxlw_allocator_t* alloc) {
    jxlw_return_val_if_fail(alloc && alloc->malloc && alloc->realloc && alloc->free, false);
    jxlw_allocator_state_e exp = E_JXLW_ALLOC_STATE_NONE;
    if (def_alloc_state.compare_exchange_strong(exp, E_JXLW_ALLOC_STATE_DONE, std::memory_order_acquire, std::memory_order_relaxed)) [[likely]] {
        std::memcpy(&def_allocator, alloc, sizeof(jxlw_allocator_t));
        c_set_allocator((const c_allocator_t*)&def_allocator);
        return true;
    }
    return false;
}

JXLW_API void* jxlw_malloc(size_t size) {
    if (!size) [[unlikely]] return nullptr;
    return def_allocator.malloc(size);
}

JXLW_API void* jxlw_realloc(void* ptr, size_t size) {
    if (!size) [[unlikely]] return nullptr;
    return def_allocator.realloc(ptr, size);
}

JXLW_API void jxlw_free(void* ptr) {
    if (ptr) def_allocator.free(ptr);
}
#pragma endregion // misc_alloc
#pragma region misc_log
#undef jxlw_return_val_if_malloc_fail
#undef jxlw_return_val_if_realloc_fail
#undef jxlw_return_val_if_malloc_type_fail
static thread_local jxlw_status_e def_last_status = JXLW_STATUS_OK;

#define jxlw_return_val_if_malloc_fail(size, val) ({\
    void* ret = jxlw_malloc(size);\
    if (!ret) [[unlikely]] {\
        def_last_status = JXLW_STATUS_ERR_OUT_OF_MEMORY;\
        return val;}\
    ret;})
#define jxlw_return_val_if_realloc_fail(ptr, size, val) ({\
    void* next = jxlw_realloc(ptr, size);\
    if (!next) [[unlikely]] {\
        def_last_status = JXLW_STATUS_ERR_OUT_OF_MEMORY;\
        return val;}\
    next;})
// 和上面一样，但是按类型分配，返回的就是 type*
#define jxlw_return_val_if_malloc_type_fail(type) ({\
    type* ret = (type*)jxlw_malloc(sizeof(type));\
    if (!ret) [[unlikely]] {\
        def_last_status = JXLW_STATUS_ERR_OUT_OF_MEMORY;\
        return nullptr;}\
    ret;})

static void jxlw_log_default_handler(jxlw_log_level_e level, const char* buffer, void* usd)
{
    if (JXLW_LOG_LEVEL_CRITICAL == level) {
        printf("\x1b[1;41m%s\x1b[0;49m", buffer);
        std::abort();
    }
    if (JXLW_LOG_LEVEL_ERROR == level) {
        printf("\x1b[91;49m%s\x1b[0m", buffer);
        return;
    }
    if (JXLW_LOG_LEVEL_WARNING == level) {
        printf("\x1b[93;49m%s\x1b[0m", buffer);
        return;
    }
    if (JXLW_LOG_LEVEL_INFO == level) {
        printf("\x1b[96;49m%s\x1b[0m", buffer);
        return;
    }
    puts(buffer);
}

static pfn_jxlw_log_handler jxlw_logger = jxlw_log_default_handler;
static void* jxlw_logger_usd = NULL;

void jxlw_log(jxlw_log_level_e level, const char* format, ...)
{
    static char buff[3131];
    va_list args;
    va_start(args, format);

    memset(buff, 0, sizeof(buff));
    vsnprintf(buff, sizeof(buff) - 1, format, args);
    if (!jxlw_logger) [[unlikely]] jxlw_logger = jxlw_log_default_handler;
    jxlw_logger(level, buff, jxlw_logger_usd);
    va_end(args);
}

void jxlw_set_last_error(jxlw_status_e status) {
    def_last_status = status;
}

JXLW_API jxlw_status_e jxlw_get_last_error() {
    jxlw_status_e st = def_last_status;
    def_last_status = JXLW_STATUS_OK;
    return st;
}

/** A short human readable name of a status code, never NULL. */
JXLW_API const char* jxlw_get_status_string(jxlw_status_e status) {
    switch (status) {
    case JXLW_STATUS_OK: return "ok";
    case JXLW_STATUS_ERR_BAD_ARGUMENT: return "bad argument";
    case JXLW_STATUS_ERR_DECODE_FAILED: return "decode failed";
    case JXLW_STATUS_ERR_ENCODE_FAILED: return "encode failed";
    case JXLW_STATUS_ERR_IO: return "io error";
    case JXLW_STATUS_ERR_OPERATION_FAILED: return "operation failed";
    case JXLW_STATUS_ERR_OUT_OF_MEMORY: return "out of memory";
    case JXLW_STATUS_ERR_OUT_OF_RANGE: return "out of range";
    case JXLW_STATUS_ERR_UNAVAILABLE: return "operation unavailable";
    case JXLW_STATUS_ERR_UNKNOW_FORMAT: return "unknown format";
    case JXLW_STATUS_ERR_UNSUPPORTED: return "operation unsupported";
    // case JXLW_STATUS_ERR_INTERNAL: return "internal error";
    default: break;
    }
    return "unknown error";
}

JXLW_API void jxlw_set_log_handler(pfn_jxlw_log_handler handler, void* usd) {
    jxlw_logger = handler ? handler : jxlw_log_default_handler;
    jxlw_logger_usd = usd;
}

#pragma endregion // misc_log
#pragma region misc_frame

void jxlw_frame_free(jxlw_frame_t* frame) {
    jxlw_free(frame->pixel);
    jxlw_free(frame);
}

void jxlw_frame_unref(jxlw_frame_t* frame) {
    if (!frame || 1 < std::atomic_fetch_sub_explicit(&frame->ref, 1, std::memory_order_release)) return;
    jxlw_frame_free(frame);
}

jxlw_frame_t* jxlw_frame_ref(jxlw_frame_t* frame) {
    std::atomic_fetch_add_explicit(&frame->ref, 1, std::memory_order_relaxed);
    return frame;
}

jxlw_frame_t* jxlw_frame_new_take(jxlw_color_format_e format, const jxlw_frame_args_t* args, uint8_t* buff) {
    if (!(args && args->width && args->height && buff)) [[unlikely]] return NULL;
    const uint64_t need = (uint64_t)args->width * (uint64_t)args->height * (1 + format);
    if (UINT32_MAX < need || args->size < need) [[unlikely]] return NULL;

    jxlw_frame_t* f = jxlw_return_val_if_malloc_type_fail(jxlw_frame_t);
    f->width = args->width;
    f->height = args->height;
    f->size = args->size;
    f->pixel = buff;
    f->format = format;
    std::atomic_init(&f->ref, 1);
    return f;
}

jxlw_frame_t* jxlw_frame_new(jxlw_color_format_e format, const jxlw_frame_args_t* args, const uint8_t* buff) {
    if (!(args && args->width && args->height && buff)) [[unlikely]] return NULL;
    const uint64_t need = (uint64_t)args->width * (uint64_t)args->height * (1 + format);
    if (UINT32_MAX < need || args->size < need) [[unlikely]] return NULL;

    uint8_t* pixel = (uint8_t*)jxlw_return_val_if_malloc_fail(args->size, NULL);
    std::memcpy(pixel, buff, args->size);
    return jxlw_frame_new_take(format, args, pixel);
}

uint32_t jxlw_frame_calc_bytes(jxlw_frame_t* f) {
    return f->width * f->height * (1 + f->format);
}

#pragma endregion // misc_frame
#pragma region misc_vfs
typedef enum _jxlw_file_source_mode : uint32_t {
    E_FILE_SOURCE_READ,
    E_FILE_SOURCE_WRITE,
    E_FILE_SOURCE_CNT
} jxlw_file_source_mode_e;

#ifdef _WIN32
#include <windows.h>

typedef struct _jxlw_file_source {
    jxlw_vfs_source_t core;
    HANDLE hwnd;
} jxlw_file_source_t;

static int32_t jxlw_file_source_read(uint8_t* buff, uint32_t bytes, void* usd) {
    if (!bytes) return 0;
    jxlw_file_source_t* src = (jxlw_file_source_t*)usd;
    if (buff && src && INVALID_HANDLE_VALUE != src->hwnd) {
        DWORD got = 0;
        if (ReadFile(src->hwnd, buff, (DWORD)bytes, &got, NULL))
            return (int32_t)got;
    }
    def_last_status = JXLW_STATUS_ERR_IO;
    return -1;
}

static int32_t jxlw_file_source_write(const uint8_t* buff, uint32_t bytes, void* usd) {
    if (!bytes) return 0;
    jxlw_file_source_t* src = (jxlw_file_source_t*)usd;
    if (buff && src && INVALID_HANDLE_VALUE != src->hwnd) {
        DWORD wrote = 0;
        if (WriteFile(src->hwnd, buff, (DWORD)bytes, &wrote, NULL))
            return (int32_t)wrote;
    }
    def_last_status = JXLW_STATUS_ERR_IO;
    return -1;
}

static int32_t jxlw_file_source_seek(int32_t offset, jxlw_file_seek_e whence, void* usd) {
    jxlw_file_source_t* src = (jxlw_file_source_t*)usd;
    if (src && INVALID_HANDLE_VALUE != src->hwnd) {
        LARGE_INTEGER res, target = { .QuadPart = offset };
        if (SetFilePointerEx(src->hwnd, target, &res, whence)) {
            if (res.QuadPart < 0 || INT32_MAX < res.QuadPart) [[unlikely]] {
                def_last_status = JXLW_STATUS_ERR_OUT_OF_RANGE;
                return -1;
            }
            return (int32_t)(res.QuadPart & ~0u);
        }
    }
    def_last_status = JXLW_STATUS_ERR_IO;
    return -1;
}

static int32_t jxlw_file_source_tell(void* usd) {
    jxlw_file_source_t* src = (jxlw_file_source_t*)usd;
    if (src && INVALID_HANDLE_VALUE != src->hwnd) {
        LARGE_INTEGER pos1, pos2 = {};
        if (SetFilePointerEx(src->hwnd, pos2, &pos1, FILE_CURRENT)) [[likely]] {
            if (pos1.QuadPart < 0 || INT32_MAX < pos1.QuadPart) [[unlikely]] {
                def_last_status = JXLW_STATUS_ERR_OUT_OF_RANGE;
                return -1;
            }
            return (int32_t)(pos1.QuadPart & ~0u);
        }
    }
    def_last_status = JXLW_STATUS_ERR_IO;
    return -1;
}

static int32_t jxlw_file_source_query(void* usd) {
    jxlw_file_source_t* src = (jxlw_file_source_t*)usd;
    if (src && INVALID_HANDLE_VALUE != src->hwnd) [[likely]] {
        LARGE_INTEGER sz;
        if (GetFileSizeEx((HANDLE)src->hwnd, &sz)) [[likely]] {
            if (sz.QuadPart < 0 || INT32_MAX < sz.QuadPart) [[unlikely]] {
                def_last_status = JXLW_STATUS_ERR_OUT_OF_RANGE;
                return -1;
            }
            return (int32_t)(sz.QuadPart & ~0u);
        }
    }
    def_last_status = JXLW_STATUS_ERR_IO;
    return -1;
}

static void jxlw_file_source_destroy(jxlw_file_source_t* src) {
    if (src && INVALID_HANDLE_VALUE != src->hwnd) [[likely]] {
        CloseHandle(src->hwnd);
        src->hwnd = INVALID_HANDLE_VALUE;
    }
}

// 关闭文件句柄，结构体本身由调用者管理（它可能是栈上的变量）
static void jxlw_file_source_close(void* usd) {
    jxlw_file_source_t* src = (jxlw_file_source_t*)usd;
    jxlw_file_source_destroy(src);
}

static bool jxlw_file_source_init(jxlw_file_source_t* src, const char* path, jxlw_file_source_mode_e mode) {
    int wl;
    if (src && path) [[likely]] {
        wl = MultiByteToWideChar(CP_UTF8, 0, path, -1, NULL, 0);
        if (wl > 0) [[likely]] goto step2;
        def_last_status = JXLW_STATUS_ERR_UNDEFINED;
    }
    else
        def_last_status = JXLW_STATUS_ERR_BAD_ARGUMENT;
    return false;
step2:

    wchar_t* wp = (wchar_t*)jxlw_return_val_if_malloc_fail(wl * sizeof(wchar_t), false);
    MultiByteToWideChar(CP_UTF8, 0, path, -1, wp, wl);

    DWORD access = GENERIC_READ;
    DWORD flag = OPEN_EXISTING;
    DWORD share = FILE_SHARE_READ;
    if (E_FILE_SOURCE_READ != mode) {
        access = GENERIC_WRITE;
        flag = CREATE_ALWAYS;
        share = 0;// FILE_SHARE_READ | FILE_SHARE_WRITE;
    }
    HANDLE hwnd = CreateFileW(wp, access, share, NULL, flag, 0, NULL);
    jxlw_free(wp);
    if (INVALID_HANDLE_VALUE != hwnd) [[likely]] {
        static const jxlw_vfs_source_t defs = {
            .read = jxlw_file_source_read,
            .write = jxlw_file_source_write,
            .seek = jxlw_file_source_seek,
            .tell = jxlw_file_source_tell,
            .query = jxlw_file_source_query,
            .close = jxlw_file_source_close,
        };
        std::memcpy(src, &defs, sizeof(jxlw_vfs_source_t));
        src->hwnd = hwnd;
        return true;
    }
    def_last_status = JXLW_STATUS_ERR_IO;
    return false;
}

#else   //  _WIN32
#include <fcntl.h>
#include <unistd.h>

typedef struct _jxlw_file_source {
    jxlw_vfs_source_t core;
    int fd;
} jxlw_file_source_t;

static int32_t jxlw_file_source_read(uint8_t* buff, uint32_t bytes, void* usd) {
    if (!bytes) return 0;
    jxlw_file_source_t* src = (jxlw_file_source_t*)usd;
    if (src && 0 <= src->fd) [[likely]]
        return (int32_t)read(src->fd, buff, (size_t)bytes);
    def_last_status = JXLW_STATUS_ERR_IO;
    return -1;
}

static int32_t jxlw_file_source_write(const uint8_t* buff, uint32_t bytes, void* usd) {
    if (!bytes) return 0;
    jxlw_file_source_t* src = (jxlw_file_source_t*)usd;
    if (src && 0 <= src->fd) [[likely]]
        return (int32_t)write(src->fd, buff, (size_t)bytes);
    def_last_status = JXLW_STATUS_ERR_IO;
    return -1;
}

static int32_t jxlw_file_source_seek(int32_t offset, jxlw_file_seek_e whence, void* usd) {
    jxlw_file_source_t* src = (jxlw_file_source_t*)usd;
    if (src && 0 <= src->fd) [[likely]]
        return (int32_t)lseek(src->fd, (off_t)offset, whence);
    def_last_status = JXLW_STATUS_ERR_IO;
    return -1;
}

static int32_t jxlw_file_source_tell(void* usd) {
    jxlw_file_source_t* src = (jxlw_file_source_t*)usd;
    if (src && 0 <= src->fd) [[likely]]
        return (int32_t)lseek(src->fd, 0, SEEK_CUR);
    def_last_status = JXLW_STATUS_ERR_IO;
    return -1;
}

static int32_t jxlw_file_source_query(void* usd) {
    jxlw_file_source_t* src = (jxlw_file_source_t*)usd;
    if (src && 0 <= src->fd) [[likely]] {
        off_t cur = lseek(src->fd, 0, SEEK_CUR);
        if (0 <= cur) [[likely]] {
            off_t end = lseek(src->fd, 0, SEEK_END);
            lseek(src->fd, cur, SEEK_SET);
            return (int32_t)end;
        }
    }
    def_last_status = JXLW_STATUS_ERR_IO;
    return -1;
}

static void jxlw_file_source_destroy(jxlw_file_source_t* src) {
    if (src && 0 <= src->fd) [[likely]]  {
        close(src->fd);
        src->fd = -1;
    }
}

// 关闭文件句柄，结构体本身由调用者管理（它可能是栈上的变量）
static void jxlw_file_source_close(void* usd) {
    jxlw_file_source_t* src = (jxlw_file_source_t*)usd;
    jxlw_file_source_destroy(src);
}

static bool jxlw_file_source_init(jxlw_file_source_t* src, const char* path, jxlw_file_source_mode_e mode) {
    if (src && path) {
        if (E_FILE_SOURCE_READ != mode)
            src->fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0666);
        else
            src->fd = open(path, O_RDONLY);
        if (0 <= src->fd)
            goto step2;
        def_last_status = JXLW_STATUS_ERR_IO;
    }
    else
        def_last_status = JXLW_STATUS_ERR_BAD_ARGUMENT;
    return false;
step2:
    static const jxlw_vfs_source_t defs = {
        .read = jxlw_file_source_read,
        .write = jxlw_file_source_write,
        .seek = jxlw_file_source_seek,
        .tell = jxlw_file_source_tell,
        .query = jxlw_file_source_query,
        .close = jxlw_file_source_close,
    };
    std::memcpy(src, &defs, sizeof(jxlw_vfs_source_t));
    return true;
}

#endif  //  _WIN32
typedef struct _jxlw_mem_source {
    jxlw_vfs_source_t core;
    uint8_t* buff;
    uint32_t size, pos;
} jxlw_mem_source_t;

static int32_t jxlw_mem_source_read(uint8_t* buff, uint32_t bytes, void* usd) {
    if (!bytes) return 0;
    jxlw_mem_source_t* src = (jxlw_mem_source_t*)usd;
    if (buff && src) {
        if (bytes > src->size - src->pos)
            bytes = src->size - src->pos;
        std::memcpy(buff, src->buff + src->pos, bytes);
        src->pos += bytes;
        return (int32_t)bytes;
    }
    return -1;
}

static int32_t jxlw_mem_source_write(const uint8_t* buff, uint32_t bytes, void* usd) {
    if (!bytes) return 0;
    jxlw_mem_source_t* src = (jxlw_mem_source_t*)usd;
    if (buff && src) [[likely]] {
        if (bytes > UINT32_MAX - src->pos) [[unlikely]] {
            def_last_status = JXLW_STATUS_ERR_OUT_OF_RANGE;
            return -1;
        }
        uint32_t need = src->pos + bytes;
        if (need > src->size && UINT32_MAX - 15 > need) [[likely]] {
            need = jxlw_calc_align_size(need);
            uint8_t* grown = (uint8_t*)jxlw_return_val_if_realloc_fail(src->buff, need, -1);
            src->buff = grown;
            src->size = need;
        }
        std::memcpy(src->buff + src->pos, buff, bytes);
        src->pos += bytes;
        return (int32_t)bytes;
    }
    def_last_status = JXLW_STATUS_ERR_BAD_ARGUMENT;
    return -1;
}

static int32_t jxlw_mem_source_seek(int32_t offset, jxlw_file_seek_e whence, void* usd) {
    jxlw_mem_source_t* src = (jxlw_mem_source_t*)usd;
    if (src && src->buff) [[likely]] {
        if (JXLW_FILE_SEEK_SET == whence) {
            if (0 <= offset && offset <= (int32_t)src->size) [[likely]] {
                src->pos = (uint32_t)offset;
                return offset;
            }
        }
        else if (JXLW_FILE_SEEK_CUR == whence) {
            int32_t next = (int32_t)src->pos + offset;
            if (0 <= next && next <= (int32_t)src->size) [[likely]] {
                src->pos = (uint32_t)next;
                return next;
            }
        }
        else if (JXLW_FILE_SEEK_END == whence) {
            int32_t next = (int32_t)src->size + offset;
            if (0 <= next && next <= (int32_t)src->size) [[likely]] {
                src->pos = (uint32_t)next;
                return next;
            }
        }
    }
    def_last_status = JXLW_STATUS_ERR_BAD_ARGUMENT;
    return -1;
}

static int32_t jxlw_mem_source_tell(void* usd) {
    jxlw_mem_source_t* src = (jxlw_mem_source_t*)usd;
    if (src && src->buff) [[likely]]
        return (int32_t)src->pos;
    def_last_status = JXLW_STATUS_ERR_BAD_ARGUMENT;
    return -1;
}

static int32_t jxlw_mem_source_query(void* usd) {
    jxlw_mem_source_t* src = (jxlw_mem_source_t*)usd;
    if (src && src->buff) [[likely]]
        return (int32_t)src->size;
    def_last_status = JXLW_STATUS_ERR_BAD_ARGUMENT;
    return -1;
}

static void jxlw_mem_source_destroy(jxlw_mem_source_t* src) {
    if (src && src->buff) [[likely]] {
        jxlw_free(src->buff);
        memset(src, 0, sizeof(jxlw_mem_source_t));
    }
}

static bool jxlw_mem_source_init_take(jxlw_mem_source_t* src, uint8_t* buff, uint32_t size) {
    if (!src) [[unlikely]] {
        def_last_status = JXLW_STATUS_ERR_BAD_ARGUMENT;
        return false;
    }
    static const jxlw_vfs_source_t defs = {
        .read = jxlw_mem_source_read,
        .write = jxlw_mem_source_write,
        .seek = jxlw_mem_source_seek,
        .tell = jxlw_mem_source_tell,
        .query = jxlw_mem_source_query,
        // .close = jxlw_mem_source_close,
    };
    std::memcpy(src, &defs, sizeof(jxlw_vfs_source_t));
    src->buff = buff;
    src->size = size;
    src->pos = 0;
    return true;
}

static bool jxlw_mem_source_init(jxlw_mem_source_t* src, const uint8_t* buff, uint32_t size) {
    if (buff && size) {
        uint8_t* copy = (uint8_t*)jxlw_return_val_if_malloc_fail(size, false);
        std::memcpy(copy, buff, size);
        return jxlw_mem_source_init_take(src, copy, size);
    }
    return jxlw_mem_source_init_take(src, nullptr, 0);
}

struct jxlw_vfs_source_guard {
    const jxlw_vfs_source_t* src = nullptr;
    void* usd = nullptr;
    bool succ = false;
    ~jxlw_vfs_source_guard() {
        if (succ && src && src->close) src->close(usd);
    }
    jxlw_vfs_source_guard(const jxlw_vfs_source_t* src, void* usd) : src(src), usd(usd) {
        succ = !src->open || src->open(usd);
    }
    explicit operator bool() const { return succ; }
};

#pragma endregion // misc_vfs

static uint8_t* jxlw_misc_g_to_rgb_scaler(const uint8_t* src, uint32_t stride) {
    uint8_t* dst = (uint8_t*)jxlw_return_val_if_malloc_fail(jxlw_calc_align_size((size_t)stride * 3), nullptr);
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

static uint8_t* jxlw_misc_ga_to_rgb_scaler(const uint8_t* src, uint32_t stride) {
    uint8_t* dst = (uint8_t*)jxlw_return_val_if_malloc_fail(jxlw_calc_align_size((size_t)stride * 3), nullptr);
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

static uint8_t* jxlw_misc_rgba_to_rgb_scaler(const uint8_t* src, uint32_t stride) {
    uint8_t* dst = (uint8_t*)jxlw_return_val_if_malloc_fail(jxlw_calc_align_size((size_t)stride * 3), nullptr);
    const uint8_t *ps;
    uint8_t *pd;
    for (uint32_t i = 0; i < stride; i++) {
        ps = src + (size_t)i * 4;
        pd = dst + (size_t)i * 3;
        pd[0] = ps[0];
        pd[1] = ps[1];
        pd[2] = ps[2];
    }
    return dst;
}
#if defined(__x86_64__) || defined(_M_X64) || defined(__i386__) || defined(_M_IX86)
#include <immintrin.h>

// g -> rgb：16 个像素进（16 字节），48 字节出，拆成 3 个 16 字节的块
// 第 j 个输出字节就是第 j/3 个像素的灰度值
static const uint8_t def_g_to_rgb_shuf0[16] = {
    0, 0, 0, 1, 1, 1, 2, 2, 2, 3, 3, 3, 4, 4, 4, 5
};
static const uint8_t def_g_to_rgb_shuf1[16] = {
    5, 5, 6, 6, 6, 7, 7, 7, 8, 8, 8, 9, 9, 9, 10, 10
};
static const uint8_t def_g_to_rgb_shuf2[16] = {
    10, 11, 11, 11, 12, 12, 12, 13, 13, 13, 14, 14, 14, 15, 15, 15
};

// ga -> rgb：8 个像素进（16 字节），24 字节出（16 + 8），alpha 丢掉
// 像素 p 的灰度在 2*p
static const uint8_t def_ga_to_rgb_shuf0[16] = {
    0, 0, 0, 2, 2, 2, 4, 4, 4, 6, 6, 6, 8, 8, 8, 10
};
static const uint8_t def_ga_to_rgb_shuf1[16] = {
    10, 10, 12, 12, 12, 14, 14, 14, 0, 0, 0, 0, 0, 0, 0, 0
};

static const uint8_t def_rgba_to_rgb_shuf[16] = {
    0, 1, 2, 4, 5, 6, 8, 9, 10, 12, 13, 14, 0x80, 0x80, 0x80, 0x80
};
__attribute__((target("avx2")))
static uint8_t* jxlw_misc_g_to_rgb_avx2(const uint8_t* src, uint32_t stride) {
    const __m256i m0 = _mm256_broadcastsi128_si256(_mm_loadu_si128((const __m128i*)def_g_to_rgb_shuf0));
    const __m256i m1 = _mm256_broadcastsi128_si256(_mm_loadu_si128((const __m128i*)def_g_to_rgb_shuf1));
    const __m256i m2 = _mm256_broadcastsi128_si256(_mm_loadu_si128((const __m128i*)def_g_to_rgb_shuf2));
    uint8_t* dst = (uint8_t*)jxlw_return_val_if_malloc_fail(jxlw_calc_align_size((size_t)stride * 3 + 16), nullptr);
    uint32_t i = 0;
    // 一次 32 个像素，两个 lane 各处理 16 个，shuffle 表完全一样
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

__attribute__((target("avx2")))
static uint8_t* jxlw_misc_ga_to_rgb_avx2(const uint8_t* src, uint32_t stride) {
    const __m256i m0 = _mm256_broadcastsi128_si256(_mm_loadu_si128((const __m128i*)def_ga_to_rgb_shuf0));
    const __m256i m1 = _mm256_broadcastsi128_si256(_mm_loadu_si128((const __m128i*)def_ga_to_rgb_shuf1));
    uint8_t* dst = (uint8_t*)jxlw_return_val_if_malloc_fail(jxlw_calc_align_size((size_t)stride * 3 + 16), nullptr);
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

__attribute__((target("avx2")))
static uint8_t* jxlw_misc_rgba_to_rgb_avx2(const uint8_t* src, uint32_t stride) {
    const __m256i mask = _mm256_broadcastsi128_si256(
        _mm_loadu_si128((const __m128i*)def_rgba_to_rgb_shuf));
    uint8_t* dst = (uint8_t*)jxlw_return_val_if_malloc_fail(jxlw_calc_align_size((size_t)stride * 3 + 16), nullptr);
    uint32_t i = 0;
    // 一次 8 个像素：两个 lane 各 4 个像素，每个 lane 输出 12 字节有效数据
    for (; i + 8 <= stride; i += 8) {
        __m256i x = _mm256_loadu_si256((const __m256i*)(src + (size_t)i * 4));
        uint8_t* pd = dst + (size_t)i * 3;
        __m256i r = _mm256_shuffle_epi8(x, mask);
        _mm_storeu_si128((__m128i*)pd, _mm256_castsi256_si128(r));
        _mm_storeu_si128((__m128i*)(pd + 12), _mm256_extracti128_si256(r, 1));
    }
    for (; i < stride; i++) {
        const uint8_t* ps = src + (size_t)i * 4;
        uint8_t* pd = dst + (size_t)i * 3;
        pd[0] = ps[0];
        pd[1] = ps[1];
        pd[2] = ps[2];
    }
    return dst;
}

__attribute__((target("sse4.2")))
static uint8_t* jxlw_misc_g_to_rgb_sse42(const uint8_t* src, uint32_t stride) {
    const __m128i m0 = _mm_loadu_si128((const __m128i*)def_g_to_rgb_shuf0);
    const __m128i m1 = _mm_loadu_si128((const __m128i*)def_g_to_rgb_shuf1);
    const __m128i m2 = _mm_loadu_si128((const __m128i*)def_g_to_rgb_shuf2);
    uint8_t* dst = (uint8_t*)jxlw_return_val_if_malloc_fail(jxlw_calc_align_size((size_t)stride * 3 + 16), nullptr);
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

__attribute__((target("sse4.2")))
static uint8_t* jxlw_misc_ga_to_rgb_sse42(const uint8_t* src, uint32_t stride) {
    const __m128i m0 = _mm_loadu_si128((const __m128i*)def_ga_to_rgb_shuf0);
    const __m128i m1 = _mm_loadu_si128((const __m128i*)def_ga_to_rgb_shuf1);
    uint8_t* dst = (uint8_t*)jxlw_return_val_if_malloc_fail(jxlw_calc_align_size((size_t)stride * 3 + 16), nullptr);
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

__attribute__((target("sse4.2")))
static uint8_t* jxlw_misc_rgba_to_rgb_sse42(const uint8_t* src, uint32_t stride) {
    const __m128i mask = _mm_loadu_si128((const __m128i*)def_rgba_to_rgb_shuf);
    uint8_t* dst = (uint8_t*)jxlw_return_val_if_malloc_fail(jxlw_calc_align_size((size_t)stride * 3 + 16), nullptr);
    uint32_t i = 0;
    for (; i + 4 <= stride; i += 4) {
        __m128i x = _mm_loadu_si128((const __m128i*)(src + (size_t)i * 4));
        uint8_t* pd = dst + (size_t)i * 3;
        _mm_storeu_si128((__m128i*)pd, _mm_shuffle_epi8(x, mask));
    }
    for (; i < stride; i++) {
        const uint8_t* ps = src + (size_t)i * 4;
        uint8_t* pd = dst + (size_t)i * 3;
        pd[0] = ps[0];
        pd[1] = ps[1];
        pd[2] = ps[2];
    }
    return dst;
}

uint8_t* jxlw_misc_g_to_rgb(const uint8_t* src, uint32_t stride) {
    jxlw_return_val_if_fail(src && stride, nullptr);
    uint64_t size = (uint64_t)stride * 3ul;
    if (UINT32_MAX < size) {
        jxlw_warning("%s: out of range", __func__);
        return nullptr;
    }
    if (0x4000 < stride) {
        if (__builtin_cpu_supports("avx2"))
            return jxlw_misc_g_to_rgb_avx2(src, stride);
        if (__builtin_cpu_supports("sse4.2"))
            return jxlw_misc_g_to_rgb_sse42(src, stride);
    }
    return jxlw_misc_g_to_rgb_scaler(src, stride);
}

uint8_t* jxlw_misc_ga_to_rgb(const uint8_t* src, uint32_t stride) {
    jxlw_return_val_if_fail(src && stride, nullptr);
    uint64_t size = (uint64_t)stride * 3ul;
    if (UINT32_MAX < size) {
        jxlw_warning("%s: out of range", __func__);
        return nullptr;
    }
    if (0x4000 < stride) {
        if (__builtin_cpu_supports("avx2"))
            return jxlw_misc_ga_to_rgb_avx2(src, stride);
        if (__builtin_cpu_supports("sse4.2"))
            return jxlw_misc_ga_to_rgb_sse42(src, stride);
    }
    return jxlw_misc_ga_to_rgb_scaler(src, stride);
}

uint8_t* jxlw_misc_rgba_to_rgb(const uint8_t* src, uint32_t stride) {
    jxlw_return_val_if_fail(src && stride, nullptr);
    uint64_t size = (uint64_t)stride * 3ul;
    if (UINT32_MAX < size) {
        jxlw_warning("%s: out of range", __func__);
        return nullptr;
    }
    if (0x4000 < stride) {
        if (__builtin_cpu_supports("avx2"))
            return jxlw_misc_rgba_to_rgb_avx2(src, stride);
        if (__builtin_cpu_supports("sse4.2"))
            return jxlw_misc_rgba_to_rgb_sse42(src, stride);
    }
#else   // x86
uint8_t* jxlw_misc_g_to_rgb(const uint8_t* src, uint32_t stride) {
    jxlw_return_val_if_fail(src && stride, nullptr);
    uint64_t size = (uint64_t)stride * 3ul;
    if (UINT32_MAX < size) {
        jxlw_warning("%s: out of range", __func__);
        return nullptr;
    }
    return jxlw_misc_g_to_rgb_scaler(src, stride);
}

uint8_t* jxlw_misc_ga_to_rgb(const uint8_t* src, uint32_t stride) {
    jxlw_return_val_if_fail(src && stride, nullptr);
    uint64_t size = (uint64_t)stride * 3ul;
    if (UINT32_MAX < size) {
        jxlw_warning("%s: out of range", __func__);
        return nullptr;
    }
    return jxlw_misc_ga_to_rgb_scaler(src, stride);
}

uint8_t* jxlw_misc_rgba_to_rgb(const uint8_t* src, uint32_t stride) {
#endif  // x86
    return jxlw_misc_rgba_to_rgb_scaler(src, stride);
}

jxlw_codec_format_e jxlw_probe(const uint8_t* buff, uint32_t size) {
    if (buff && 2 < size && UINT32_MAX > size) {
        if (0xff == buff[0] && 0xd8 == buff[1]) return JXLW_CODEC_FORMAT_JPEG;
        JxlSignature sig = JxlSignatureCheck(buff, size);
        if (JXL_SIG_CODESTREAM == sig || JXL_SIG_CONTAINER == sig) return JXLW_CODEC_FORMAT_JXL;
    }
    return JXLW_CODEC_FORMAT_UNKNOW;
}

#pragma endregion // misc
#pragma region // reader

typedef struct _jxlw_reader {
    jxlw_reader_backend_t* be;
    jxlw_codec_format_e codec;
    std::atomic_uint_fast32_t ref;
} jxlw_reader_t;

/**
 * Read the whole stream into a new buffer.
 *
 * The buffer belongs to the caller, it has to be released with jxlw_free().
 */

static uint8_t* jxlw_reader_read_all(const jxlw_vfs_source_t* src, void* usd, uint32_t* size) {
    jxlw_return_val_if_fail(src && src->read, ({
        def_last_status = JXLW_STATUS_ERR_BAD_ARGUMENT;
        nullptr;
    }));
    // if (!(src && src->read)) [[unlikely]] {
    //     def_last_status = JXLW_STATUS_ERR_BAD_ARGUMENT;
    //     return nullptr;
    // }
    if (jxlw_vfs_source_guard guard(src, usd); guard) [[likely]] {
        if (src->seek) {
            // 可以 seek：先算出大小，然后一次读完
            int32_t len = src->seek(0, JXLW_FILE_SEEK_END, usd);
            if (0 >= len) [[unlikely]] {
                def_last_status = JXLW_STATUS_ERR_IO;
                return nullptr;
            }
            uint8_t* buff = (uint8_t*)jxlw_return_val_if_malloc_fail((size_t)len, nullptr);
            if (0 > src->seek(0, JXLW_FILE_SEEK_SET, usd)) [[unlikely]] {
                jxlw_free(buff);
                def_last_status = JXLW_STATUS_ERR_IO;
                return nullptr;
            }
            int32_t got = src->read(buff, (uint32_t)len, usd);
            if (0 < got) {
                *size = (uint32_t)got;
                return buff;
            }
            jxlw_free(buff);
            def_last_status = JXLW_STATUS_ERR_IO;
            return nullptr;
        }
        // 不能 seek：一段一段地读
        c_byte_array_t* arr = c_byte_array_sized_new(JXLW_DEF_BUFF_SIZE);
        if (!arr) [[unlikely]] {
            def_last_status = JXLW_STATUS_ERR_OUT_OF_MEMORY;
            return nullptr;
        }
        uint8_t* chunk = (uint8_t*)jxlw_return_val_if_malloc_fail(JXLW_DEF_BUFF_SIZE, nullptr);
        while (UINT32_MAX > arr->len) {
            int32_t got = src->read(chunk, JXLW_DEF_BUFF_SIZE, usd);
            if (0 >= got) break;
            c_byte_array_append(arr, chunk, (uint32_t)got);
        }
        jxlw_free(chunk);
        if (arr->len) [[likely]] {
            *size = arr->len;
            return c_byte_array_free(arr, false);
        }
        c_byte_array_free(arr, true);
    }
    def_last_status = JXLW_STATUS_ERR_OPERATION_FAILED;
    return nullptr;
}

JXLW_API void jxlw_reader_free(jxlw_reader_t* rd) {
    if (!(rd && rd->be)) [[unlikely]] return;
    rd->be->notify(rd->be);
    jxlw_free(rd);
}

JXLW_API void jxlw_reader_unref(jxlw_reader_t* rd) {
    if (!rd || 1 < std::atomic_fetch_sub_explicit(&rd->ref, 1, std::memory_order_release)) return;
    jxlw_reader_free(rd);
}

JXLW_API jxlw_reader_t* jxlw_reader_ref(jxlw_reader_t* rd) {
    std::atomic_fetch_add_explicit(&rd->ref, 1, std::memory_order_relaxed);
    return rd;
}

JXLW_API jxlw_reader_t* jxlw_reader_new(const jxlw_vfs_source_t* src, void* usd) {
    jxlw_return_val_if_fail(src && src->read, ({
        def_last_status = JXLW_STATUS_ERR_BAD_ARGUMENT;
        nullptr;
    }));
    uint32_t size = 0;
    auto buff = std::unique_ptr<uint8_t, decltype(&jxlw_free)>(jxlw_reader_read_all(src, usd, &size), jxlw_free);
    if (!(buff && size)) {
        def_last_status = JXLW_STATUS_ERR_IO;
        return nullptr;
    }

    jxlw_reader_t* rd = jxlw_return_val_if_malloc_type_fail(jxlw_reader_t);

    jxlw_codec_format_e codec = JXLW_CODEC_FORMAT_JPEG;
    jxlw_reader_backend_t* be = jxlw_reader_jpeg_backend_new(buff.get(), size);
    if (!be) {
        codec = JXLW_CODEC_FORMAT_JXL;
        be = jxlw_reader_jxl_backend_new(buff.get(), size);
        if (!be) {
            def_last_status = JXLW_STATUS_ERR_UNKNOW_FORMAT;
            jxlw_free(rd);
            return nullptr;
        }
    }

    std::atomic_init(&rd->ref, 1);
    rd->codec = codec;
    rd->be = be;
    return rd;
}

JXLW_API jxlw_reader_t* jxlw_reader_new_from_file(const char* path) {
    jxlw_return_val_if_fail(path, ({
        def_last_status = JXLW_STATUS_ERR_BAD_ARGUMENT;
        nullptr;
    }));
    jxlw_file_source_t src = {};
    if (jxlw_file_source_init(&src, path, E_FILE_SOURCE_READ)) {
        jxlw_reader_t* rd = jxlw_reader_new(&src.core, &src);
        jxlw_file_source_destroy(&src);
        return rd;
    }

    return nullptr;
}

JXLW_API jxlw_reader_t* jxlw_reader_new_from_blob(const uint8_t* buff, uint32_t size) {
    jxlw_return_val_if_fail(buff && size, ({
        def_last_status = JXLW_STATUS_ERR_BAD_ARGUMENT;
        nullptr;
    }));
    jxlw_mem_source_t src = {};
    if (jxlw_mem_source_init(&src, buff, size)) {
        jxlw_reader_t* rd = jxlw_reader_new(&src.core, &src);
        jxlw_mem_source_destroy(&src);
        return rd;
    }
    return nullptr;
}

JXLW_API uint8_t* jxlw_reader_read_frame(jxlw_reader_t* rd, uint32_t idx, jxlw_frame_args_t* args) {
    jxlw_return_val_if_fail(rd && rd->be, ({
        def_last_status = JXLW_STATUS_ERR_BAD_ARGUMENT;
        nullptr;
    }));
    // 帧在创建 reader 的时候就已经解码好了，这里只是取出来
    jxlw_frame_t* f = rd->be->read(rd->be, idx, &def_last_status);
    if (!f) return nullptr;

    uint8_t* pixel = nullptr;
    if (f->pixel && f->size) [[likely]] {
        if (args) {
            args->width = f->width;
            args->height = f->height;
            args->ch = 1 + (uint32_t)f->format;
            args->size = f->size;
        }
        pixel = (uint8_t*)jxlw_return_val_if_malloc_fail(f->size, nullptr);
        std::memcpy(pixel, f->pixel, f->size);
    }
    else
        def_last_status = JXLW_STATUS_ERR_UNDEFINED;
    jxlw_frame_unref(f);
    return pixel;
}

JXLW_API bool jxlw_reader_query_info(jxlw_reader_t* rd, jxlw_reader_info_t* info) {
    jxlw_return_val_if_fail(rd && rd->be && info, ({
        def_last_status = JXLW_STATUS_ERR_BAD_ARGUMENT;
        false;
    }));
    // 尺寸和格式在创建 reader 的时候解码出来了
    info->codec = rd->codec;
    info->color = rd->be->color;
    info->width = rd->be->width;
    info->height = rd->be->height;
    info->frames = rd->be->frames;
    info->duration = rd->be->duration;
    return true;
}
#pragma endregion // reader
#pragma region writer

typedef struct _jxlw_writer {
    jxlw_writer_backend_t* be;
    uint8_t* dst;
    uint32_t size;
    std::atomic_uint_fast32_t ref;
} jxlw_writer_t;

JXLW_API jxlw_writer_t* jxlw_writer_new(const jxlw_writer_args_t* args) {
    jxlw_return_val_if_fail(args, ({
        def_last_status = JXLW_STATUS_ERR_BAD_ARGUMENT;
        nullptr;
    }));
    jxlw_writer_backend_t* be = nullptr;
    if (JXLW_CODEC_FORMAT_JPEG == args->codec)
        be = jxlw_writer_backend_jpg_new(args);
    else if (JXLW_CODEC_FORMAT_JXL == args->codec)
        be = jxlw_writer_backend_jxl_new(args);
    if (!be) {
        jxlw_warning("[jxlw] unknown codec: %u", args->codec);
        def_last_status = JXLW_STATUS_ERR_UNSUPPORTED;
        return nullptr;
    }
    jxlw_writer_t* wr = jxlw_return_val_if_malloc_type_fail(jxlw_writer_t);
    std::memset((void*)wr, 0, sizeof(jxlw_writer_t));
    std::atomic_init(&wr->ref, 1);
    wr->be = be;
    return wr;
}

// Increment the reference counter of the writer.
JXLW_API jxlw_writer_t* jxlw_writer_ref(jxlw_writer_t* wr) {
    std::atomic_fetch_add_explicit(&wr->ref, 1, std::memory_order_relaxed);
    return wr;
}
//
// call this multi time will output jxl
JXLW_API jxlw_status_e jxlw_writer_add_frame(jxlw_writer_t* wr, jxlw_frame_args_t* args, const uint8_t* buff) {
    jxlw_return_val_if_fail(wr && wr->be && !wr->dst && args && buff, def_last_status = JXLW_STATUS_ERR_BAD_ARGUMENT);
    if (!args->ch || 4 < args->ch) [[unlikely]] {
        jxlw_warning("[jxlw] invalid channel %u", args->ch);
        return def_last_status = JXLW_STATUS_ERR_BAD_ARGUMENT;
    }
    const uint64_t need = (uint64_t)args->width * args->height * args->ch;
    if (!need || UINT32_MAX < need || need != args->size) [[unlikely]] {
        jxlw_warning("[jxlw] size out of range or invalid: need: %lu != size: %lu", need, args->size);
        return def_last_status = JXLW_STATUS_ERR_BAD_ARGUMENT;
    }
    return def_last_status = wr->be->write(wr->be, args, buff);
}

JXLW_API void jxlw_writer_free(jxlw_writer_t* wr) {
    if (!(wr && wr->be)) [[unlikely]] return;
    wr->be->notify(wr->be);
    jxlw_free(wr->dst);
    jxlw_free(wr);
}

/**
 * Encode the collected frames, write them to `src` and release the writer.
 *
 * The writer is always destroyed, even when the encoding fails. The `close`
 * callback of `src` is called at the end, the writer takes the ownership of
 * the source.
 */
JXLW_API jxlw_status_e jxlw_writer_unref(jxlw_writer_t* wr, jxlw_vfs_source_t* src, void* usd) {
    if (!(wr && wr->be)) [[unlikely]] return def_last_status = JXLW_STATUS_ERR_BAD_ARGUMENT;
    if (src && src->write) {
        if (!wr->dst) {
            // 只有第一次调用才真的编码，后面的调用复用结果
            wr->dst = wr->be->finish(wr->be, &wr->size);
            if (!wr->dst) {
                def_last_status = JXLW_STATUS_ERR_ENCODE_FAILED;
                goto done;
            }
        }
        if (src->open && !src->open(usd)) {
            def_last_status = JXLW_STATUS_ERR_OPERATION_FAILED;
            goto done;
        }
        int wrote = src->write(wr->dst, wr->size, usd);
        if (wrote != (int)wr->size)
            def_last_status = JXLW_STATUS_ERR_IO;
        else
            def_last_status = JXLW_STATUS_OK;
        if (src->close) src->close(usd);
    }
    else {
        // 没有目标的时候只释放 writer，不做编码
        def_last_status = JXLW_STATUS_OK;
    }
done:
    if (1 >= std::atomic_fetch_sub_explicit(&wr->ref, 1u, std::memory_order_release))
        jxlw_writer_free(wr);
    return def_last_status;
}

// Same as jxlw_writer_unref() with a file as the destination.
JXLW_API jxlw_status_e jxlw_writer_unref_to_file(jxlw_writer_t* wr, const char* path) {
    if (!(wr && wr->be && path)) [[unlikely]] return def_last_status = JXLW_STATUS_ERR_BAD_ARGUMENT;
    jxlw_file_source_t src = {};
    if (jxlw_file_source_init(&src, path, E_FILE_SOURCE_WRITE)) {
        jxlw_status_e st = jxlw_writer_unref(wr, &src.core, &src);
        jxlw_file_source_destroy(&src);
        return st;
    }
    return def_last_status = JXLW_STATUS_ERR_IO;
}

JXLW_API uint8_t* jxlw_writer_unref_to_bytes(jxlw_writer_t* wr, uint32_t* size) {
    if (!(wr && wr->be)) [[unlikely]] {
        def_last_status = JXLW_STATUS_ERR_BAD_ARGUMENT;
        return nullptr;
    }
    jxlw_mem_source_t src = {};
    if (!jxlw_mem_source_init(&src, nullptr, 0)) [[unlikely]] {
        def_last_status = JXLW_STATUS_ERR_OUT_OF_MEMORY;
        return nullptr;
    }
    jxlw_status_e st = jxlw_writer_unref(wr, &src.core, &src);
    // 缓冲区的所有权交给调用方，这里不能释放
    uint8_t* buff = src.buff;
    const uint32_t len = src.pos;

    if (JXLW_STATUS_OK != st || !buff || !len) {
        jxlw_free(buff);
        if (JXLW_STATUS_OK == st) def_last_status = JXLW_STATUS_ERR_ENCODE_FAILED;
        return nullptr;
    }
    if (size) *size = len;
    return buff;
}
#pragma endregion // writer
