/*
 * imgw - a small unified image codec for JPEG, JPEG XL, PNG, QOI, WebP, BMP and TGA.
 *
 * The library hides the different backends behind one pure C API, the caller
 * does not have to care which codec is used underneath:
 *
 *   imgw_reader_info_t info;
 *   uint32_t size = 0;
 *   imgw_reader_t* rd = imgw_reader_new_from_file("a.png");
 *   if (!rd) {
 *       fprintf(stderr, "cannot decode: %s\n", imgw_get_status_string(imgw_get_last_error()));
 *       return -1;
 *   }
 *   imgw_reader_query_info(rd, &info);
 *   uint8_t* pixels = imgw_reader_read_frame(rd, 0, NULL);
 *   if (!pixels) {
 *       fprintf(stderr, "cannot decode: %s\n", imgw_get_status_string(imgw_get_last_error()));
 *       return -1;
 *   }
 *   // ... use pixels, info.width, info.height and info.color
 *   imgw_free(pixels);
 *
 * The interface is the one of jxlw (see wrap/jxlw.h): the same eager reader
 * and eager writer model, the same status codes and the same VFS.  On top of
 * that imgw supports more formats (png, qoi, webp, bmp and tga) and it can
 * decode every frame of an animation (jxl), see imgw_reader_read_frame().
 *
 * The reader is eager: the whole stream is decoded while the reader is
 * created, so a failure is reported by imgw_reader_new*() and not later.
 * The writer is the other way around: the pixels are given to the writer
 * and the whole stream is encoded when the writer is released, see
 * imgw_writer_unref_to_bytes() and imgw_writer_unref_to_file().
 *
 * All the entry points are re-entrant with respect to different objects: two
 * readers (or two writers) may be used concurrently, but a single object must
 * not be used from several threads at the same time.
 *
 * The library never aborts the host process: every failure is reported with a
 * status code (and an optional message through imgw_get_last_error()).
 */
#pragma once

#include <stddef.h>
#include <stdint.h>

#if defined(_WIN32) && defined(IMGW_API_STDCALL)
#define IMGW_API __stdcall
#else
#define IMGW_API
#endif

#ifdef __cplusplus
#include <cstddef>
#include <cstdint>
#include <memory>
extern "C" {
#else
#include <stdbool.h>
#endif

#pragma region misc
#pragma region misc_alloc
typedef void (*pfn_imgw_notify)(void* usd);
typedef bool (*pfn_imgw_notifyb)(void* usd);
typedef void* (*pfn_imgw_malloc)(size_t size);
typedef void* (*pfn_imgw_realloc)(void* ptr, size_t size);

typedef struct _imgw_allocator {
    pfn_imgw_malloc  malloc;
    pfn_imgw_realloc realloc;
    pfn_imgw_notify  free;
} imgw_allocator_t;

/** Installs a custom memory allocator.
 *
 *  Passing NULL restores the default (malloc/realloc/free).  Returns true on
 *  success and false when the allocator is invalid (e.g. only one of
 *  `malloc` / `free` was provided) or when another allocator was installed
 *  before (the first call wins).
 *
 *  This must be called before any other function of this library, and must
 *  not be called concurrently with other functions.  The allocator is shared
 *  with the libraries imgw is built on (jxlw, wpl), so all the buffers of
 *  this library can be released with imgw_free(). */
IMGW_API bool imgw_misc_set_allocator(const imgw_allocator_t* alloc);
IMGW_API void* imgw_malloc(size_t size);
IMGW_API void* imgw_realloc(void* ptr, size_t size);
IMGW_API void imgw_free(void* ptr);

#pragma endregion // misc_alloc

typedef enum _imgw_log_level : uint32_t {
    IMGW_LOG_LEVEL_CRITICAL,
    IMGW_LOG_LEVEL_ERROR,
    IMGW_LOG_LEVEL_WARNING,
    IMGW_LOG_LEVEL_INFO,
    IMGW_LOG_LEVEL_DEBUG,
    IMGW_LOG_LEVEL_CNT
} imgw_log_level_e;

typedef void (*pfn_imgw_log_handler)(imgw_log_level_e level, const char* message, void* usd);
//
// Set a log handler for the library. NULL means the default one (stderr)
IMGW_API void imgw_set_log_handler(pfn_imgw_log_handler handler, void* usd);

#pragma endregion // misc_log
#pragma region misc_vfs
typedef enum _imgw_file_seek : uint32_t {
    IMGW_FILE_SEEK_SET,
    IMGW_FILE_SEEK_CUR,
    IMGW_FILE_SEEK_END
} imgw_file_seek_e;

/** Read up to `bytes` bytes, returns the number of bytes read (<= 0 on error). */
typedef int32_t (*pfn_imgw_vfs_read)(uint8_t* buff, uint32_t bytes, void* usd);
/** Write up to `bytes` bytes, returns the number of bytes written (<= 0 on error). */
typedef int32_t (*pfn_imgw_vfs_write)(const uint8_t* buff, uint32_t bytes, void* usd);
/** Move the cursor, returns the new position or a negative value on error. */
typedef int32_t (*pfn_imgw_vfs_seek)(int32_t offset, imgw_file_seek_e whence, void* usd);
/** Current position or a negative value on error. */
typedef int32_t (*pfn_imgw_vfs_tell)(void* usd);
/** Total size in bytes or a negative value when unknown. */
typedef int32_t (*pfn_imgw_vfs_query_size)(void* usd);

typedef struct _imgw_vfs_source {
    pfn_imgw_notifyb        open;   /* optional */
    pfn_imgw_vfs_read       read;   /* required */
    pfn_imgw_vfs_write      write;  /* optional */
    pfn_imgw_vfs_seek       seek;   /* optional */
    pfn_imgw_vfs_tell       tell;   /* optional */
    pfn_imgw_vfs_query_size query;  /* optional */
    pfn_imgw_notify         close;  /* optional */
} imgw_vfs_source_t;

#pragma endregion // misc_vfs

typedef enum _imgw_status : uint32_t {
    IMGW_STATUS_OK,
    IMGW_STATUS_ERR_BAD_ARGUMENT,
    IMGW_STATUS_ERR_DECODE_FAILED,
    IMGW_STATUS_ERR_ENCODE_FAILED,
    IMGW_STATUS_ERR_IO,
    IMGW_STATUS_ERR_OPERATION_FAILED,
    IMGW_STATUS_ERR_OUT_OF_MEMORY,
    IMGW_STATUS_ERR_OUT_OF_RANGE,
    IMGW_STATUS_ERR_UNAVAILABLE,
    IMGW_STATUS_ERR_UNKNOW_FORMAT,
    IMGW_STATUS_ERR_UNSUPPORTED,
    IMGW_STATUS_ERR_UNDEFINED,
    IMGW_STATUS_CNT
} imgw_status_e;

typedef enum _imgw_color_format : uint32_t {
    IMGW_COLOR_FORMAT_GRAY,  // 1 channel
    IMGW_COLOR_FORMAT_GRAYA, // 2 channels
    IMGW_COLOR_FORMAT_RGB,   // 3 channels
    IMGW_COLOR_FORMAT_RGBA,  // 4 channels
    IMGW_COLOR_FORMAT_CNT
} imgw_color_format_e;

typedef enum _imgw_codec_format : uint32_t {
    IMGW_CODEC_FORMAT_UNKNOW,
    IMGW_CODEC_FORMAT_JPEG,
    IMGW_CODEC_FORMAT_JXL,
    IMGW_CODEC_FORMAT_PNG,
    IMGW_CODEC_FORMAT_QOI,
    IMGW_CODEC_FORMAT_WEBP,
    IMGW_CODEC_FORMAT_BMP,
    IMGW_CODEC_FORMAT_TGA,
    IMGW_CODEC_FORMAT_CNT
} imgw_codec_format_e;

/** The status of the last failed operation, IMGW_STATUS_OK when everything
 *  went well.  Reading it resets it to IMGW_STATUS_OK. */
IMGW_API imgw_status_e imgw_get_last_error();
/** A short human readable name of a status code, never NULL. */
IMGW_API const char* imgw_get_status_string(imgw_status_e status);
/** Recognize the format of a stream, IMGW_CODEC_FORMAT_UNKNOW when it is not one of the supported ones. */
IMGW_API imgw_codec_format_e imgw_probe(const uint8_t* buff, uint32_t size);

#pragma endregion // misc
#pragma region reader

typedef struct _imgw_reader imgw_reader_t;

/** The description of a decoded stream. */
typedef struct _imgw_reader_info {
    imgw_codec_format_e codec; // the format of the stream
    imgw_color_format_e color;  // the number of channels of the pixels
    uint32_t width, height;
    uint32_t frames;   // number of decoded frames, the still images are 1
    uint32_t duration; // animation duration in ms, the still images are 0
} imgw_reader_info_t;

/** The description of one frame. */
typedef struct _imgw_frame_args {
    uint32_t width, height, ch, size;
} imgw_frame_args_t;

/** Decrement the reference counter, destroys the reader when it reaches 0. */
IMGW_API void imgw_reader_unref(imgw_reader_t* rd);
/** Destroy the reader even when it is still referenced somewhere else. */
IMGW_API void imgw_reader_free(imgw_reader_t* rd);
/** Increment the reference counter of the reader. */
IMGW_API imgw_reader_t* imgw_reader_ref(imgw_reader_t* rd);

/** Create a reader on top of a user supplied VFS.
 *
 * The whole stream is read and decoded before this function returns, so a
 * failure is reported here.  The reader takes the ownership of the source:
 * the `open` callback is called before the stream is read and the `close`
 * callback is called when the stream has been read (the reader does not need
 * the source anymore, it is eager).
 *
 * The format of the stream is detected, the first backend that understands
 * it wins (jpeg, jpeg xl, png, qoi, webp and everything stb_image
 * understands).
 *
 * Returns NULL on failure, see imgw_get_last_error().
 */
IMGW_API imgw_reader_t* imgw_reader_new(const imgw_vfs_source_t* src, void* usd);
/** Create a reader from a file.  The path is UTF-8 encoded. */
IMGW_API imgw_reader_t* imgw_reader_new_from_file(const char* path);
/** Create a reader from a memory buffer.  The buffer is copied. */
IMGW_API imgw_reader_t* imgw_reader_new_from_memory(const uint8_t* buff, uint32_t size);
// The two functions below are the old names of the ones above.
IMGW_API imgw_reader_t* imgw_reader_new_from_path(const char* path);
IMGW_API imgw_reader_t* imgw_reader_new_from_blob(const uint8_t* buff, uint32_t size);

/** Create a reader with one specific backend.
 *
 * The stream is decoded completely before this function returns, a failure
 * is reported here (see imgw_get_last_error()).
 */
IMGW_API imgw_reader_t* imgw_reader_new_jxlw(const imgw_vfs_source_t* src, void* usd);
IMGW_API imgw_reader_t* imgw_reader_new_png(const imgw_vfs_source_t* src, void* usd);
IMGW_API imgw_reader_t* imgw_reader_new_qoi(const imgw_vfs_source_t* src, void* usd);
IMGW_API imgw_reader_t* imgw_reader_new_webp(const imgw_vfs_source_t* src, void* usd);

/** Read the frame `idx` of the stream and return a copy of its pixels.
 *
 * The buffer belongs to the caller, it has to be released with imgw_free().
 * `args` is optional, it is filled with the description of the frame.
 * The frames of an animation are decoded one by one, the still images have
 * exactly one frame.
 */
IMGW_API uint8_t* imgw_reader_read_frame(imgw_reader_t* rd, uint32_t idx, imgw_frame_args_t* args);
/** Fill `out` with the description of the decoded stream. */
IMGW_API bool imgw_reader_query_info(imgw_reader_t* rd, imgw_reader_info_t* out);
/** Take the pixels of the first frame and destroy the reader.
 *
 * The buffer belongs to the caller, it has to be released with imgw_free().
 */
IMGW_API uint8_t* imgw_reader_unref_to_blob(imgw_reader_t* rd, uint32_t* size);

#pragma endregion // reader
#pragma region writer

typedef struct _imgw_writer imgw_writer_t;

typedef enum _imgw_writer_quality : uint32_t {
    IMGW_WRITER_QUALITY_LOSSLESS, // jpeg: equal to the highest
    IMGW_WRITER_QUALITY_LOWEST,
    IMGW_WRITER_QUALITY_LOW,
    IMGW_WRITER_QUALITY_DEFAULT,
    IMGW_WRITER_QUALITY_HIGH,
    IMGW_WRITER_QUALITY_HIGHEST,
    IMGW_WRITER_QUALITY_CNT
} imgw_writer_quality_e;

/** The description of the encoded stream and of the pixels given to it. */
typedef struct _imgw_writer_args {
    imgw_color_format_e format; // the format of the pixels given to imgw_writer_add_frame()
    imgw_codec_format_e codec;  // the format of the produced stream
    imgw_writer_quality_e quality;
    uint32_t duration;  // the duration of a frame in ms, jxl only
} imgw_writer_args_t;

/** Create a writer.
 *
 * The writer is eager too, but in the other direction: the frames are
 * collected by imgw_writer_add_frame() and the whole stream is encoded when
 * the writer is released, see imgw_writer_unref().
 *
 * `args->format` is the format of the pixels given to
 * imgw_writer_add_frame(), `args->codec` is the format of the produced
 * stream.  JPEG only supports gray and rgb, so an alpha channel is dropped
 * when the target is JPEG.  Only jxl supports more than one frame.
 */
IMGW_API imgw_writer_t* imgw_writer_new(const imgw_writer_args_t* args);

/** Increment the reference counter of the writer. */
IMGW_API imgw_writer_t* imgw_writer_ref(imgw_writer_t* wr);
/** Destroy the writer even when it is still referenced somewhere else, the
 *  collected frames are not encoded. */
IMGW_API void imgw_writer_free(imgw_writer_t* wr);

/** Add a frame to the writer.
 *
 * The pixels are copied, the caller keeps the ownership of the buffer.
 * Only jxl supports more than one frame, the other formats report
 * IMGW_STATUS_ERR_UNSUPPORTED.
 */
IMGW_API imgw_status_e imgw_writer_add_frame(imgw_writer_t* wr, imgw_frame_args_t* args, const uint8_t* buff);

/** Encode the collected frames, write them to `src` and release the writer.
 *
 * The encoding happens at the first call, the result is kept in the writer and
 * reused by the later calls.  When `src` is NULL nothing is encoded, the
 * writer is only released.
 *
 * The writer is always destroyed, even when the encoding fails.  The `close`
 * callback of `src` is called at the end, the writer takes the ownership of
 * the source.
 */
IMGW_API imgw_status_e imgw_writer_unref(imgw_writer_t* wr, imgw_vfs_source_t* src, void* usd);

/** Same as imgw_writer_unref() with a file as the destination. */
IMGW_API imgw_status_e imgw_writer_unref_to_file(imgw_writer_t* wr, const char* path);

/** Same as imgw_writer_unref() with a memory buffer as the destination.
 *
 * The returned buffer is owned by the caller, it has to be released with
 * imgw_free().  NULL is returned when the encoding failed.
 */
IMGW_API uint8_t* imgw_writer_unref_to_bytes(imgw_writer_t* wr, uint32_t* size);

#pragma endregion // writer
#ifdef __cplusplus
}  // extern "C"

namespace imgw {

#pragma region raii_reader
struct reader_release {
    void operator()(imgw_reader_t* rd) {
        imgw_reader_unref(rd);
    }
};

using reader_ptr = std::unique_ptr<imgw_reader_t, reader_release>;

inline auto reader_new(const imgw_vfs_source_t* src, void* usd) {
    return reader_ptr(imgw_reader_new(src, usd));
}

inline auto reader_new_from_file(const char* path) {
    return reader_ptr(imgw_reader_new_from_file(path));
}

inline auto reader_new_from_memory(const uint8_t* buff, uint32_t size) {
    return reader_ptr(imgw_reader_new_from_memory(buff, size));
}

inline auto reader_read_frame(reader_ptr& rd, uint32_t idx, imgw_frame_args_t* args) {
    return std::unique_ptr<uint8_t, decltype(&imgw_free)>(imgw_reader_read_frame(rd.get(), idx, args), &imgw_free);
}
#pragma endregion // raii_reader
#pragma region raii_writer

struct writer_release {
    void operator()(imgw_writer_t* wr) {
        imgw_writer_unref(wr, nullptr, nullptr);
    }
};

using writer_ptr = std::unique_ptr<imgw_writer_t, writer_release>;

inline auto writer_new(const imgw_writer_args_t* args) {
    return writer_ptr(imgw_writer_new(args));
}

// 消费到内存：release() 把所有权交给 C API，之后 writer_ptr 为空
inline auto writer_finish_to_bytes(writer_ptr& wr, uint32_t* size) {
    uint8_t* bytes = imgw_writer_unref_to_bytes(wr.release(), size);
    return std::unique_ptr<uint8_t, decltype(&imgw_free)>(bytes, &imgw_free);
}

// 消费到文件
inline imgw_status_e writer_finish_to_file(writer_ptr& wr, const char* path) {
    return imgw_writer_unref_to_file(wr.release(), path);
}

#pragma endregion // raii_writer

}  // namespace imgw
#endif
