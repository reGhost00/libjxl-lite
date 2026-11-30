/*
 * imgw - a small unified image codec for JPEG, JPEG XL, PNG and QOI.
 *
 * The library hides the different backends behind one pure C API, the caller
 * does not have to care which codec is used underneath:
 *
 *   imgw_info_t info;
 *   uint32_t size = 0;
 *   imgw_reader_t* rd = imgw_reader_new_from_path("a.png");
 *   if (!rd) {
 *       fprintf(stderr, "cannot decode: %s\n", imgw_get_status_string(imgw_get_last_error()));
 *       return -1;
 *   }
 *   uint8_t* pixels = imgw_reader_unref_to_blob(rd, &size);
 *   if (!pixels) {
 *       fprintf(stderr, "cannot decode: %s\n", imgw_get_status_string(imgw_get_last_error()));
 *       return -1;
 *   }
 *   // ... use pixels, info.width, info.height and info.color
 *   imgw_free(pixels);
 *
 * The reader is eager: the whole stream is decoded while the reader is
 * created, so a failure is reported by imgw_reader_new*() and not later.
 * The writer is the other way around: the pixels are given to the writer
 * and the whole stream is encoded at once, see
 * imgw_writer_write_with_blob() and imgw_writer_write_with_path().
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

/** The number of channels of a color format: gray=1, gray+alpha=2, rgb=3,
 *  rgb+alpha=4.  Zero when the format is not known. */
IMGW_API uint32_t imgw_format_channels(imgw_color_format_e format);

typedef enum _imgw_codec_format : uint32_t {
    IMGW_CODEC_FORMAT_UNKNOW,
    IMGW_CODEC_FORMAT_JPEG,
    IMGW_CODEC_FORMAT_JXL,
    IMGW_CODEC_FORMAT_PNG,
    IMGW_CODEC_FORMAT_QOI,
    // the formats of the fallback backend (stb_image)
    IMGW_CODEC_FORMAT_BMP,
    IMGW_CODEC_FORMAT_TGA,
    IMGW_CODEC_FORMAT_CNT
} imgw_codec_format_e;

/** The status of the last failed operation, IMGW_STATUS_OK when everything
 *  went well.  Reading it resets it to IMGW_STATUS_OK. */
IMGW_API imgw_status_e imgw_get_last_error();
/** A short human readable name of a status code, never NULL. */
IMGW_API const char* imgw_get_status_string(imgw_status_e status);

/** The description of a decoded picture. */
#pragma endregion // misc
#pragma region reader

typedef struct _imgw_reader imgw_reader_t;

typedef struct _imgw_info {
    imgw_codec_format_e codec; // the format of the stream
    imgw_color_format_e color; // the number of channels of the pixels
    uint32_t width, height;
} imgw_info_t;

/** Same as imgw_reader_unref() but the reader is destroyed even when it is
 *  still referenced somewhere else. */
IMGW_API void imgw_reader_free(imgw_reader_t* rd);
/** Same as imgw_reader_unref_to_blob() but the reader is destroyed even when
 *  it is still referenced somewhere else. */
IMGW_API uint8_t* imgw_reader_free_to_blob(imgw_reader_t* rd, uint32_t* size);
/** Decrement the reference counter, destroys the reader when it reaches 0. */
IMGW_API void imgw_reader_unref(imgw_reader_t* rd);
/** Release the reader and give the decoded pixels to the caller.
 *
 * The returned buffer belongs to the caller, it has to be released with
 * imgw_free().  NULL is returned when the picture could not be decoded.
 *
 * The pixels are given away even when the reader is still referenced
 * somewhere else, in that case the other holders get a copy of the pixels.
 */
IMGW_API uint8_t* imgw_reader_unref_to_blob(imgw_reader_t* rd, uint32_t* size);

/** Create a reader for one specific format.
 *
 * The stream is decoded completely before this function returns, a failure
 * is reported here (see imgw_get_last_error()).
 */
IMGW_API imgw_reader_t* imgw_reader_new_jxlw(const imgw_vfs_source_t* src, void* usd);
IMGW_API imgw_reader_t* imgw_reader_new_png(const imgw_vfs_source_t* src, void* usd);
IMGW_API imgw_reader_t* imgw_reader_new_qoi(const imgw_vfs_source_t* src, void* usd);

/** Create a reader on top of a user supplied VFS.
 *
 * The whole stream is read and decoded before this function returns, so a
 * failure is reported here.  The reader takes the ownership of the source:
 * the `open` callback is called before the stream is read and the `close`
 * callback is called when the stream has been read (the reader does not need
 * the source anymore, it is eager).
 *
 * The format of the stream is detected, the first backend that understands
 * it wins (jpeg, jpeg xl, png, qoi and everything stb_image understands).
 *
 * Returns NULL on failure, see imgw_get_last_error().
 */
IMGW_API imgw_reader_t* imgw_reader_new(const imgw_vfs_source_t* src, void* usd);
/** Create a reader from a file.  The path is UTF-8 encoded. */
IMGW_API imgw_reader_t* imgw_reader_new_from_path(const char* path);
/** Create a reader from a memory buffer.  The buffer is copied. */
IMGW_API imgw_reader_t* imgw_reader_new_from_blob(const uint8_t* buff, uint32_t size);

IMGW_API imgw_reader_t* imgw_reader_ref(imgw_reader_t* rd);

/** Fill `out` with the description of the decoded picture. */
IMGW_API bool imgw_reader_query_info(imgw_reader_t* rd, imgw_info_t* out);
/** Copy the pixels of the decoded picture, the caller has to release the
 *  buffer with imgw_free(). */
IMGW_API uint8_t* imgw_reader_read(imgw_reader_t* rd, uint32_t* size);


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

/** The description of the pixels given to the writer. */
typedef struct _imgw_writer_args_input {
    imgw_writer_quality_e quality;
    uint32_t width, height, channels;
} imgw_writer_args_input_t;

/** The description of the encoded stream. */
typedef struct _imgw_writer_args_output {
    uint32_t size, width, height;
} imgw_writer_args_output_t;

typedef union _imgw_writer_args {
    imgw_writer_args_input_t input;
    imgw_writer_args_output_t output;
} imgw_writer_args_u;

/** Same as imgw_writer_unref() but the writer is destroyed even when it is
 *  still referenced somewhere else. */
IMGW_API void imgw_writer_free(imgw_writer_t* wr);
/** Release the writer, the collected frames are not encoded. */
IMGW_API void imgw_writer_unref(imgw_writer_t* wr);
/** Create a writer.
 *
 * `target` is the format of the produced stream, the format of the pixels
 * is given by the `channels` field of imgw_writer_args_u::input.  JPEG only
 * supports gray and rgb, so the alpha channel is dropped when the target is
 * JPEG.
 */
IMGW_API imgw_writer_t* imgw_writer_new(imgw_codec_format_e target);
/** Increment the reference counter of the writer. */
IMGW_API imgw_writer_t* imgw_writer_ref(imgw_writer_t* wr);

/** Encode the pixels and give the result to the caller.
 *
 * The returned buffer belongs to the caller, it has to be released with
 * imgw_free().  NULL is returned when the encoding failed, the size of the
 * result is written to `size`.
 */
IMGW_API uint8_t* imgw_writer_write_with_blob(imgw_writer_t* wr, const uint8_t* src, uint32_t* size, imgw_writer_args_u* args);
/** Encode the pixels and write them into a file.
 *
 * The path is UTF-8 encoded.  Returns IMGW_STATUS_OK when the file was
 * written.
 */
IMGW_API imgw_status_e imgw_writer_write_with_path(imgw_writer_t* wr, const uint8_t* src, const char* path, imgw_writer_args_u* args);

#pragma endregion // writer
#ifdef __cplusplus
}  // extern "C"
#endif
