/*
 * imgw - a small unified image codec for JPEG, JPEG XL, PNG and QOI.
 *
 * The library hides the different backends behind one pure C API, the caller
 * does not have to care which codec is used underneath:
 *
 *   imgw_info_t info;
 *   imgw_reader_t* rd = imgw_reader_new_from_path("a.png");
 *   uint8_t* pixels = imgw_reader_unref_to_blob(rd, &info);
 *   if (!pixels) {
 *       fprintf(stderr, "cannot decode: %s\n", imgw_get_status_string(imgw_get_last_error()));
 *       return -1;
 *   }
 *   // ... use pixels, info.width, info.height and info.color
 *   imgw_free(pixels);
 *
 * The reader is eager: the whole stream is decoded while the reader is
 * created, so a failure is reported by imgw_reader_new*() and not later.
 * The writer is eager in the other direction: the pixels are collected by
 * imgw_writer_add_frame() and the whole stream is encoded when the writer is
 * released, see imgw_writer_unref_to_*().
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
 *  not be called concurrently with other functions. */
IMGW_API bool imgw_misc_set_allocator(const imgw_allocator_t* alloc);
IMGW_API void* imgw_malloc(size_t size);
IMGW_API void* imgw_realloc(void* ptr, size_t size);
IMGW_API void imgw_free(void* ptr);

#pragma endregion // misc_alloc

typedef enum _imgw_log_level {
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
typedef enum _imgw_file_seek {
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

typedef enum _imgw_status {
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

typedef enum _imgw_color_format {
    IMGW_COLOR_FORMAT_GRAY,  // 1 channel
    IMGW_COLOR_FORMAT_GRAYA, // 2 channels
    IMGW_COLOR_FORMAT_RGB,   // 3 channels
    IMGW_COLOR_FORMAT_RGBA,  // 4 channels
    IMGW_COLOR_FORMAT_CNT
} imgw_color_format_e;

typedef enum _imgw_codec_format {
    IMGW_CODEC_FORMAT_UNKNOW,
    IMGW_CODEC_FORMAT_JPEG,
    IMGW_CODEC_FORMAT_JXL,
    IMGW_CODEC_FORMAT_PNG,
    IMGW_CODEC_FORMAT_QOI,
    // the formats of the fallback backend (stb_image)
    IMGW_CODEC_FORMAT_BMP,
    IMGW_CODEC_FORMAT_TGA,
    IMGW_CODEC_FORMAT_GIF,
    IMGW_CODEC_FORMAT_PSD,
    IMGW_CODEC_FORMAT_PNM,
    IMGW_CODEC_FORMAT_HDR,
    IMGW_CODEC_FORMAT_CNT
} imgw_codec_format_e;

/** The status of the last failed operation, IMGW_STATUS_OK when everything
 *  went well.  Reading it resets it to IMGW_STATUS_OK. */
IMGW_API imgw_status_e imgw_get_last_error();
/** A short human readable name of a status code, never NULL. */
IMGW_API const char* imgw_get_status_string(imgw_status_e status);

/** The description of a decoded picture. */
typedef struct _imgw_info {
    imgw_color_format_e color; // the number of channels of the pixels
    imgw_codec_format_e codec; // the format of the stream
    uint32_t width, height;
} imgw_info_t;

#pragma endregion // misc
#pragma region reader

typedef struct _imgw_reader imgw_reader_t;

/** Create a reader on top of a user supplied VFS.
 *
 * The whole stream is read and decoded before this function returns, so a
 * failure is reported here.  The reader takes the ownership of the source:
 * the `open` callback is called before the stream is read and the `close`
 * callback is called when the stream has been read (the reader does not need
 * the source anymore, it is eager).
 *
 * Returns NULL on failure, see imgw_get_last_error().
 */
IMGW_API imgw_reader_t* imgw_reader_new(const imgw_vfs_source_t* src, void* usd);
/** Create a reader from a file.  The path is UTF-8 encoded. */
IMGW_API imgw_reader_t* imgw_reader_new_from_path(const char* path);
/** Create a reader from a memory buffer.  The buffer is copied. */
IMGW_API imgw_reader_t* imgw_reader_new_from_blob(const uint8_t* buff, uint32_t size);

/** Fill `out` with the description of the decoded picture. */
IMGW_API bool imgw_reader_get_info(imgw_reader_t* rd, imgw_info_t* out);
/** Copy the pixels of the decoded picture, the caller has to release the
 *  buffer with imgw_free(). */
IMGW_API uint8_t* imgw_reader_read(imgw_reader_t* rd, imgw_info_t* out);

/** Decrement the reference counter, destroys the reader when it reaches 0. */
IMGW_API void imgw_reader_unref(imgw_reader_t* rd);
/** Increment the reference counter of the reader. */
IMGW_API imgw_reader_t* imgw_reader_ref(imgw_reader_t* rd);

/** Release the reader and give the decoded pixels to the caller.
 *
 * The returned buffer belongs to the caller, it has to be released with
 * imgw_free().  NULL is returned when the picture could not be decoded.
 *
 * The pixels are given away even when the reader is still referenced
 * somewhere else, in that case the other holders get an empty reader.
 */
IMGW_API uint8_t* imgw_reader_unref_to_blob(imgw_reader_t* rd, imgw_info_t* out);
/** Same as imgw_reader_unref_to_blob() but the reader is destroyed even when
 *  it is still referenced somewhere else. */
IMGW_API uint8_t* imgw_reader_free_to_blob(imgw_reader_t* rd, imgw_info_t* out);
/** Same as imgw_reader_unref() but the reader is destroyed even when it is
 *  still referenced somewhere else. */
IMGW_API void imgw_reader_free(imgw_reader_t* rd);

#pragma endregion // reader
#pragma region writer

typedef struct _imgw_writer imgw_writer_t;

typedef enum _imgw_writer_quality {
    IMGW_WRITER_QUALITY_LOSSLESS, // jpeg: equal to the highest
    IMGW_WRITER_QUALITY_LOWEST,
    IMGW_WRITER_QUALITY_LOW,
    IMGW_WRITER_QUALITY_DEFAULT,
    IMGW_WRITER_QUALITY_HIGH,
    IMGW_WRITER_QUALITY_HIGHEST,
    IMGW_WRITER_QUALITY_CNT
} imgw_writer_quality_e;

typedef struct _imgw_writer_args {
    imgw_color_format_e format;  // the format of the pixels
    imgw_codec_format_e codec;   // the format of the produced stream
    imgw_writer_quality_e quality;
} imgw_writer_args_t;

/** Create a writer.
 *
 * `args->format` is the format of the pixels given to
 * imgw_writer_add_frame(), `args->codec` is the format of the produced
 * stream.  JPEG only supports gray and rgb, so the alpha channel is dropped
 * when the target is JPEG.
 */
IMGW_API imgw_writer_t* imgw_writer_new(const imgw_writer_args_t* args);
/** Increment the reference counter of the writer. */
IMGW_API imgw_writer_t* imgw_writer_ref(imgw_writer_t* wr);
/** Release the writer, the collected frames are not encoded. */
IMGW_API void imgw_writer_unref(imgw_writer_t* wr);

/** Add a frame to the writer.
 *
 * The pixels are interleaved, the number of channels is given by the format
 * of the writer (see imgw_writer_args_t).  Only JPEG and the formats of the
 * fallback backend support one single frame, the other ones return
 * IMGW_STATUS_ERR_UNSUPPORTED when a second frame is added.
 */
IMGW_API imgw_status_e imgw_writer_add_frame(imgw_writer_t* wr, uint32_t width, uint32_t height, const uint8_t* pixels);

/** Encode the collected frames, write them to `path` and release the writer.
 *
 * The writer is always destroyed, even when the encoding fails.
 */
IMGW_API imgw_status_e imgw_writer_unref_to_path(imgw_writer_t* wr, const char* path);

/** Encode the collected frames and release the writer.
 *
 * The returned buffer belongs to the caller, it has to be released with
 * imgw_free().  NULL is returned when the encoding failed.
 *
 * The encoding happens at the first call, the result is kept in the writer
 * and reused by the later calls, so an extra imgw_writer_ref() is needed to
 * call this function more than once.
 */
IMGW_API uint8_t* imgw_writer_unref_to_blob(imgw_writer_t* wr, uint32_t* size);

/** Encode one picture and write it to `path`. */
IMGW_API imgw_status_e imgw_write_to_path(const char* path, const imgw_writer_args_t* args, uint32_t width, uint32_t height, const uint8_t* pixels);
/** Encode one picture, the returned buffer belongs to the caller. */
IMGW_API uint8_t* imgw_write_to_blob(const imgw_writer_args_t* args, uint32_t width, uint32_t height, const uint8_t* pixels, uint32_t* size);

#pragma endregion // writer
#ifdef __cplusplus
}  // extern "C"
#endif
