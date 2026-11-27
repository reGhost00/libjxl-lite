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
#include "img.h"
#include "inner.h"

#pragma region misc

static _Thread_local imgw_status_e g_last_status = IMGW_STATUS_OK;

IMGW_API imgw_status_e imgw_get_last_error() {
    imgw_status_e st = g_last_status;
    g_last_status = IMGW_STATUS_OK;
    return st;
}

void imgw_set_last_error(imgw_status_e status) {
    g_last_status = status;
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

#pragma endregion // misc
#pragma region misc_alloc

typedef enum _imgw_allocator_state : uint_fast32_t {
    E_IMGW_ALLOC_STATE_NONE,
    E_IMGW_ALLOC_STATE_PADDING,
    E_IMGW_ALLOC_STATE_DONE
} imgw_allocator_state_e;

static atomic_uint_fast32_t g_alloc_state = E_IMGW_ALLOC_STATE_NONE;

static void* imgw_default_malloc(size_t size);
static void* imgw_default_realloc(void* ptr, size_t size);

static imgw_allocator_t g_allocator = {
    .malloc = imgw_default_malloc,
    .realloc = imgw_default_realloc,
    .free = free
};

static bool imgw_allocator_set_status() {
    imgw_allocator_state_e exp = E_IMGW_ALLOC_STATE_NONE;
    if (atomic_compare_exchange_strong_explicit(&g_alloc_state, &exp, E_IMGW_ALLOC_STATE_PADDING, memory_order_acquire, memory_order_relaxed)) {
        g_allocator.malloc = malloc;
        g_allocator.realloc = realloc;
        return true;
    }
    return false;
}

static void* imgw_default_malloc(size_t size) {
    if (imgw_allocator_set_status()) {
        atomic_store_explicit(&g_alloc_state, E_IMGW_ALLOC_STATE_DONE, memory_order_release);
        return malloc(size);
    }
    abort();
}

static void* imgw_default_realloc(void* ptr, size_t size) {
    if (imgw_allocator_set_status()) {
        atomic_store_explicit(&g_alloc_state, E_IMGW_ALLOC_STATE_DONE, memory_order_release);
        return realloc(ptr, size);
    }
    abort();
}

IMGW_API bool imgw_misc_set_allocator(const imgw_allocator_t* alloc) {
    uint_fast32_t exp = E_IMGW_ALLOC_STATE_NONE;
    if (atomic_compare_exchange_strong_explicit(&g_alloc_state, &exp, E_IMGW_ALLOC_STATE_PADDING, memory_order_acquire, memory_order_relaxed)) {
        memcpy(&g_allocator, alloc, sizeof(imgw_allocator_t));
        c_set_allocator((const c_allocator_t*)&g_allocator);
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

static void imgw_log_default_handler(imgw_log_level_e level, const char* buffer, void* usd) {
    (void)usd;
    if (IMGW_LOG_LEVEL_CRITICAL == level) {
        fprintf(stderr, "\x1b[1;41m%s\x1b[0;49m\n", buffer);
        return;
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

IMGW_API void imgw_set_log_handler(pfn_imgw_log_handler handler, void* usd) {
    g_logger = handler ? handler : imgw_log_default_handler;
    g_logger_usd = usd;
}

#pragma endregion // misc_log
#pragma region misc_frame

uint32_t imgw_format_channels(imgw_color_format_e format) {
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

#pragma endregion // misc_frame
#pragma region misc_vfs

typedef enum _imgw_file_source_mode {
    IMGW_FILE_SOURCE_READ,
    IMGW_FILE_SOURCE_WRITE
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
            return (int32_t)res.QuadPart;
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
static void imgw_file_source_close(void* usd) {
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
    wchar_t* wp = (wchar_t*)imgw_malloc((size_t)wl * sizeof(wchar_t));
    MultiByteToWideChar(CP_UTF8, 0, path, -1, wp, wl);

    DWORD access = GENERIC_READ;
    DWORD flag = OPEN_EXISTING;
    DWORD share = FILE_SHARE_READ;
    if (IMGW_FILE_SOURCE_READ != mode) {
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
            .close = imgw_file_source_close,
        };
        memcpy(src, &defs, sizeof(imgw_vfs_source_t));
        src->hwnd = hwnd;
        return true;
    }
    g_last_status = IMGW_STATUS_ERR_IO;
    return false;
}

#else //  _WIN32
#include <fcntl.h>
#include <unistd.h>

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
        if (IMGW_FILE_SOURCE_READ != mode)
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
            uint8_t* grown = (uint8_t*)imgw_realloc(src->buff, need);
            if (!grown) {
                g_last_status = IMGW_STATUS_ERR_OUT_OF_MEMORY;
                return -1;
            }
            src->buff = grown;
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
        int32_t next = offset;
        if (IMGW_FILE_SEEK_SET == whence) next = offset;
        else if (IMGW_FILE_SEEK_CUR == whence) next = (int32_t)src->pos + offset;
        else if (IMGW_FILE_SEEK_END == whence) next = (int32_t)src->size + offset;
        if (0 <= next && next <= (int32_t)src->size) {
            src->pos = (uint32_t)next;
            return next;
        }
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
        uint8_t* copy = (uint8_t*)imgw_malloc(size);
        memcpy(copy, buff, size);
        return imgw_mem_source_init_take(src, copy, size);
    }
    return imgw_mem_source_init_take(src, NULL, 0);
}

/**
 * Read the whole stream into a new buffer.
 *
 * The buffer belongs to the caller, it has to be released with imgw_free().
 */
/**
 * Write a buffer into a file.
 */
static imgw_status_e imgw_write_file(const char* path, const uint8_t* data, uint32_t size) {
    imgw_file_source_t src;
    if (!imgw_file_source_init(&src, path, IMGW_FILE_SOURCE_WRITE))
        return g_last_status;
    int32_t wrote = 0;
    if (src.core.write)
        wrote = src.core.write(data, size, &src);
    imgw_file_source_close(&src);
    if (wrote != (int32_t)size) {
        g_last_status = IMGW_STATUS_ERR_IO;
        return g_last_status;
    }
    g_last_status = IMGW_STATUS_OK;
    return g_last_status;
}

#pragma endregion // misc_vfs
#pragma region // reader

typedef struct _imgw_reader {
    imgw_reader_backend_t* be;
    atomic_uint_fast32_t ref;
} imgw_reader_t;

// 一个解码器：探测格式 + 创建后端
typedef struct _imgw_decoder {
    imgw_codec_format_e codec;
    bool (*probe)(const uint8_t* buff, uint32_t size);
    imgw_reader_backend_t* (*create)(const uint8_t* buff, uint32_t size);
} imgw_decoder_t;

// 依次尝试所有的解码器，第一个成功的就用它
static const imgw_decoder_t g_decoders[] = {
    { IMGW_CODEC_FORMAT_JXL, imgw_probe_jxl, imgw_reader_jxll_backend_new },
    { IMGW_CODEC_FORMAT_JPEG, imgw_probe_jpeg, imgw_reader_jxll_backend_new },
    { IMGW_CODEC_FORMAT_PNG, imgw_probe_png, imgw_reader_png_backend_new },
    { IMGW_CODEC_FORMAT_QOI, imgw_probe_qoi, imgw_reader_qoi_backend_new },
    // 兜底的解码器，它认识很多格式，但是没有专属的后端
    { IMGW_CODEC_FORMAT_UNKNOW, imgw_probe_fallback, imgw_reader_fallback_backend_new },
};
#define IMGW_DECODER_CNT (sizeof(g_decoders) / sizeof(g_decoders[0]))

/**
 * Read the whole stream into a new buffer.
 *
 * The buffer belongs to the caller, it has to be released with imgw_free().
 */
static uint8_t* imgw_reader_read_all(const imgw_vfs_source_t* src, void* usd, uint32_t* size) {
    printf("%s\n", __func__);
    if (!(src && src->read)) {
        g_last_status = IMGW_STATUS_ERR_BAD_ARGUMENT;
        return NULL;
    }
    if (src->open && !src->open(usd)) {
        g_last_status = IMGW_STATUS_ERR_OPERATION_FAILED;
        return NULL;
    }

    uint8_t* res = NULL;
    if (src->seek) {
        int32_t len = src->seek(0, IMGW_FILE_SEEK_END, usd);
        if (0 < len) {
            uint8_t* buff = imgw_malloc(imgw_calc_align_size(len));
            src->seek(0, IMGW_FILE_SEEK_SET, usd);
            len = src->read(buff, len, usd);
            if (0 < len) {
                *size = len;
                res = buff;
            }
            else
                imgw_free(buff);
        }
        goto done;
    }

    uint8_t chunk[IMGW_DEF_BUFF_SIZE];
    c_byte_array_t* arr = c_byte_array_sized_new(IMGW_DEF_BUFF_SIZE);
    if (!arr) {
        g_last_status = IMGW_STATUS_ERR_OUT_OF_MEMORY;
        goto done;
    }
    while (UINT32_MAX > arr->len) {
        int32_t got = src->read(chunk, IMGW_DEF_BUFF_SIZE, usd);
        if (0 >= got) break;
        c_byte_array_append(arr, chunk, (uint32_t)got);
    }
    if (arr->len) {
        *size = arr->len;
        res = c_byte_array_free(arr, true);
        goto done;
    }
    c_byte_array_free(arr, true);

done:
    if (src->close) src->close(usd);
    return res;
}

/**
 * Try every decoder, the first one that decodes the stream wins.
 */
static imgw_reader_backend_t* imgw_reader_dispatch(const uint8_t* buff, uint32_t size) {
    bool matched = false;
    imgw_status_e err = IMGW_STATUS_ERR_UNKNOW_FORMAT;
    for (uint32_t i = 0; i < IMGW_DECODER_CNT; i++) {
        const imgw_decoder_t* dec = &g_decoders[i];
        if (!dec->probe(buff, size)) continue;
        matched = true;
        imgw_reader_backend_t* be = dec->create(buff, size);
        if (be) return be;
        // 记下第一个具体的错误，后面的解码器不覆盖它
        if (IMGW_STATUS_ERR_UNKNOW_FORMAT == err && IMGW_STATUS_OK != g_last_status)
            err = g_last_status;
        imgw_debug("imgw: the decoder #%u failed, trying the next one", i);
    }
    if (!matched) err = IMGW_STATUS_ERR_UNKNOW_FORMAT;
    else if (IMGW_STATUS_ERR_UNKNOW_FORMAT == err) err = IMGW_STATUS_ERR_DECODE_FAILED;
    g_last_status = err;
    return NULL;
}

IMGW_API imgw_reader_t* imgw_reader_new(const imgw_vfs_source_t* src, void* usd) {
    if (!src || !src->read) {
        g_last_status = IMGW_STATUS_ERR_BAD_ARGUMENT;
        return NULL;
    }
    uint32_t size = 0;
    uint8_t* buff = imgw_reader_read_all(src, usd, &size);
    if (!(size && buff)) return NULL;
    
    imgw_reader_backend_t* be = imgw_reader_dispatch(buff, size);
    imgw_free(buff);
    if (!be) return NULL;

    imgw_reader_t* rd = (imgw_reader_t*)imgw_malloc(sizeof(imgw_reader_t));
    if (!rd) {
        be->notify(be);
        g_last_status = IMGW_STATUS_ERR_OUT_OF_MEMORY;
        return NULL;
    }
    atomic_init(&rd->ref, 1);
    rd->be = be;
    return rd;
}

IMGW_API imgw_reader_t* imgw_reader_new_from_path(const char* path) {
    if (!path) {
        g_last_status = IMGW_STATUS_ERR_BAD_ARGUMENT;
        return NULL;
    }
    imgw_file_source_t src;
    if (imgw_file_source_init(&src, path, IMGW_FILE_SOURCE_READ)) {
        imgw_reader_t* rd = imgw_reader_new(&src.core, &src);
        imgw_file_source_close(&src);
        return rd;
    }
    return NULL;
}

IMGW_API imgw_reader_t* imgw_reader_new_from_blob(const uint8_t* buff, uint32_t size) {
    if (!buff || !size) {
        g_last_status = IMGW_STATUS_ERR_BAD_ARGUMENT;
        return NULL;
    }
    imgw_mem_source_t src;
    if (imgw_mem_source_init(&src, buff, size)) {
        imgw_reader_t* rd = imgw_reader_new(&src.core, &src);
        imgw_mem_source_destroy(&src);
        return rd;
    }
    return NULL;
}

/**
 * Destroy the reader, no matter what the reference counter says.
 */
static void imgw_reader_destroy(imgw_reader_t* rd) {
    if (!rd) return;
    if (rd->be) {
        rd->be->notify(rd->be);
        rd->be = NULL;
    }
    imgw_free(rd);
}

IMGW_API void imgw_reader_unref(imgw_reader_t* rd) {
    if (!rd) return;
    if (1 < atomic_fetch_sub_explicit(&rd->ref, 1, memory_order_release)) return;
    imgw_reader_destroy(rd);
}

IMGW_API imgw_reader_t* imgw_reader_ref(imgw_reader_t* rd) {
    if (!rd) return NULL;
    atomic_fetch_add_explicit(&rd->ref, 1, memory_order_relaxed);
    return rd;
}

IMGW_API void imgw_reader_free(imgw_reader_t* rd) {
    // 和 unref 的区别是不看引用计数，reader 一定会被销毁
    imgw_reader_destroy(rd);
}

IMGW_API bool imgw_reader_get_info(imgw_reader_t* rd, imgw_info_t* out) {
    if (!rd || !rd->be || !out) {
        g_last_status = IMGW_STATUS_ERR_BAD_ARGUMENT;
        return false;
    }
    out->color = rd->be->format;
    out->codec = rd->be->codec;
    out->width = rd->be->width;
    out->height = rd->be->height;
    return true;
}

IMGW_API uint8_t* imgw_reader_read(imgw_reader_t* rd, imgw_info_t* out) {
    if (!rd || !rd->be) {
        g_last_status = IMGW_STATUS_ERR_BAD_ARGUMENT;
        return NULL;
    }
    if (out) {
        out->color = rd->be->format;
        out->codec = rd->be->codec;
        out->width = rd->be->width;
        out->height = rd->be->height;
    }
    if (!rd->be->pixel || !rd->be->size) {
        g_last_status = IMGW_STATUS_ERR_OPERATION_FAILED;
        return NULL;
    }
    uint8_t* pixel = (uint8_t*)imgw_malloc(rd->be->size);
    if (!pixel) {
        g_last_status = IMGW_STATUS_ERR_OUT_OF_MEMORY;
        return NULL;
    }
    memcpy(pixel, rd->be->pixel, rd->be->size);
    return pixel;
}

IMGW_API uint8_t* imgw_reader_unref_to_blob(imgw_reader_t* rd, imgw_info_t* out) {
    if (!rd) {
        g_last_status = IMGW_STATUS_ERR_BAD_ARGUMENT;
        return NULL;
    }
    uint8_t* pixel = NULL;
    if (rd->be) {
        if (out) {
            out->color = rd->be->format;
            out->codec = rd->be->codec;
            out->width = rd->be->width;
            out->height = rd->be->height;
        }
        // 像素的所有权交给调用方
        pixel = rd->be->pixel;
        rd->be->pixel = NULL;
    }
    imgw_reader_unref(rd);
    if (!pixel) {
        g_last_status = IMGW_STATUS_ERR_OPERATION_FAILED;
        return NULL;
    }
    return pixel;
}

IMGW_API uint8_t* imgw_reader_free_to_blob(imgw_reader_t* rd, imgw_info_t* out) {
    // 和 unref_to_blob 的区别是不看引用计数，reader 一定会被销毁
    if (!rd) {
        g_last_status = IMGW_STATUS_ERR_BAD_ARGUMENT;
        return NULL;
    }
    uint8_t* pixel = NULL;
    if (rd->be) {
        if (out) {
            out->color = rd->be->format;
            out->codec = rd->be->codec;
            out->width = rd->be->width;
            out->height = rd->be->height;
        }
        // 像素的所有权交给调用方
        pixel = rd->be->pixel;
        rd->be->pixel = NULL;
    }
    imgw_reader_destroy(rd);
    if (!pixel) {
        g_last_status = IMGW_STATUS_ERR_OPERATION_FAILED;
        return NULL;
    }
    return pixel;
}

#pragma endregion // reader
#pragma region // writer

typedef struct _imgw_writer {
    imgw_writer_backend_t* be;
    uint8_t* dst;
    uint32_t size;
    atomic_uint_fast32_t ref;
} imgw_writer_t;

// 一个编码器：创建后端
typedef struct _imgw_encoder {
    imgw_codec_format_e codec;
    imgw_writer_backend_t* (*create)(const imgw_writer_args_t* args);
} imgw_encoder_t;

static const imgw_encoder_t g_encoders[] = {
    { IMGW_CODEC_FORMAT_JXL, imgw_writer_jxll_backend_new },
    { IMGW_CODEC_FORMAT_JPEG, imgw_writer_jxll_backend_new },
    { IMGW_CODEC_FORMAT_PNG, imgw_writer_png_backend_new },
    { IMGW_CODEC_FORMAT_QOI, imgw_writer_qoi_backend_new },
    // 只有 stb_image_write 能写的格式
    { IMGW_CODEC_FORMAT_BMP, imgw_writer_fallback_backend_new },
    { IMGW_CODEC_FORMAT_TGA, imgw_writer_fallback_backend_new },
    { IMGW_CODEC_FORMAT_HDR, imgw_writer_fallback_backend_new },
};
#define IMGW_ENCODER_CNT (sizeof(g_encoders) / sizeof(g_encoders[0]))

IMGW_API imgw_writer_t* imgw_writer_new(const imgw_writer_args_t* args) {
    if (!args) {
        g_last_status = IMGW_STATUS_ERR_BAD_ARGUMENT;
        return NULL;
    }
    if (IMGW_CODEC_FORMAT_UNKNOW == args->codec || IMGW_CODEC_FORMAT_CNT <= args->codec) {
        g_last_status = IMGW_STATUS_ERR_BAD_ARGUMENT;
        return NULL;
    }
    if (IMGW_COLOR_FORMAT_CNT <= args->format || !imgw_format_channels(args->format)) {
        g_last_status = IMGW_STATUS_ERR_BAD_ARGUMENT;
        return NULL;
    }

    imgw_writer_backend_t* be = NULL;
    for (uint32_t i = 0; i < IMGW_ENCODER_CNT; i++) {
        if (g_encoders[i].codec != args->codec) continue;
        be = g_encoders[i].create(args);
        break;
    }
    if (!be) {
        g_last_status = IMGW_STATUS_ERR_UNSUPPORTED;
        return NULL;
    }

    imgw_writer_t* wr = (imgw_writer_t*)imgw_malloc(sizeof(imgw_writer_t));
    if (!wr) {
        be->notify(be);
        g_last_status = IMGW_STATUS_ERR_OUT_OF_MEMORY;
        return NULL;
    }
    memset(wr, 0, sizeof(imgw_writer_t));
    atomic_init(&wr->ref, 1);
    wr->be = be;
    return wr;
}

IMGW_API imgw_writer_t* imgw_writer_ref(imgw_writer_t* wr) {
    if (!wr) return NULL;
    atomic_fetch_add_explicit(&wr->ref, 1, memory_order_relaxed);
    return wr;
}

IMGW_API void imgw_writer_unref(imgw_writer_t* wr) {
    if (!wr) return;
    if (1 < atomic_fetch_sub_explicit(&wr->ref, 1, memory_order_release)) return;
    if (wr->be) {
        wr->be->notify(wr->be);
        wr->be = NULL;
    }
    if (wr->dst) {
        imgw_free(wr->dst);
        wr->dst = NULL;
    }
    imgw_free(wr);
}

IMGW_API imgw_status_e imgw_writer_add_frame(imgw_writer_t* wr, uint32_t width, uint32_t height, const uint8_t* pixels) {
    if (!wr || !wr->be || !pixels || !width || !height) {
        g_last_status = IMGW_STATUS_ERR_BAD_ARGUMENT;
        return g_last_status;
    }
    g_last_status = wr->be->write(wr->be, width, height, pixels);
    return g_last_status;
}

/**
 * Take the encoded data out of the writer.
 *
 * The encoding happens at the first call, the result is kept in the writer
 * and reused by the later calls, so a copy of it is given to the caller.
 */
static uint8_t* imgw_writer_take_data(imgw_writer_t* wr, uint32_t* size) {
    if (!wr->dst && wr->be) {
        wr->dst = wr->be->finish(wr->be, &wr->size);
    }
    if (!wr->dst || !wr->size) return NULL;
    uint8_t* copy = (uint8_t*)imgw_malloc(wr->size);
    if (!copy) {
        g_last_status = IMGW_STATUS_ERR_OUT_OF_MEMORY;
        return NULL;
    }
    memcpy(copy, wr->dst, wr->size);
    if (size) *size = wr->size;
    return copy;
}

IMGW_API uint8_t* imgw_writer_unref_to_blob(imgw_writer_t* wr, uint32_t* size) {
    if (size) *size = 0;
    if (!wr) {
        g_last_status = IMGW_STATUS_ERR_BAD_ARGUMENT;
        return NULL;
    }
    uint32_t len = 0;
    uint8_t* dst = imgw_writer_take_data(wr, &len);
    if (!dst) {
        g_last_status = IMGW_STATUS_ERR_ENCODE_FAILED;
        imgw_writer_unref(wr);
        return NULL;
    }
    if (size) *size = len;
    // 缓冲区的所有权交给调用方，writer 释放的时候不会碰它
    imgw_writer_unref(wr);
    return dst;
}

IMGW_API imgw_status_e imgw_writer_unref_to_path(imgw_writer_t* wr, const char* path) {
    if (!wr) {
        g_last_status = IMGW_STATUS_ERR_BAD_ARGUMENT;
        return g_last_status;
    }
    if (!path) {
        g_last_status = IMGW_STATUS_ERR_BAD_ARGUMENT;
        // 参数不对的时候 writer 也会被释放
        imgw_writer_unref(wr);
        return g_last_status;
    }
    uint32_t len = 0;
    uint8_t* dst = imgw_writer_take_data(wr, &len);
    if (!dst) {
        g_last_status = IMGW_STATUS_ERR_ENCODE_FAILED;
        imgw_writer_unref(wr);
        return g_last_status;
    }
    imgw_status_e st = imgw_write_file(path, dst, len);
    imgw_free(dst);
    imgw_writer_unref(wr);
    return st;
}

IMGW_API uint8_t* imgw_write_to_blob(const imgw_writer_args_t* args, uint32_t width, uint32_t height, const uint8_t* pixels, uint32_t* size) {
    if (size) *size = 0;
    imgw_writer_t* wr = imgw_writer_new(args);
    if (!wr) return NULL;
    if (IMGW_STATUS_OK != imgw_writer_add_frame(wr, width, height, pixels)) {
        imgw_writer_unref(wr);
        return NULL;
    }
    return imgw_writer_unref_to_blob(wr, size);
}

IMGW_API imgw_status_e imgw_write_to_path(const char* path, const imgw_writer_args_t* args, uint32_t width, uint32_t height, const uint8_t* pixels) {
    imgw_writer_t* wr = imgw_writer_new(args);
    if (!wr) return g_last_status;
    if (IMGW_STATUS_OK != imgw_writer_add_frame(wr, width, height, pixels)) {
        imgw_status_e st = g_last_status;
        imgw_writer_unref(wr);
        return st;
    }
    return imgw_writer_unref_to_path(wr, path);
}

#pragma endregion // writer
