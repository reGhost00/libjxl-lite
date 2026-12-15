/* ------------------------------------------------------------------------
 * wpl.h -- lightweight WebP codec (single header).
 *
 * A tiny, self contained C API around a trimmed down libwebp.  The library
 * supports still images only: lossy (VP8) and lossless (VP8L) encoding plus
 * decoding, with optional alpha channel.  Animation, metadata/XMP/EXIF and
 * the mux/demux layers are intentionally not exposed.
 *
 * Usage:
 *     #include "wpl.h"
 *
 *     wpl_misc_args_t args = {0};
 *     args.width = 640; args.height = 480; args.channels = 3;
 *     args.quality = WPL_QUALITY_BALANCE;
 *
 *     wp_encoder_t* enc = wp_encoder_new(pixels, &args);
 *     uint32_t size = 0;
 *     uint8_t* webp = wp_encoder_free(enc, &size);   // caller owns 'webp'
 *     ...
 *     wpl_misc_free(webp);
 *
 * All buffers returned by this library must be released with wpl_misc_free()
 * so that a custom allocator (see wpl_misc_set_allocator()) stays consistent.
 * ------------------------------------------------------------------------ */

#ifndef WPL_H_
#define WPL_H_

#include <stddef.h>
#include <stdint.h>

#ifndef __cplusplus
#include <stdbool.h>
#endif

#ifdef __cplusplus
extern "C" {
#endif

/* Export/visibility decoration for the public entry points. */
#if defined(_WIN32) && defined(WPL_BUILD_SHARED)
#  ifdef WPL_BUILDING
#    define WPL_API __declspec(dllexport)
#  else
#    define WPL_API __declspec(dllimport)
#  endif
#elif defined(__GNUC__) && (__GNUC__ >= 4)
#  define WPL_API __attribute__((visibility("default")))
#else
#  define WPL_API
#endif

/* ------------------------------------------------------------------------
 * Memory allocation
 * ------------------------------------------------------------------------ */

/* Generic callback taking an opaque user pointer. */
typedef void (*pfn_wpl_notify)(void* usd);
/* Same, but returning a status. */
typedef bool (*pfn_wpl_notifyb)(void* usd);
/* Allocator callbacks. `size` is the number of bytes to allocate. */
typedef void* (*pfn_wpl_malloc)(size_t size);
typedef void* (*pfn_wpl_realloc)(void* ptr, size_t size);

typedef struct _wpl_misc_allocator {
    pfn_wpl_malloc  malloc;
    pfn_wpl_realloc realloc;
    pfn_wpl_notify  free;
} wpl_misc_allocator_t;

/* Installs a custom allocator for the whole library, including every
 * allocation performed internally by the WebP codec.
 *
 * Only the first call succeeds: once an allocator is installed it cannot be
 * changed anymore, which keeps allocation and deallocation consistent.
 * The call must happen before any other wpl function is used.
 *
 * `realloc` may be NULL, in which case the library falls back to
 * malloc + memcpy + free.  `free` must not be NULL when `malloc` is given.
 *
 * Returns true when the allocator was installed, false otherwise. */
WPL_API bool wpl_misc_set_allocator(const wpl_misc_allocator_t* alloc);

/* Releases a buffer returned by this library (encoder output, decoder
 * output, ...).  Passing NULL is a no-op. */
WPL_API void wpl_misc_free(void* ptr);

/* Human readable description of the last failure in the calling thread.
 * Never returns NULL; the string is empty when no error was recorded. */
WPL_API const char* wpl_misc_last_error(void);

/* Library version, e.g. "wpl 1.0 (libwebp 1.5.0)". */
WPL_API const char* wpl_misc_version(void);

/* ------------------------------------------------------------------------
 * SIMD capabilities
 * ------------------------------------------------------------------------ */

/* Compile time and run time information about the instruction sets that the
 * library can use.
 *
 * The `compile_*` flags tell which kernels were built into the library, the
 * remaining flags report what the CPU of the running machine supports.  A
 * kernel is only ever used when both are true. */
typedef struct _wpl_simd_info {
    bool compile_sse2;   /* SSE2 kernels were compiled in */
    bool compile_sse41;  /* SSE4.1 kernels were compiled in */
    bool compile_avx2;   /* AVX2 fast paths were compiled in */

    bool sse2;           /* CPU supports SSE2 */
    bool sse3;
    bool ssse3;
    bool sse41;
    bool sse42;
    bool avx;            /* CPU supports AVX and the OS saves YMM state */
    bool avx2;
    bool bmi2;
} wpl_simd_info_t;

/* Fills `info` with the compile time and run time SIMD capabilities.
 * Passing NULL is a no-op. */
WPL_API void wpl_misc_simd_info(wpl_simd_info_t* info);

/* ------------------------------------------------------------------------
 * Quality / pixel layout
 * ------------------------------------------------------------------------ */

/* Encoding quality.  LOSSLESS is bit exact and always wins over the other
 * entries; the remaining levels map onto libwebp's quality factor. */
typedef enum _wpl_misc_quality {
    WPL_QUALITY_LOSSLESS = 0,
    WPL_QUALITY_LOWEST,      /* ~30  */
    WPL_QUALITY_LOW,         /* ~50  */
    WPL_QUALITY_BALANCE,     /* ~70  */
    WPL_QUALITY_HEIGHT,      /* ~85  */
    WPL_QUALITY_HIGHEST,     /* ~95  */
    WPL_QUALITY_CNT
} wpl_misc_quality_e;

/* Convenience alias: HEIGHT is the historical spelling of HIGH. */
#define WPL_QUALITY_HIGH WPL_QUALITY_HEIGHT

/* Pixel layout of a raw image buffer.
 *
 * For encoding, `channels` describes the *input* buffer:
 *     1 -> grayscale (8 bit per sample)
 *     3 -> RGB
 *     4 -> RGBA
 * The samples are tightly packed, row major, no padding.
 *
 * For decoding, `channels` is an *output* field and reports the layout of
 * the returned buffer: 3 (RGB) or 4 (RGBA, when the image has alpha).
 */
typedef struct _wpl_misc_args {
    uint32_t width, height, channels, size;
    wpl_misc_quality_e quality;
    /* `size` is an output field: number of bytes of the produced buffer
     * (compressed size for the encoder, decoded size for the decoder).
     * The compressed payload never exceeds 4 GiB. */
} wpl_misc_args_t;

/* ------------------------------------------------------------------------
 * Encoder
 * ------------------------------------------------------------------------ */

/* Opaque encoder handle. */
typedef struct wp_encoder wp_encoder_t;
/* Spelling alias kept for symmetry with the misc_* naming. */
typedef struct wp_encoder wpl_encoder_t;

/* Advanced encoder options.  `args` carries the mandatory fields
 * (width/height/channels/quality); the remaining members are optional and
 * are zero initialised by the caller. */
typedef struct _wpl_encoder_options {
    wpl_misc_args_t args;

    /* Encoding effort, 0 (fastest) .. 6 (slowest, smallest).  Default 4. */
    int method;
    /* Reserved; this build is single threaded and always reports 0. */
    int thread_level;
    /* Keep the RGB values of fully transparent pixels (lossy mode). */
    bool exact;
    /* Use the sharper (slower) RGB -> YUV conversion. */
    bool sharp_yuv;
    /* When > 0 the encoder tries to land below this many bytes by lowering
     * the quality factor.  0 disables the feature.  The result is a best
     * effort: the encoder never goes below its own minimum size. */
    uint32_t target_size;
} wpl_encoder_options_t;

/* Encodes `pixels` into a WebP bitstream.
 *
 * The pixel buffer must hold width * height * channels bytes and stays owned
 * by the caller; the encoder copies what it needs, so the buffer may be
 * released as soon as this function returns.
 *
 * Returns NULL on failure (invalid arguments, out of memory, encoding
 * error); wpl_misc_last_error() then describes the problem. */
WPL_API wp_encoder_t* wp_encoder_new(const uint8_t* pixels,
                                     const wpl_misc_args_t* args);

/* Same as wp_encoder_new() but with the extended options. */
WPL_API wp_encoder_t* wp_encoder_new_ex(const uint8_t* pixels,
                                        const wpl_encoder_options_t* opts);

/* Releases the encoder and hands the compressed bitstream over to the
 * caller.  `size` (optional) receives the number of bytes.
 *
 * The returned buffer must be released with wpl_misc_free(). */
WPL_API uint8_t* wp_encoder_free(wp_encoder_t* enc, uint32_t* size);

/* ------------------------------------------------------------------------
 * Decoder
 * ------------------------------------------------------------------------ */

/* Opaque decoder handle. */
typedef struct wp_decoder wp_decoder_t;
typedef struct wp_decoder wpl_decoder_t;

/* Advanced decoder options. */
typedef struct _wpl_decoder_options {
    wpl_misc_args_t args;
    /* Requested output layout: 0 = automatic (3 or 4), 1 = grayscale,
     * 3 = RGB, 4 = RGBA.  Values other than 0/1/3/4 are treated as 0. */
    uint32_t out_channels;
} wpl_decoder_options_t;

/* Creates a decoder for a WebP bitstream.  The buffer is *not* copied, so it
 * must stay alive until wp_decoder_free() is called.
 *
 * Returns NULL on failure (invalid data, unsupported format). */
WPL_API wp_decoder_t* wp_decoder_new(const uint8_t* webp, uint32_t size);

/* Decodes the image and releases the decoder.
 *
 * `args` (optional) receives width, height, channels and size of the
 * produced pixel buffer; it may be NULL.  The returned buffer must be
 * released with wpl_misc_free().
 *
 * The number of channels of the result is 4 (RGBA) when the WebP file
 * carries an alpha channel and 3 (RGB) otherwise.  Note that the encoder
 * drops a fully opaque alpha channel, so an RGBA source may well decode
 * into an RGB buffer. */
WPL_API uint8_t* wp_decoder_free(wp_decoder_t* dec, wpl_misc_args_t* args);

/* Same as wp_decoder_free() but with the extended options.  The options are
 * updated in place with the geometry of the decoded image. */
WPL_API uint8_t* wp_decoder_free_ex(wp_decoder_t* dec,
                                    wpl_decoder_options_t* opts);

/* Reads the dimensions of a WebP bitstream without decoding it.
 * Returns true on success. */
WPL_API bool wp_decoder_probe(const uint8_t* webp, uint32_t size,
                               wpl_misc_args_t* args);

#ifdef __cplusplus
}  /* extern "C" */
#endif

#endif  /* WPL_H_ */
