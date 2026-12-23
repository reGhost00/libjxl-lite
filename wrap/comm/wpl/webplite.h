#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
#include <memory>
#endif

#if defined(_WIN32) && defined(WPL_API_STDCALL)
#define WPL_API __stdcall
#else // WPL_API_STDCALL
#define WPL_API
#endif // WPL_API_STDCALL

#ifdef __cplusplus
extern "C" {
#endif // __cplusplus

#pragma region misc
#pragma region misc_alloc

typedef void* (*pfn_wpl_malloc)(size_t size);
typedef void* (*pfn_wpl_realloc)(void* ptr, size_t size);
typedef void (*pfn_wpl_notify)(void* usd);
typedef bool (*pfn_wpl_notifyb)(void* usd);

typedef struct _wpl_allocator {
    pfn_wpl_malloc     malloc;
    pfn_wpl_realloc    realloc;
    pfn_wpl_notify     free;
} wpl_allocator_t;

// 首次调用生效，之后调用返回 false（同 jxlw）；必须在任何 reader/writer 创建前调用
WPL_API bool wpl_set_allocator(const wpl_allocator_t* alloc);
WPL_API void wpl_free(void* ptr);

#pragma endregion misc_alloc
#pragma region misc_log

typedef enum _wpl_log_level : uint32_t {
    WPL_LOG_LEVEL_CRITICAL,
    WPL_LOG_LEVEL_ERROR,
    WPL_LOG_LEVEL_WARNING,
    WPL_LOG_LEVEL_INFO,
    WPL_LOG_LEVEL_DEBUG,
    WPL_LOG_LEVEL_CNT
} wpl_log_level_e;

typedef void (*pfn_wpl_log_handler)(wpl_log_level_e level, const char* message, void* usd);
// 设置日志处理器，NULL 恢复默认（critical/error 打 stderr）
WPL_API void wpl_set_log_handler(pfn_wpl_log_handler handler, void* usd);

#pragma endregion misc_log

// 输入帧：ch 为通道数 1/2/3/4，size 为字节数
// 输出帧：库填充 width/height/ch/size；返回的像素缓冲由调用者用 wpl_free 释放
typedef struct _wpl_frame_info {
    uint32_t width, height, ch, size;
} wpl_frame_info_t;

// 写入文件：data 为 NULL 时创建空文件，返回状态码
// WPL_API int wpl_write_file(const char* path, const uint8_t* data, uint32_t size);

#pragma endregion misc

#pragma region status

typedef enum _wpl_status : uint32_t {
    WPL_STATUS_OK,
    WPL_STATUS_ERR_BAD_ARGUMENT,
    WPL_STATUS_ERR_DECODE_FAILED,
    WPL_STATUS_ERR_ENCODE_FAILED,
    WPL_STATUS_ERR_IO,
    WPL_STATUS_ERR_OPERATION_FAILED,
    WPL_STATUS_ERR_OUT_OF_MEMORY,
    WPL_STATUS_ERR_OUT_OF_RANGE,
    WPL_STATUS_ERR_UNAVAILABLE,
    WPL_STATUS_ERR_UNKNOW_FORMAT,
    WPL_STATUS_ERR_UNSUPPORTED,
    WPL_STATUS_ERR_UNDEFINED,
    WPL_STATUS_CNT
} wpl_status_e;

// 上一次操作的状态码
WPL_API wpl_status_e wpl_get_last_error(void);
// 状态码的短文本名，永不为 NULL
WPL_API const char* wpl_get_status_string(wpl_status_e status);

#pragma endregion status

#pragma region encoder

typedef enum _wpl_quality : uint32_t {
    WPL_QUALITY_LOSSLESS,
    WPL_QUALITY_LOWEST,
    WPL_QUALITY_LOW,
    WPL_QUALITY_DEFAULT,
    WPL_QUALITY_HIGH,
    WPL_QUALITY_HIGHEST,
    WPL_QUALITY_CNT
} wpl_quality_e;

typedef struct _wpl_encoder_config {
    wpl_quality_e quality;   // 有损档位；LOSSLESS 时走无损编码
    uint32_t effort;         // 压缩努力度 0快低 ~ 6慢高，默认 4
    uint32_t duration;        // 动画里每一帧的时长（ms），默认 100，静态图不用
} wpl_encoder_config_t;

typedef struct _wpl_encoder wpl_encoder_t;

// conf 可为 NULL（使用默认配置）
WPL_API wpl_encoder_t* wpl_encoder_new(const wpl_encoder_config_t* conf);
// 收集一帧像素；frame 在调用期间不被修改
WPL_API wpl_status_e wpl_encoder_add_frame(wpl_encoder_t* enc, const uint8_t* frame, const wpl_frame_info_t* info);

WPL_API wpl_encoder_t* wpl_encoder_ref(wpl_encoder_t* enc);
// 释放编码器但不编码（内部用，也供需要丢弃帧的调用者使用）
WPL_API void wpl_encoder_unref(wpl_encoder_t* enc);

// 编码收集到的帧并输出，之后销毁 encoder
// unref_to_blob 返回的缓冲由调用者用 wpl_free 释放，失败返回 NULL
WPL_API wpl_status_e wpl_encoder_unref_to_file(wpl_encoder_t* enc, const char* path);
WPL_API uint8_t* wpl_encoder_unref_to_blob(wpl_encoder_t* enc, uint32_t* size);

#pragma endregion encoder
#pragma region decoder

typedef struct _wpl_decoder wpl_decoder_t;

// 惰性构造：创建时只解析容器（RIFF 头/帧表），不实际解码像素；
// 解码发生在 wpl_decoder_read_frame。失败返回 NULL（查 wpl_get_last_error）
WPL_API wpl_decoder_t* wpl_decoder_new_from_file(const char* path);
WPL_API wpl_decoder_t* wpl_decoder_new_from_blob(const uint8_t* blob, uint32_t size);
// 读取第 idx 帧，idx 超出帧数返回 NULL；info 被填充；返回的缓冲用 wpl_free 释放
WPL_API uint8_t* wpl_decoder_read_frame(wpl_decoder_t* dec, uint32_t idx, wpl_frame_info_t* info);

WPL_API wpl_decoder_t* wpl_decoder_ref(wpl_decoder_t* dec);

// 释放解码器及其缓存
WPL_API void wpl_decoder_unref(wpl_decoder_t* dec);

// 不解码就能拿到的流信息：帧数、每帧时长、画布分辨率、循环次数。
// durations 指向库内部缓冲，在解码器销毁前有效（静态图为 NULL）。
typedef struct _wpl_decoder_info {
    uint32_t width, height;  // 画布分辨率
    uint32_t frames;         // 帧数 静态图为 0
    uint32_t duration;       // 每帧时长（ms），静态图为 0
} wpl_decoder_info_t;

WPL_API void wpl_decoder_query_info(wpl_decoder_t* dec, wpl_decoder_info_t* info);
#pragma endregion decoder

#ifdef __cplusplus
}

namespace wpl {

#pragma region raii_decoder
struct decoder_release {
    void operator()(wpl_decoder_t* dec) const { wpl_decoder_unref(dec); }
};

using decoder_ptr = std::unique_ptr<wpl_decoder_t, decoder_release>;

inline decoder_ptr decoder_new_from_file(const char* path) {
    return decoder_ptr(wpl_decoder_new_from_file(path));
}

inline decoder_ptr decoder_new_from_blob(const uint8_t* blob, uint32_t size) {
    return decoder_ptr(wpl_decoder_new_from_blob(blob, size));
}

// 解码第 idx 帧；返回的缓冲归调用者，用 wpl_free 释放
inline uint8_t* decoder_read_frame(decoder_ptr& dec, uint32_t idx, wpl_frame_info_t* info) {
    return wpl_decoder_read_frame(dec.get(), idx, info);
}
#pragma endregion raii_decoder
#pragma region raii_encoder

struct encoder_release {
    void operator()(wpl_encoder_t* enc) const { wpl_encoder_unref(enc); }
};

using encoder_ptr = std::unique_ptr<wpl_encoder_t, encoder_release>;

inline encoder_ptr encoder_new(const wpl_encoder_config_t* conf) {
    return encoder_ptr(wpl_encoder_new(conf));
}

// 编码到内存：release() 把所有权交给 C API，之后 encoder_ptr 为空
inline uint8_t* encoder_finish_to_blob(encoder_ptr& enc, uint32_t* size) {
    uint8_t* bytes = wpl_encoder_unref_to_blob(enc.release(), size);
    return bytes;  // 归调用者，用 wpl_free 释放
}

// 编码到文件
inline wpl_status_e encoder_finish_to_file(encoder_ptr& enc, const char* path) {
    return wpl_encoder_unref_to_file(enc.release(), path);
}

#pragma endregion raii_encoder

} // namespace wpl
#endif // __cplusplus



/*
1 我更新了胶水代码的接口，请按照新的接口修改 tools
2 我发现代码中有很多重复且无用的声明，应该是之前在其他文件里的向前声明直接复制过来的，例如 dec.c 里：
WebPDecodeRGBInto/WebPDecodeRGBAInto/WebPDecodeARGBInto 系列函数，实现在 4830~4870 左右。但是下面有大量的声明例如 18014/23674/27945...
请重新检查所有函数的位置，像 helper 之类的函数放到文件开头，尽量减少这种没意义的声明，缩减文件体积
3 现在项目里好像还残留着 webp 自己的内存管理例如 WebPMalloc/WebPFree，能否全部换成 wpl_malloc/wpl_free?
*/