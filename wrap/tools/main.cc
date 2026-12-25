/*
 * jxlw.convert - 图片格式转换测试程序
 *
 *   jxlw.convert [options] <input>
 *
 * 命令行模式：
 *   - 输入是 jxl：输出 jpg，多帧的 jxl 每帧一个 jpg 文件
 *   - 输入是 jpg：用 jxlw 读，输出 jxl
 *   - 输入是其它 stb_image 能打开的图片：输出 jxl
 *   - -o 指定的输出路径的后缀名决定输出的格式（.jpg/.jpeg 输出 jpg，.jxl 输出 jxl，
 *     其它后缀名会被换成目标的格式）
 *
 * 图形界面模式（没有命令行参数的时候）：
 *   - 可以预览多张图片，左键拖动图片，右键菜单切换缩放 / 对齐方式
 *   - 保存的时候按照同样的规则转换
 */
#include <algorithm>
#include <atomic>
#include <cctype>
#include <clocale>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>

#include <thread>
#include <utility>
#include <vector>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <shlobj.h>
#else   // _WIN32
#include <cerrno>
#include <dlfcn.h>
#include <fcntl.h>
#include <limits.h>
#include <pwd.h>
#include <pthread.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>
#include <EGL/egl.h>
#endif  // _WIN32
#define GLAD_GL_IMPLEMENTATION
#include "glad.h"
#ifndef _WIN32
#include <GL/glx.h>
#endif // _WIN32
#include <FL/Fl.H>
#include <FL/Fl_Box.H>
#include <FL/Fl_Button.H>
#include <FL/Fl_Choice.H>
#include <FL/Fl_Double_Window.H>
#include <FL/Fl_Flex.H>
#include <FL/Fl_Gl_Window.H>
#include <FL/Fl_Group.H>
#include <FL/Fl_Int_Input.H>
#include <FL/Fl_Menu_Button.H>
#include <FL/Fl_Menu_Window.H>
#include <FL/Fl_RGB_Image.H>
#include <FL/Fl_Slider.H>
#include <FL/Fl_Value_Slider.H>
#include <FL/Fl_Value_Input.H>
#include <FL/fl_draw.H>

#ifndef MAX_PATH
#define MAX_PATH 320
#endif

typedef struct _misc_size {
    uint32_t width, height;
} misc_size_t;

static void* misc_malloc(size_t size);
static void* misc_realloc(void* ptr, size_t size);
static void misc_free(void* ptr);

#define misc_calc_align_size(size) (((size) + 15) & ~15)
#define misc_array_len(arr) (sizeof(arr) / sizeof(arr[0]))

#include "cargs.h"

#define STBIR_MALLOC(size, usd) misc_malloc(size)
#define STBIR_FREE(ptr, usd) misc_free(ptr)
#define STB_IMAGE_RESIZE_STATIC
#define STB_IMAGE_RESIZE_IMPLEMENTATION
#include "stb_image_resize2.h"
#include "tinyfiledialogs.h"

#if defined(JXLW_BUILD_WITH_HOARD)
#include "slim/alloc.h"
#elif defined(JXLW_BUILD_WITH_RPMALLOC)
#include "alloc/rpmalloc.h"
#endif


//
//  编解码的适配层
//
//  默认用 jxlw，编译的时候打开 JXLW_BUILD_WITH_IMGW 就换成 imgw。
//  两个库的接口是一样的，只是名字不一样，所以这里把名字统一一下，
//  下面的代码不用管用的是哪一个。
//
#ifdef JXLW_BUILD_WITH_IMGW
#include "imgw.h"
using codec_allocator_t = imgw_allocator_t;
using codec_codec_format_e = imgw_codec_format_e;
using codec_color_format_e = imgw_color_format_e;
using codec_frame_args_t = imgw_frame_args_t;
using codec_reader_t = imgw_reader_t;
using codec_reader_info_t = imgw_reader_info_t;
using codec_status_e = imgw_status_e;
using codec_writer_t = imgw_writer_t;
using codec_writer_args_t = imgw_writer_args_t;
using codec_writer_quality_e = imgw_writer_quality_e;

typedef enum _codec_format : uint32_t {
    CODEC_FORMAT_UNKNOW,
    CODEC_FORMAT_JPEG,
    CODEC_FORMAT_JXL,
    CODEC_FORMAT_PNG,
    CODEC_FORMAT_QOI,
    CODEC_FORMAT_WEBP,
    CODEC_FORMAT_BMP,
    CODEC_FORMAT_TGA,
    CODEC_FORMAT_CNT
} codec_format_e;

namespace codec_ns = imgw;

#define CODEC_COLOR_FORMAT_RGBA IMGW_COLOR_FORMAT_RGBA
#define CODEC_CODEC_FORMAT_JXL IMGW_CODEC_FORMAT_JXL
#define CODEC_CODEC_FORMAT_JPEG IMGW_CODEC_FORMAT_JPEG
#define CODEC_STATUS_OK IMGW_STATUS_OK
#define CODEC_STATUS_ERR_BAD_ARGUMENT IMGW_STATUS_ERR_BAD_ARGUMENT
#define CODEC_WRITER_QUALITY_LOSSLESS IMGW_WRITER_QUALITY_LOSSLESS

#define codec_free(ptr) imgw_free(ptr)
#define codec_probe(buff, size) ((codec_format_e)imgw_probe(buff, size))
#define codec_misc_set_allocator(alloc) imgw_misc_set_allocator(alloc)
#define codec_reader_query_info(rd, info) imgw_reader_query_info(rd, info)
#define codec_reader_read_frame(rd, idx, args) imgw_reader_read_frame(rd, idx, args)
#define codec_writer_add_frame(wr, args, buff) imgw_writer_add_frame(wr, args, buff)

#define codec_format_support(fmt) (CODEC_FORMAT_UNKNOW != fmt)
#define codec_format_support_multi_frame(fmt) (CODEC_FORMAT_JXL == fmt || CODEC_FORMAT_WEBP == fmt)

static const char* def_open_filters[] = { "*.bmp", "*.jpg", "*.jpeg", "*.jxl", "*.png", "*.qoi", "*.tga", "*.webp" };
static const char* def_save_filters[] = { "*.bmp", "*.jpg", "*.jxl", "*.png", "*.qoi", "*.tga", "*.webp" };
static const char* def_exts[] = { ".bmp", ".jpg", ".jpeg", ".jxl", ".png", ".qoi", ".tga", ".webp" };

#else // JXLW_BUILD_WITH_IMGW
#include "jxlw.h"
using codec_allocator_t = jxlw_allocator_t;
using codec_codec_format_e = jxlw_codec_format_e;
using codec_color_format_e = jxlw_color_format_e;
using codec_frame_args_t = jxlw_frame_args_t;
using codec_reader_t = jxlw_reader_t;
using codec_reader_info_t = jxlw_reader_info_t;
using codec_status_e = jxlw_status_e;
using codec_writer_t = jxlw_writer_t;
using codec_writer_args_t = jxlw_writer_args_t;
using codec_writer_quality_e = jxlw_writer_quality_e;

typedef enum _codec_format : uint32_t {
    CODEC_FORMAT_UNKNOW,
    CODEC_FORMAT_JPEG,
    CODEC_FORMAT_JXL,
    CODEC_FORMAT_CNT
} codec_format_e;

namespace codec_ns = jxlw;

#define CODEC_COLOR_FORMAT_RGBA JXLW_COLOR_FORMAT_RGBA
#define CODEC_CODEC_FORMAT_JXL JXLW_CODEC_FORMAT_JXL
#define CODEC_CODEC_FORMAT_JPEG JXLW_CODEC_FORMAT_JPEG
#define CODEC_STATUS_OK JXLW_STATUS_OK
#define CODEC_STATUS_ERR_BAD_ARGUMENT JXLW_STATUS_ERR_BAD_ARGUMENT
#define CODEC_WRITER_QUALITY_LOSSLESS JXLW_WRITER_QUALITY_LOSSLESS

#define codec_free(ptr) jxlw_free(ptr)
#define codec_probe(buff, size) ((codec_format_e)jxlw_probe(buff, size))
#define codec_misc_set_allocator(alloc) jxlw_misc_set_allocator(alloc)
#define codec_reader_query_info(rd, info) jxlw_reader_query_info(rd, info)
#define codec_reader_read_frame(rd, idx, args) jxlw_reader_read_frame(rd, idx, args)
#define codec_writer_add_frame(wr, args, buff) jxlw_writer_add_frame(wr, args, buff)

#define codec_format_support(fmt) (CODEC_FORMAT_JPEG == fmt || CODEC_FORMAT_JXL == fmt)
#define codec_format_support_multi_frame(fmt) (CODEC_FORMAT_JXL == fmt)

static const char* def_open_filters[] = { "*.jpg", "*.jpeg", "*.jxl" };
static const char* def_save_filters[] = { "*.jpg", "*.jxl" };
static const char* def_exts[] = { ".jpg", ".jpeg", ".jxl" };
#endif // JXLW_BUILD_WITH_IMGW

#define DEF_JXL_MIN_DURATION 10u
#define DEF_JXL_MAX_DURATION 320u

#pragma region misc
#pragma region misc_alloc
#if defined(JXLW_BUILD_WITH_HOARD)
static void misc_pool_init() { (void)hoard_init(); }
static void misc_pool_shutdown() { hoard_shutdown(); }
static void* misc_pool_malloc(size_t size) { return hoard_malloc(size); }
static void* misc_pool_calloc(size_t count, size_t size) { return hoard_calloc(count, size); }
static void* misc_pool_realloc(void* ptr, size_t size) { return hoard_realloc(ptr, size); }
static void misc_pool_free(void* ptr) { hoard_free(ptr); }
#elif defined(JXLW_BUILD_WITH_RPMALLOC)
static void misc_pool_init() { (void)rpmalloc_initialize(NULL); }
static void misc_pool_shutdown() {}
static void* misc_pool_malloc(size_t size) { return rpmalloc(size); }
static void* misc_pool_calloc(size_t count, size_t size) { return rpcalloc(count, size); }
static void* misc_pool_realloc(void* ptr, size_t size) { return rprealloc(ptr, size); }
static void misc_pool_free(void* ptr) { rpfree(ptr); }
#else
static void misc_pool_init() {}
static void misc_pool_shutdown() {}
static void* misc_pool_malloc(size_t size) { return std::malloc(size); }
static void* misc_pool_calloc(size_t count, size_t size) { return std::calloc(count, size); }
static void* misc_pool_realloc(void* ptr, size_t size) { return std::realloc(ptr, size); }
static void misc_pool_free(void* ptr) { std::free(ptr); }
#endif

// 释放用的函数指针，jxlw_free 用的是注册的分配器，和 misc_free 等价
using misc_free_fn = decltype(&misc_free);
using uint8_ptr = std::unique_ptr<uint8_t, misc_free_fn>;
#define uint8_ptr_null uint8_ptr(nullptr, &misc_free)
template<typename T>
auto misc_malloc_wrap(T* ptr) {
    return std::unique_ptr<T, misc_free_fn>(static_cast<T*>(ptr), &misc_free);
}
// jxlw 的分配器表，要先于内存池定义
static codec_allocator_t def_allocator = {
    .malloc = misc_malloc,
    .realloc = misc_realloc,
    .free = misc_free,
};

#ifdef JXLW_DEBUG
#include <map>

// 泄漏检测：记录每一块还没有释放的内存，进程退出的时候报告
static void misc_tracker_track_leak();
static void* misc_tracker_track(void* p, size_t size);
static void* misc_tracker_track_with_init(void* p, size_t size);
static void* misc_tracker_realloc(void* ptr, size_t size);
static void misc_tracker_free(void* ptr);
static decltype(&misc_tracker_track_with_init) misc_alloc_track = misc_tracker_track_with_init;

static std::map<void*, uint64_t> def_tracker_table;
static std::recursive_mutex def_tracker_mtx;

static void misc_tracker_track_leak() {
    const uint32_t cnt = (uint32_t)def_tracker_table.size();
    if (cnt) {
        uint64_t total = 0;
        while (!def_tracker_table.empty()) {
            auto it = def_tracker_table.begin();
            total += it->second;
            std::printf("[wrap] Memory leak: %p %zu bytes\n", it->first, (size_t)it->second);
            misc_pool_free(it->first);
            def_tracker_table.erase(it);
        }
        std::printf("[wrap] Memory leak: %u blocks %zu bytes\n", cnt, (size_t)total);
    }
}

static void* misc_tracker_track(void* p, size_t size) {
    std::lock_guard<std::recursive_mutex> lock(def_tracker_mtx);
    if (p) def_tracker_table[p] = size;
    return p;
}

// 第一次分配的时候注册 atexit，之后就不用再注册了
static void* misc_tracker_track_with_init(void* p, size_t size) {
    std::lock_guard<std::recursive_mutex> lock(def_tracker_mtx);
    std::atexit(misc_tracker_track_leak);
    misc_alloc_track = misc_tracker_track;
    return misc_tracker_track(p, size);
}

static void* misc_tracker_realloc(void* ptr, size_t size) {
    if (!ptr) return misc_alloc_track(misc_pool_malloc(size), size);
    // misc_pool_realloc(ptr, 0) 等价于 free
    if (!size) {
        misc_tracker_free(ptr);
        return nullptr;
    }
    void* p = misc_pool_realloc(ptr, size);
    // 失败的时候旧块还在用，不能从表里删掉
    if (p) {
        std::lock_guard<std::recursive_mutex> lock(def_tracker_mtx);
        def_tracker_table.erase(ptr);
        def_tracker_table[p] = size;
    }
    return p;
}

static void misc_tracker_free(void* ptr) {
    if (!ptr) return;
    std::lock_guard<std::recursive_mutex> lock(def_tracker_mtx);
    auto it = def_tracker_table.find(ptr);
    // 不在表里的指针（重复释放或者别的分配器）直接忽略
    if (it != def_tracker_table.end()) {
        misc_pool_free(it->first);
        def_tracker_table.erase(it);
    }
}
#else   // JXLW_DEBUG
#define misc_alloc_track(ptr, size) ptr
#define misc_tracker_realloc(ptr, size) misc_pool_realloc(ptr, size)
#define misc_tracker_free(ptr) misc_pool_free(ptr)
#endif  // JXLW_DEBUG

// 内存池：所有的内存都从这里分配，jxlw 也用同一个分配器
struct Alloc {
    Alloc(const Alloc&) = delete;
    Alloc& operator=(const Alloc&) = delete;
    Alloc() {
        misc_pool_init();
        codec_misc_set_allocator(&def_allocator);
    }
    ~Alloc() {
        misc_pool_shutdown();
    }
    void* malloc(size_t size) {
        return misc_alloc_track(misc_pool_malloc(size), size);
    }
    void* malloc0(size_t size) {
        return misc_alloc_track(misc_pool_calloc(1, size), size);
    }
    void* realloc(void* ptr, size_t size) {
        return misc_tracker_realloc(ptr, size);
    }

    void free(void* ptr) {
        misc_tracker_free(ptr);
    }
    static Alloc& get_instance() {
        static Alloc inst;
        return inst;
    }
};

static void* misc_malloc(size_t size) {
    return Alloc::get_instance().malloc(size);
}

static void* misc_malloc0(size_t size) {
    return Alloc::get_instance().malloc0(size);
}

static void* misc_realloc(void* ptr, size_t size) {
    return Alloc::get_instance().realloc(ptr, size);
}

static void misc_free(void* ptr) {
    Alloc::get_instance().free(ptr);
}

#define misc_malloc_type(type) static_cast<type*>(misc_malloc(sizeof(type)))
#define misc_malloc0_type(type) static_cast<type*>(misc_malloc0(sizeof(type)))
#pragma endregion misc_alloc
#pragma region misc_platform_specific
#ifdef _WIN32
#define misc_strcasecmp(s1, s2) stricmp(s1, s2)
#define misc_strncasecmp(s1, s2, n) strnicmp(s1, s2, n)

static char* misc_wchar_to_utf8(const wchar_t* wstr, size_t* len) {
    size_t need = WideCharToMultiByte(CP_UTF8, 0, wstr, -1, NULL, 0, NULL, NULL);
    if (need) {
        char* buff = (char*)misc_malloc(misc_calc_align_size(need + 1));
        if (!buff) return nullptr;
        WideCharToMultiByte(CP_UTF8, 0, wstr, -1, buff, need, NULL, NULL);
        buff[need] = '\0';
        if (len) *len = need;
        return buff;
    }
    return nullptr;
}

static wchar_t* misc_utf8_to_wchar(const char* str, size_t* len) {
    size_t need = MultiByteToWideChar(CP_UTF8, 0, str, -1, NULL, 0);
    if (need) [[likely]] {
        wchar_t* buff = (wchar_t*)misc_malloc(misc_calc_align_size((need + 1) * sizeof(wchar_t)));
        if (!buff) return nullptr;
        MultiByteToWideChar(CP_UTF8, 0, str, -1, buff, need);
        buff[need] = L'\0';
        if (len) *len = need;
        return buff;
    }
    return nullptr;
}

static uint8_t* misc_read_file(const char* path, uint32_t* size) {
    auto wp = misc_malloc_wrap(misc_utf8_to_wchar(path, NULL));
    if (!wp) [[unlikely]] return nullptr;

    uint8_t* rev = nullptr;
    HANDLE hwnd = CreateFileW(wp.get(), GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (INVALID_HANDLE_VALUE != hwnd) [[likely]] {
        LARGE_INTEGER need = {};
        if (GetFileSizeEx(hwnd, &need) && 0 < need.QuadPart && UINT32_MAX > need.QuadPart) [[likely]] {
            DWORD got = 0;
            uint8_t* buff = (uint8_t*)misc_malloc((size_t)need.QuadPart);
            if (ReadFile(hwnd, buff, (DWORD)need.QuadPart, &got, NULL) && got) [[likely]] {
                if (size) *size = got;
                rev = buff;
            }
            else
                misc_free(buff);
        }
        CloseHandle(hwnd);
    }
    return rev;
}

static uint8_ptr misc_get_home_path() {
    PWSTR wpath = nullptr;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Documents, 0, NULL, &wpath)) && wpath) {
        char* rev = misc_wchar_to_utf8(wpath, nullptr);
        CoTaskMemFree(wpath);
        if (rev)
            return misc_malloc_wrap((uint8_t*)rev);
        return uint8_ptr_null;
    }
    wchar_t home[MAX_PATH] = {};
    if (GetEnvironmentVariableW(L"USERPROFILE", home, MAX_PATH)) {
        char* rev = misc_wchar_to_utf8(home, nullptr);
        if (rev)
            return misc_malloc_wrap((uint8_t*)rev);
        return uint8_ptr_null;
    }
    return uint8_ptr_null;
}

#else  // _WIN32
#define misc_strcasecmp(s1, s2) strcasecmp(s1, s2)
#define misc_strncasecmp(s1, s2, n) strncasecmp(s1, s2, n)

static uint8_t* misc_read_file(const char* path, uint32_t* size) {
    int fd = open(path, O_RDONLY);
    if (0 > fd) [[unlikely]] return nullptr;
    uint8_t* rev = nullptr;
    struct stat st = {};
    if (0 == fstat(fd, &st) && S_ISREG(st.st_mode) && 0 < st.st_size && UINT32_MAX > (uint64_t)st.st_size) [[likely]] {
        const size_t need = (size_t)st.st_size;
        uint8_t* buff = (uint8_t*)misc_malloc(need);
        if (buff) [[likely]] {
            size_t total = 0;
            while (total < need) {
                const ssize_t got = read(fd, buff + total, need - total);
                if (0 < got) {
                    total += (size_t)got;
                    continue;
                }
                if (0 > got && EINTR == errno) continue;
                break;
            }
            if (total) {
                if (size) *size = (uint32_t)total;
                rev = buff;
            }
            if (!rev)
                misc_free(buff);
        }
    }
    close(fd);
    return rev;
}

static uint8_ptr misc_get_home_path() {
    const char* home = std::getenv("HOME");
    if (!(home && home[0])) {
        const struct passwd* pw = getpwuid(getuid());
        if (pw) home = pw->pw_dir;
    }
    if (!(home && home[0])) return uint8_ptr_null;
    const size_t len = std::strlen(home);
    char* rev = (char*)misc_malloc(misc_calc_align_size(len + 1));
    if (!rev) return uint8_ptr_null;
    std::memcpy(rev, home, len + 1);
    return misc_malloc_wrap((uint8_t*)rev);
}
#endif  // _WIN32

// // 现在用的库能不能写出这种格式
// static bool codec_format_can_write(codec_format_e format) {
// #ifdef JXLW_BUILD_WITH_IMGW
//     return CODEC_FORMAT_UNKNOW != format;
// #else
//     return CODEC_FORMAT_JPEG == format || CODEC_FORMAT_JXL == format;
// #endif
// }

// // 能不能写多帧（动画），别的格式只写第一帧
// static bool codec_format_support_multi_frame(codec_format_e format) {
// #ifdef JXLW_BUILD_WITH_IMGW
//     return CODEC_FORMAT_JXL == format || CODEC_FORMAT_WEBP == format;
// #else
//     return CODEC_FORMAT_JXL == format;
// #endif
// }

// 格式的后缀名（含 '.'），不认识的格式没有后缀名
static const char* codec_format_ext(codec_format_e format) {
    switch (format) {
    case CODEC_FORMAT_JPEG: return ".jpg";
    case CODEC_FORMAT_JXL: return ".jxl";
#ifdef JXLW_BUILD_WITH_IMGW
    case CODEC_FORMAT_PNG: return ".png";
    case CODEC_FORMAT_QOI: return ".qoi";
    case CODEC_FORMAT_WEBP: return ".webp";
    case CODEC_FORMAT_BMP: return ".bmp";
    case CODEC_FORMAT_TGA: return ".tga";
#endif // JXLW_BUILD_WITH_IMGW
    default: return nullptr;
    }
}

// 从后缀名得到格式，认不出来的后缀是 UNKNOW
static codec_format_e codec_format_from_ext(const char* path) {
    if (!path) return CODEC_FORMAT_UNKNOW;
    const char* dot = std::strrchr(path, '.');
    if (!dot) return CODEC_FORMAT_UNKNOW;
    if (!misc_strncasecmp(dot, ".jpg", 4) || !misc_strncasecmp(dot, ".jpeg", 5)) return CODEC_FORMAT_JPEG;
    if (!misc_strncasecmp(dot, ".jxl", 4)) return CODEC_FORMAT_JXL;
#ifdef JXLW_BUILD_WITH_IMGW
    if (!misc_strncasecmp(dot, ".png", 4)) return CODEC_FORMAT_PNG;
    if (!misc_strncasecmp(dot, ".qoi", 4)) return CODEC_FORMAT_QOI;
    if (!misc_strncasecmp(dot, ".webp", 5)) return CODEC_FORMAT_WEBP;
    if (!misc_strncasecmp(dot, ".bmp", 4)) return CODEC_FORMAT_BMP;
    if (!misc_strncasecmp(dot, ".tga", 4)) return CODEC_FORMAT_TGA;
#endif // JXLW_BUILD_WITH_IMGW
    return CODEC_FORMAT_UNKNOW;
}

// 读整个文件 自动释放
static auto misc_read_file_wrap(const char* path, uint32_t* size) {
    return misc_malloc_wrap(misc_read_file(path, size));
}

static bool misc_check_file_support(const char* path) {
    if (!path) [[unlikely]] return false;
    const char* dot = std::strrchr(path, '.');
    if (!dot) return false;
    for (uint32_t i = 0; i < misc_array_len(def_exts); i++) {
        if (!misc_strncasecmp(dot, def_exts[i], 5)) return true;
    }
    return false;
}
#pragma endregion misc_platform_specific
#pragma region misc_path
#define DEF_STR_OVERALLOC 11

typedef struct _misc_path {
    char* path;
    const char* name;
    const char* ext;
    uint32_t alloc, len;
} misc_path_t;

static void misc_path_free(misc_path_t* p) {
    if (!p) return;
    misc_free(p->path);
    misc_free(p);
}

static void misc_path_init(misc_path_t* p, const char* path) {
    p->len = strnlen(path, MAX_PATH);
    p->alloc = misc_calc_align_size(p->len + DEF_STR_OVERALLOC);
    p->path = static_cast<char*>(misc_malloc0(p->alloc));
    std::memcpy(p->path, path, p->len);
    // 在拷贝里找：name / ext 必须指向 p->path，传入的原字符串之后可能已经释放
    const char* slash = std::strrchr(p->path, '/');
#ifdef _WIN32
    const char* bslash = std::strrchr(p->path, '\\');
    if (bslash && (!slash || bslash > slash)) slash = bslash;
#endif
    p->name = slash ? slash + 1 : p->path;

    const char* dot = std::strrchr(p->name, '.');
    p->ext = dot && dot != p->name ? dot : p->path + p->len;
}

static misc_path_t* misc_path_new(const char* path) {
    if (!path) return nullptr;
    misc_path_t* p = misc_malloc_type(misc_path_t);
    misc_path_init(p, path);
    return p;
}

static misc_path_t* misc_path_copy(const misc_path_t* src) {
    if (!src) return nullptr;
    misc_path_t* p = misc_malloc_type(misc_path_t);
    p->path = static_cast<char*>(misc_malloc0(src->alloc));
    std::memcpy(p->path, src->path, src->len);
    p->name = p->path + (src->name - src->path);
    p->ext = p->path + (src->ext - src->path);
    p->len = src->len;
    p->alloc = src->alloc;
    return p;
}

class misc_path_ptr {
    misc_path_t* ptr = nullptr;
public:
    ~misc_path_ptr() { misc_path_free(ptr); }
    misc_path_ptr(const char* path) : ptr(misc_path_new(path)) {};
    misc_path_ptr(const misc_path_ptr& src) : ptr(misc_path_copy(src.get())) {};
    misc_path_ptr(misc_path_ptr&& src) noexcept : ptr(src.ptr) {
        src.ptr = nullptr;
    };
    misc_path_ptr& operator=(misc_path_ptr&& src) noexcept {
        if (this != &src) {
            misc_path_free(ptr);
            ptr = src.ptr;
            src.ptr = nullptr;
        }
        return *this;
    }

    misc_path_t* get() const noexcept { return ptr; }
    misc_path_t* operator->() const noexcept { return ptr; }
    explicit operator bool() const noexcept { return nullptr != ptr; }
};

class misc_string_ptr {
    char* str = nullptr;
    uint32_t len = 0;
    uint32_t alloc = 0;
public:
    ~misc_string_ptr() { misc_free(str); }
    misc_string_ptr(const char* src) {
        len = strnlen(src, MAX_PATH);
        alloc = misc_calc_align_size(len + DEF_STR_OVERALLOC);
        str = static_cast<char*>(misc_malloc0(alloc));
        std::memcpy(str, src, len);
    };
    misc_string_ptr(const misc_string_ptr& src) : len(src.len), alloc(src.alloc) {
        str = static_cast<char*>(misc_malloc0(alloc));
        std::memcpy(str, src.str, len);
    };
    misc_string_ptr(misc_string_ptr&& src) noexcept : str(src.str), len(src.len), alloc(src.alloc) {
        src.str = nullptr;
    };
    misc_string_ptr& operator=(misc_string_ptr&& src) noexcept {
        if (this != &src) {
            misc_free(str);
            str = src.str;
            len = src.len;
            alloc = src.alloc;
            src.str = nullptr;
        }
        return *this;
    }

    char* get() const noexcept { return str; }
    char* operator->() const noexcept { return str; }
    explicit operator bool() const noexcept { return len && str; }
};

#pragma endregion misc_path
#pragma region misc_args
typedef struct _misc_args {
    misc_path_t *input, *output;
    codec_writer_quality_e quality;
    uint32_t duration;
    bool output_auto;
} misc_args_t;

static void misc_args_free(misc_args_t* args) {
    if (!args) return;
    misc_path_free(args->input);
    misc_path_free(args->output);
    misc_free(args);
}

static misc_args_t* misc_args_new(const char* input, const char* output, codec_writer_quality_e quality, uint32_t duration) {
    if (!input || (output && !misc_check_file_support(output))) [[unlikely]] return nullptr;
    misc_args_t* args = misc_malloc_type(misc_args_t);
    args->input = misc_path_new(input);
    if (!output) {
        char buff[MAX_PATH];
        uint32_t len = args->input->ext - args->input->path;
        memcpy(buff, input, len);
        if (misc_strncasecmp(args->input->ext, ".jxl", 5))
            memcpy(buff + len, ".jxl", 5);
        else
            memcpy(buff + len, ".jpg", 5);
        args->output = misc_path_new(buff);
    }
    else
        args->output = misc_path_new(output);
    args->quality = quality;
    args->duration = duration;
    return args;
}
#pragma endregion misc_args

// 质量：0 是无损，5 是最好
static const char* const def_quality_names[] = { "lossless", "lowest", "low", "normal", "height", "highest" };

static void misc_print_usage(const char* prog, const cag_option* opts, size_t cnt, FILE* dest) {
    fprintf(dest, "Usage: %s [options] <input>\n", prog);
#ifdef JXLW_BUILD_WITH_IMGW
    fprintf(dest, "Input/Output: jpg/jxl/png/bmp/tga/webp/qoi\n\n");
#else
    fprintf(dest, "Input: jpg/jxl/png/bmp/tga; Output: jxl/jpg\n\n");
#endif
    fprintf(dest, "Options:\n");
    cag_option_print(opts, cnt, dest);
    fprintf(dest, "Without any argument the graphical window is opened.\n");
}

#pragma endregion // misc
#pragma region convert
#pragma region convert_frame

static std::mutex def_convert_mtx;

typedef struct _convert_frame_args {
    codec_color_format_e format;
    codec_writer_quality_e quality;
    uint32_t duration;
} convert_frame_args_t;

typedef struct _convert_args {
    char* path;
    codec_writer_quality_e quality;
    uint32_t duration;
} convert_args_t;

typedef struct _convert_worker_args convert_worker_args_t;
typedef void (*pfn_convert_worker_notify)(convert_worker_args_t* args, bool succ, void* usd);
typedef struct _convert_worker_args {
    union {
        codec_writer_quality_e quality;
        bool succ;
    };
    uint32_t duration;
    char* path;
    pfn_convert_worker_notify notify;
    void* usd;
} convert_worker_args_t;

static void convert_worker_args_free(convert_worker_args_t* args) {
    if (!args) return;
    misc_free(args->path);
    misc_free(args);
}

static convert_worker_args_t* convert_worker_args_new(codec_writer_quality_e quality, uint32_t duration, const char* path, pfn_convert_worker_notify notify, void* usd) {
    convert_worker_args_t* p = misc_malloc_type(convert_worker_args_t);
    const size_t len = strnlen(path, MAX_PATH);
    p->path = static_cast<char*>(misc_malloc0(misc_calc_align_size(len + 1)));
    std::memcpy(p->path, path, len);
    p->quality = quality;
    p->duration = duration;
    p->notify = notify;
    p->usd = usd;
    return p;
}

typedef struct _convert_frame {
    uint8_t* pixs;
    codec_color_format_e format;
    uint32_t width, height, size;
} convert_frame_t;

static void convert_frame_free(convert_frame_t* fs, uint32_t cnt) {
    for (uint32_t i = 0; i < cnt; i++)
        misc_free(fs[i].pixs);
    misc_free(fs);
}

//
//  从 blob 中解码
//  @buff 输入数据
//  @size 输入数据大小
//  @cnt [out] 帧数量
static convert_frame_t* convert_frame_read_jxl_from_buff(const uint8_t* buff, uint32_t size, uint32_t* cnt) {
    if (!(buff && size && cnt)) return nullptr;
    codec_reader_info_t rinfo = {};
    auto rd = codec_ns::reader_new_from_blob(buff, size);
    if (!rd || !codec_reader_query_info(rd.get(), &rinfo) || !rinfo.frames)
        return nullptr;
    uint32_t read = 0;
    convert_frame_t* fs = (convert_frame_t*)misc_malloc0(sizeof(convert_frame_t) * rinfo.frames);
    for (uint32_t i = 0; i < rinfo.frames; i++) {
        codec_frame_args_t farg = {};
        fs[read].pixs = codec_reader_read_frame(rd.get(), i, &farg);
        if (fs[read].pixs && farg.width && farg.height) {
            fs[read].format = rinfo.color;
            fs[read].width = farg.width;
            fs[read].height = farg.height;
            fs[read].size = farg.size;
            read++;
            continue;
        }
        misc_free(fs[read].pixs);
    }
    if (read) {
        *cnt = read;
        return fs;
    }
    misc_free(fs);
    return nullptr;
}

//
//  统一的解码入口：把码流里的所有帧都读出来
//  @buff 输入数据
//  @size 输入数据大小
//  @cnt [out] 帧数量
#ifdef JXLW_BUILD_WITH_IMGW
#define convert_frame_read_all_from_buff(buff, size, cnt) convert_frame_read_jxl_from_buff(buff, size, cnt)
#else

static convert_frame_t* convert_frame_read_jpg_from_buff(const uint8_t* buff, uint32_t size) {
    if (!(buff && size)) return nullptr;
    codec_reader_info_t rinfo = {};
    auto rd = codec_ns::reader_new_from_blob(buff, size);
    if (!rd || !codec_reader_query_info(rd.get(), &rinfo) || !rinfo.frames)
        return nullptr;
    codec_frame_args_t farg = {};
    uint8_t* pixs = codec_reader_read_frame(rd.get(), 0, &farg);
    if (pixs && farg.width && farg.height) {
        convert_frame_t* fs = misc_malloc_type(convert_frame_t);
        fs->pixs = pixs;
        fs->format = rinfo.color;
        fs->width = farg.width;
        fs->height = farg.height;
        fs->size = farg.size;
        return fs;
    }
    misc_free(pixs);
    return nullptr;
}

// jxlw 只能读 jpg 和 jxl，其它的格式用 stb_image 读
static convert_frame_t* convert_frame_read_all_from_buff(const uint8_t* buff, uint32_t size, uint32_t* cnt) {
    if (!(buff && size && cnt)) return nullptr;
    const codec_format_e type = codec_probe(buff, size);
    if (CODEC_FORMAT_JXL != type) {
        *cnt = 1;
        return convert_frame_read_jpg_from_buff(buff, size);
    }
    return convert_frame_read_jxl_from_buff(buff, size, cnt);
}
#endif

//
//  注意：需要保证所有帧格式一致
//  只有 jxl 和 webp 能写多帧，别的格式只写第一帧
static bool convert_frame_write_to(const convert_frame_args_t* args, const convert_frame_t* fs, misc_path_t* tar, uint32_t cnt, codec_format_e format) {
    if (!(args && fs && tar && cnt && codec_format_support(format))) [[unlikely]] return false;
    // 目标路径的后缀名跟着格式走
    const char* ext = codec_format_ext(format);
    if (ext) std::memcpy((void*)tar->ext, ext, std::strlen(ext) + 1);
    codec_writer_args_t warg = {
        .format = args->format,
        .codec = (codec_codec_format_e)format,
        .quality = args->quality,
        .duration = args->duration
    };
    auto wr = codec_ns::writer_new(&warg);
    if (wr) {
        uint32_t write = 0;
        for (uint32_t i = 0; i < cnt; i++) {
            codec_frame_args_t farg = {
                .width = fs[i].width,
                .height = fs[i].height,
                .ch = 1 + (uint32_t)fs[i].format,
                .size = fs[i].size
            };
            if (codec_writer_add_frame(wr.get(), &farg, fs[i].pixs)) {
                fprintf(stderr, "cannot add the frame %u\n", i);
                continue;
            }
            write++;
            // 只有 jxl 和 webp 支持多帧
            if (!codec_format_support_multi_frame(format)) break;
        }
        return write && !codec_ns::writer_finish_to_file(wr, tar->path);
    }
    return false;
}

//
//  把一帧转换成目标格式，并居中裁剪 / 填充到目标尺寸
//  目标比源小：裁剪（cover）；目标比源大：填充，填充的部分是透明的（contain）
//
static convert_frame_t* convert_frame_fit(const convert_frame_t* src, codec_color_format_e format, uint32_t width, uint32_t height) {
    if (!(src && src->pixs && src->width && src->height && width && height)) return nullptr;
    const uint32_t sch = 1 + (uint32_t)src->format, dch = 1 + (uint32_t)format;
    if (4 < sch || 4 < dch) return nullptr;
    const uint64_t bytes = (uint64_t)width * height * dch;
    if (UINT32_MAX < bytes) return nullptr;
    // 清零：填充的部分保持透明
    uint8_t* pixs = static_cast<uint8_t*>(misc_malloc0((size_t)bytes));
    if (!pixs) return nullptr;

    const int64_t ox = ((int64_t)src->width - width) / 2, oy = ((int64_t)src->height - height) / 2;
    for (uint32_t y = 0; y < height; y++) {
        const int64_t sy = (int64_t)y + oy;
        if (0 > sy || (int64_t)src->height <= sy) continue;
        const uint8_t* row = src->pixs + (size_t)sy * src->width * sch;
        uint8_t* dst = pixs + (size_t)y * width * dch;
        for (uint32_t x = 0; x < width; x++, dst += dch) {
            const int64_t sx = (int64_t)x + ox;
            if (0 > sx || (int64_t)src->width <= sx) continue;
            const uint8_t* s = row + (size_t)sx * sch;
            const uint8_t gray = 3 <= sch ? (uint8_t)((s[0] + s[1] + s[2]) / 3) : s[0];
            const uint8_t alpha = (2 == sch || 4 == sch) ? s[sch - 1] : 255;
            dst[0] = 3 > dch ? gray : s[0];
            if (2 <= dch) dst[1] = 3 <= sch ? s[1] : s[0];
            if (3 <= dch) dst[2] = 3 <= sch ? s[2] : s[0];
            if (4 <= dch) dst[3] = alpha;
        }
    }

    convert_frame_t* fs = misc_malloc_type(convert_frame_t);
    fs->pixs = pixs;
    fs->format = format;
    fs->width = width;
    fs->height = height;
    fs->size = (uint32_t)bytes;
    return fs;
}

#pragma endregion convert_frame
#pragma region convert_image
// 一帧图像和它的来源路径，窗口里每一帧一个 image_t
typedef struct _convert_image {
    convert_frame_t frame;
    misc_path_t path;
} convert_image_t;

static void convert_image_free(convert_image_t* img) {
    if (!img) return;
    // frame 和 path 都是内嵌的结构体，只能释放它们自己的缓冲区
    codec_free(img->frame.pixs);
    misc_free(img->path.path);
    misc_free(img);
}

static convert_image_t* convert_image_new_take(uint8_t* pixs, const codec_frame_args_t* size, codec_color_format_e format, const char* path) {
    convert_image_t* img = misc_malloc_type(convert_image_t);
    misc_path_init(&img->path, path);
    img->frame.pixs = pixs;
    img->frame.format = format;
    img->frame.width = size->width;
    img->frame.height = size->height;
    img->frame.size = size->size;
    return img;
}

static convert_image_t** convert_image_new(const char* path, uint32_t* count) {
    if (!(path && count)) return nullptr;
    uint32_t size = 0;
    auto raw = misc_read_file_wrap(path, &size);
    if (!(raw && size && UINT32_MAX > size)) {
        fprintf(stderr, "cannot read %s\n", path);
        return nullptr;
    }

    // 所有的格式都走同一个入口，动画的每一帧都是一个 image
    uint32_t cnt = 0;
    convert_frame_t* fs = convert_frame_read_all_from_buff(raw.get(), size, &cnt);
    if (!fs || !cnt) return nullptr;
    convert_image_t** imgs = static_cast<convert_image_t**>(misc_malloc0(sizeof(convert_image_t*) * cnt));
    for (uint32_t i = 0; i < cnt; i++) {
        imgs[i] = misc_malloc_type(convert_image_t);
        std::memcpy(imgs[i], fs + i, sizeof(convert_frame_t));
        misc_path_init(&imgs[i]->path, path);
    }
    *count = cnt;
    misc_free(fs);  // 注意 imgs 里有弱指针
    return imgs;
}

#pragma region convert_image_loader
#define DEF_IMAGE_LOADER_MIN_THREAD 4u

typedef enum _convert_image_mode : uint32_t {
    E_CONVERT_IMAGE_MODE_NONE,  // 使用原始分辨率显示，可以通过按住鼠标左键拖动视口，但不要将视口拖出图片范围。
    E_CONVERT_IMAGE_MODE_COVER, // background: center / cover; 可以通过按住鼠标左键在长轴方向拖动，以便观察被裁剪部分。
    E_CONVERT_IMAGE_MODE_CONTAIN,  // background: center / contain; 不能拖动
    E_CONVERT_IMAGE_MODE_CNT
} convert_image_mode_e;

class convert_image_ptr {
    convert_image_t* ptr = nullptr;
public:
    ~convert_image_ptr() { convert_image_free(ptr); }
    convert_image_ptr(convert_image_t* src) : ptr(src) {}
    convert_image_ptr(const convert_image_ptr&) = delete;
    convert_image_ptr& operator=(const convert_image_ptr&) = delete;
    convert_image_ptr(convert_image_ptr&& src) noexcept : ptr(src.ptr) {
        src.ptr = nullptr;
    }
    convert_image_ptr& operator=(convert_image_ptr&& src) noexcept {
        if (this != &src) {
            convert_image_free(ptr);
            ptr = src.ptr;
            src.ptr = nullptr;
        }
        return *this;
    }
    convert_image_t* get() const noexcept { return ptr; }
    uint8_t* get_pixels() const noexcept { return ptr->frame.pixs; }
    convert_image_t* operator->() const noexcept { return ptr; }
    explicit operator bool() const noexcept { return nullptr != ptr; }
};

class convert_image_loader {
    std::mutex mtx;
    // 每个输入路径对应一个槽位，多线程写不同的槽位，最后按输入顺序拼接
    std::vector<std::vector<convert_image_ptr>> res;
    const std::vector<misc_string_ptr>* pts = nullptr;
    std::vector<std::thread> workers;
    std::atomic_uint_fast32_t idx = 0;
    void worker_task() {
        uint32_t ti, cnt = 0;
        while (idx < pts->size()) {
            ti = idx++;

            convert_image_t** imgs = convert_image_new(pts->at(ti).get(), &cnt);

            if (imgs && cnt) {
                std::lock_guard<std::mutex> lock(mtx);
                auto& slot = res[ti];
                slot.reserve(cnt);
                for (uint32_t i = 0; i < cnt; i++)
                    slot.emplace_back(imgs[i]);
                misc_free(imgs);// 内容移动到 res，仅释放容器
            }
        }
    }
public:
    explicit convert_image_loader(const std::vector<misc_string_ptr>* paths) : res(paths->size()), pts(paths) {}
    ~convert_image_loader() {
        idx = ~0u;
        for (auto& w : workers) {
            if (w.joinable()) w.join();
        }
    }
    convert_image_loader(const convert_image_loader&) = delete;
    convert_image_loader& operator=(const convert_image_loader&) = delete;
    std::vector<convert_image_ptr> finish() {
        uint32_t cnt = std::min((uint32_t)pts->size(), std::max(DEF_IMAGE_LOADER_MIN_THREAD, std::thread::hardware_concurrency()));
        for (uint32_t i = 0; i < cnt; i++) {
            try {
                workers.emplace_back(&convert_image_loader::worker_task, this);
            }
            catch (...) {
                break;  // 线程建不出来就少用几个：已经建好的线程会把剩下的文件处理完
            }
        }

        for (auto& w : workers) {
            if (w.joinable()) w.join();
        }

        size_t total = 0;
        for (const auto& slot : res) total += slot.size();
        std::vector<convert_image_ptr> out;
        out.reserve(total);
        for (auto& slot : res) {
            for (auto& img : slot)
                out.emplace_back(std::move(img));
        }
        return out;
    }
};

static std::vector<convert_image_ptr> convert_image_new_all(const std::vector<misc_string_ptr>& paths) {
    if (DEF_IMAGE_LOADER_MIN_THREAD < paths.size()) {
        std::lock_guard<std::mutex> lock(def_convert_mtx);
        convert_image_loader loader(&paths);
        return loader.finish();
    }
    std::vector<convert_image_ptr> res;
    for (const auto& p : paths) {
        uint32_t cnt = 0;
        convert_image_t** imgs = convert_image_new(p.get(), &cnt);
        if (imgs && cnt) {
            for (uint32_t i = 0; i < cnt; i++)
                res.emplace_back(imgs[i]);
            misc_free(imgs);// 内容移动到 res，仅释放容器
        }
    }
    return res;
}

static std::vector<convert_image_ptr> convert_image_cover_center(const std::vector<convert_image_ptr>& imgs) {
    if (imgs.empty()) return {};
    codec_frame_args_t size = { ~0u, ~0u };
    std::vector<convert_image_ptr> rev;
    for (const auto& img : imgs) {
        if (size.width > img->frame.width) size.width = img->frame.width;
        if (size.height > img->frame.height) size.height = img->frame.height;
    }

    // 目标一律 RGBA：缓冲区的分配、行步长和声明的格式必须一致，
    // 否则编码器按 4 通道读的时候，行与行之间会逐行错开
    const uint64_t bytes = (uint64_t)size.width * size.height * 4ul;
    if (UINT32_MAX < bytes) return {};
    size.size = (uint32_t)bytes;
    const uint32_t dr = size.width * 4u;

    rev.reserve(imgs.size());
    for (const auto& img : imgs) {
        const uint32_t sch = (uint32_t)img->frame.format + 1;
        if (!img->frame.pixs || !img->frame.width || !img->frame.height || 4 < sch) {
            fprintf(stderr, "cannot fit the frame %s\n", img->path.name);
            return {};
        }
        uint8_t* pixs = static_cast<uint8_t*>(misc_malloc0((size_t)bytes));
        if (!pixs) return {};

        // 目标是所有帧的最小值：源不会比目标小，偏移不会下溢，x + size.width <= 源宽度
        const uint32_t x = (img->frame.width - size.width) / 2;
        const uint32_t y = (img->frame.height - size.height) / 2;
        const size_t sr = (size_t)img->frame.width * sch;

        for (uint32_t i = 0; i < size.height; i++) {
            const uint8_t* src = img->frame.pixs + (size_t)(y + i) * sr + (size_t)x * sch;
            uint8_t* dst = pixs + (size_t)i * dr;
            for (uint32_t j = 0; j < size.width; j++, src += sch, dst += 4) {
                // 展开成 RGBA：灰度复制到三个通道，没有 alpha 的补不透明
                dst[0] = src[0];
                dst[1] = 3 <= sch ? src[1] : src[0];
                dst[2] = 3 <= sch ? src[2] : src[0];
                dst[3] = (2 == sch || 4 == sch) ? src[sch - 1] : 255;
            }
        }
        rev.emplace_back(convert_image_new_take(pixs, &size, CODEC_COLOR_FORMAT_RGBA, img->path.path));
    }
    return rev;
}

//
//  把所有帧用透明色填充到最大尺寸（contain / center），格式统一成 RGBA
//  目标尺寸取所有帧的最大值，所以任何一帧都只会被填充，不会被裁剪
static std::vector<convert_image_ptr> convert_image_contain_center(const std::vector<convert_image_ptr>& imgs) {
    if (imgs.empty()) return {};
    codec_frame_args_t size = { 0 };
    std::vector<convert_image_ptr> rev;
    for (const auto& img : imgs) {
        if (size.width < img->frame.width) size.width = img->frame.width;
        if (size.height < img->frame.height) size.height = img->frame.height;
    }

    // 目标一律 RGBA：缓冲区的分配、行步长和声明的格式必须一致，
    // 否则编码器按 4 通道读的时候，行与行之间会逐行错开
    const uint64_t bytes = (uint64_t)size.width * size.height * 4ul;
    if (UINT32_MAX < bytes) return {};
    size.size = (uint32_t)bytes;
    const uint32_t dr = size.width * 4u;

    rev.reserve(imgs.size());
    for (const auto& img : imgs) {
        const uint32_t sch = (uint32_t)img->frame.format + 1;
        if (!img->frame.pixs || !img->frame.width || !img->frame.height || 4 < sch) {
            fprintf(stderr, "cannot fit the frame %s\n", img->path.name);
            return {};
        }
        // 清零：填充的部分保持透明
        uint8_t* pixs = static_cast<uint8_t*>(misc_malloc0((size_t)bytes));

        // 目标是所有帧的最大值：源不会比目标大，偏移不会下溢
        const uint32_t x = (size.width - img->frame.width) / 2;
        const uint32_t y = (size.height - img->frame.height) / 2;
        const uint32_t sr = img->frame.width * sch;

        for (uint32_t i = 0; i < img->frame.height; i++) {
            const uint8_t* src = img->frame.pixs + i * sr;
            uint8_t* dst = pixs + (y + i) * dr + x * 4;
            for (uint32_t j = 0; j < img->frame.width; j++, src += sch, dst += 4) {
                // 展开成 RGBA：灰度复制到三个通道，没有 alpha 的补不透明
                dst[0] = src[0];
                dst[1] = 3 <= sch ? src[1] : src[0];
                dst[2] = 3 <= sch ? src[2] : src[0];
                dst[3] = (2 == sch || 4 == sch) ? src[sch - 1] : 255;
            }
        }
        rev.emplace_back(convert_image_new_take(pixs, &size, CODEC_COLOR_FORMAT_RGBA, img->path.path));
    }
    return rev;
}

static bool convert_image_write_to_jpg(const convert_image_ptr& img, const convert_args_t* args) {
    const char* dot = strrchr(args->path, '.');
    if (!dot || (misc_strncasecmp(dot, ".jpg", 4) && misc_strncasecmp(dot, ".jpeg", 5))) return false;
    codec_writer_args_t warg = {
        .format = img->frame.format,
        .codec = CODEC_CODEC_FORMAT_JPEG,
        .quality = args->quality
    };
    codec_frame_args_t farg = {
        .width = img->frame.width,
        .height = img->frame.height,
        .ch = 1 + img->frame.format,
        .size = img->frame.size,
    };
    auto wr = codec_ns::writer_new(&warg);
    if (wr && codec_writer_add_frame(wr.get(), &farg, img.get_pixels()))
        return codec_ns::writer_finish_to_file(wr, args->path);
    return false;
}

static bool convert_image_write_to_jxl_core(const std::vector<convert_image_ptr>& imgs, const convert_args_t* args) {
    if (imgs.empty() || !args) return false;
    const char* dot = strrchr(args->path, '.');
    if (!dot || misc_strncasecmp(dot, ".jxl", 4)) return false;
    codec_writer_args_t warg = {
        .format = imgs[0]->frame.format,
        .codec = CODEC_CODEC_FORMAT_JXL,
        .quality = args->quality,
        .duration = args->duration
    };
    auto wr = codec_ns::writer_new(&warg);
    if (wr) {
        uint32_t write = 0;
        for (const auto& fs : imgs) {
            codec_frame_args_t farg = {
                .width = fs->frame.width,
                .height = fs->frame.height,
                .ch = 1 + fs->frame.format,
                .size = fs->frame.size,
            };
            if (codec_writer_add_frame(wr.get(), &farg, fs.get_pixels())) {
                fprintf(stderr, "cannot add the frame %s\n", fs->path.name);
                continue;
            }
            write++;
        }
        return write && !codec_ns::writer_finish_to_file(wr, args->path);
    }
    return false;
}

static bool convert_image_write_to_jxl(const std::vector<convert_image_ptr>& imgs, convert_image_mode_e mode, const convert_args_t* args) {
    if (imgs.empty() || !args) return false;
    struct _frame_format {
        codec_color_format_e format;
        uint32_t width, height;
    } format = {
        imgs[0]->frame.format,
        imgs[0]->frame.width,
        imgs[0]->frame.height
    };
    bool different = std::ranges::any_of(imgs, [&](const convert_image_ptr& img) {
        return memcmp(&format, &img->frame, sizeof(format));
    });
    if (different && mode) {
        if (E_CONVERT_IMAGE_MODE_COVER == mode)
            return convert_image_write_to_jxl_core(convert_image_cover_center(imgs), args);
        return convert_image_write_to_jxl_core(convert_image_contain_center(imgs), args);
    }
    return !different && convert_image_write_to_jxl_core(imgs, args);
}

//
//  把所有帧等比放大到最大的那张图片的画布里（background: contain / center 100%），格式统一成 RGBA
//  画布取所有帧的最大宽高：每一帧按 contain 等比放大到刚好贴住画布的一条边，再居中，空白处透明
static void convert_image_contain_center(const std::vector<convert_image_ptr>* imgs, std::vector<convert_image_ptr>* dst) {
    if (imgs->empty()) return;
    codec_frame_args_t size = { 0 };
    for (const auto& img : *imgs) {
        if (size.width < img->frame.width) size.width = img->frame.width;
        if (size.height < img->frame.height) size.height = img->frame.height;
    }

    // 目标一律 RGBA：缓冲区的分配、行步长和声明的格式必须一致，
    // 否则编码器按 4 通道读的时候，行与行之间会逐行错开
    const uint64_t bytes = (uint64_t)size.width * size.height * 4ul;
    if (UINT32_MAX < bytes) return;
    size.size = (uint32_t)bytes;
    const uint32_t dr = size.width * 4u;

    dst->reserve(imgs->size());
    for (const auto& img : *imgs) {
        const uint32_t sch = (uint32_t)img->frame.format + 1;
        if (!img->frame.pixs || !img->frame.width || !img->frame.height || 4 < sch) {
            fprintf(stderr, "cannot fit the frame %s\n", img->path.name);
            return;
        }
        // contain：等比放大到刚好贴住画布的一条边（源不会比画布大，比例 >= 1）
        const double sx = (double)size.width / img->frame.width, sy = (double)size.height / img->frame.height;
        const double scale = sx < sy ? sx : sy;
        uint32_t tw = (uint32_t)(img->frame.width * scale + 0.5), th = (uint32_t)(img->frame.height * scale + 0.5);
        if (!tw) tw = 1;
        if (!th) th = 1;
        if (size.width < tw) tw = size.width;
        if (size.height < th) th = size.height;

        // 清零：填充的部分保持透明
        uint8_t* pixs = static_cast<uint8_t*>(misc_malloc0((size_t)bytes));
        if (!pixs) return;
        const uint32_t x = (size.width - tw) / 2, y = (size.height - th) / 2;
        uint8_t* out = pixs + (size_t)y * dr + (size_t)x * 4;

        // 先展开成 RGBA：灰度复制到三个通道，没有 alpha 的补不透明
        const size_t sbytes = (size_t)img->frame.width * img->frame.height * 4;
        uint8_t* src = static_cast<uint8_t*>(misc_malloc(sbytes));
        if (!src) {
            misc_free(pixs);
            return;
        }
        const uint32_t sr = img->frame.width * sch;
        for (uint32_t i = 0; i < img->frame.height; i++) {
            const uint8_t* s = img->frame.pixs + (size_t)i * sr;
            uint8_t* d = src + (size_t)i * img->frame.width * 4;
            for (uint32_t j = 0; j < img->frame.width; j++, s += sch, d += 4) {
                d[0] = s[0];
                d[1] = 3 <= sch ? s[1] : s[0];
                d[2] = 3 <= sch ? s[2] : s[0];
                d[3] = (2 == sch || 4 == sch) ? s[sch - 1] : 255;
            }
        }
        if (tw == img->frame.width && th == img->frame.height) {
            // 已经是最大尺寸：直接搬进画布
            for (uint32_t i = 0; i < th; i++)
                std::memcpy(out + (size_t)i * dr, src + (size_t)i * tw * 4, (size_t)tw * 4);
        }
        else if (!stbir_resize_uint8_srgb(src, (int)img->frame.width, (int)img->frame.height, 0,
                                          out, (int)tw, (int)th, (stbir_int64)dr, STBIR_RGBA)) {
            fprintf(stderr, "cannot resize the frame %s\n", img->path.name);
            misc_free(src);
            misc_free(pixs);
            return;
        }
        misc_free(src);
        dst->emplace_back(convert_image_new_take(pixs, &size, CODEC_COLOR_FORMAT_RGBA, img->path.path));
    }
}

// 保存当前这一帧
static void convert_image_to_codec(const convert_image_ptr& img, convert_worker_args_t* args, codec_format_e format) {
    convert_frame_t frame = img->frame;
    std::thread([=]() {
        codec_writer_args_t warg = {
            .format = frame.format,
            .codec = (codec_codec_format_e)format,
            .quality = args->quality,
            .duration = args->duration
        };
        codec_frame_args_t farg = {
            .width = frame.width,
            .height = frame.height,
            .ch = 1 + frame.format,
            .size = frame.size
        };
        try {
            auto wr = codec_ns::writer_new(&warg);
            bool succ = wr && !codec_writer_add_frame(wr.get(), &farg, frame.pixs);
            if (succ && !codec_ns::writer_finish_to_file(wr, args->path)) {
                Fl::awake([] (void* usd) {
                    convert_worker_args_t* args = static_cast<convert_worker_args_t*>(usd);
                    args->notify(args, true, args->usd);
                }, args);
                return;
            }
            Fl::awake([] (void* usd) {
                convert_worker_args_t* args = static_cast<convert_worker_args_t*>(usd);
                args->notify(args, false, args->usd);
            }, args);
        }
        catch (...) {
            printf("error in convert_image_to_codec");
            args->notify(args, false, args->usd);
        }
    }).detach();
}

static bool convert_images_to_codec_core(const std::vector<convert_image_ptr>* imgs, const convert_worker_args_t* args, codec_format_e format) {
    if (imgs->empty() || !args || !codec_format_support(format)) return false;
    codec_writer_args_t warg = {
        .format = imgs->at(0)->frame.format,
        .codec = (codec_codec_format_e)format,
        .quality = args->quality,
        .duration = args->duration
    };
    auto wr = codec_ns::writer_new(&warg);
    if (wr) {
        uint32_t write = 0;
        for (const auto& fs : *imgs) {
            codec_frame_args_t farg = {
                .width = fs->frame.width,
                .height = fs->frame.height,
                .ch = 1 + fs->frame.format,
                .size = fs->frame.size,
            };
            if (codec_writer_add_frame(wr.get(), &farg, fs.get_pixels())) {
                fprintf(stderr, "cannot add the frame %s\n", fs->path.name);
                continue;
            }
            write++;
            // 只有 jxl 和 webp 支持多帧
            if (!codec_format_support_multi_frame(format)) break;
        }
        return write && !codec_ns::writer_finish_to_file(wr, args->path);
    }
    return false;
}

static void convert_images_to_codec(const std::vector<convert_image_ptr>* imgs, convert_worker_args_t* args, codec_format_e format) {
    if (!args || !imgs || imgs->empty()) {
        if (args->notify) args->notify(args, false, args->usd);
        return;
    }

    std::thread([=]() {
        struct _frame_format {
            codec_color_format_e format;
            uint32_t width, height;
        } frame_format = {
            imgs->at(0)->frame.format,
            imgs->at(0)->frame.width,
            imgs->at(0)->frame.height
        };
        bool different = std::ranges::any_of(*imgs, [&](const convert_image_ptr& img) {
            return img->frame.format != frame_format.format ||
                   img->frame.width != frame_format.width ||
                   img->frame.height != frame_format.height;
        });
        try {
            if (different) {
                std::vector<convert_image_ptr> dst;
                convert_image_contain_center(imgs, &dst);
                bool succ = convert_images_to_codec_core(&dst, args, format);
                if (args->notify) args->notify(args, succ, args->usd);
                return;
            }
            bool succ = convert_images_to_codec_core(imgs, args, format);
            if (args->notify) args->notify(args, succ, args->usd);
        } catch(...) {
            printf("error in convert_images_to_codec");
            if (args->notify) args->notify(args, false, args->usd);
        }
    }).detach();
}
#pragma endregion convert_image_loader
#pragma endregion convert_image

static bool convert_run_from_args_core(const misc_args_t* args) {
    if (!args) [[unlikely]] return false;
    uint32_t size = 0;
    auto raw = misc_read_file_wrap(args->input->path, &size);

    if (!(raw && size && UINT32_MAX > size)) {
        fprintf(stderr, "cannot read %s\n", args->input->path);
        return false;
    }

    convert_frame_args_t farg = {
        .quality = args->quality,
        .duration = args->duration
    };
    uint32_t cnt = 0;
    convert_frame_t* fs = convert_frame_read_all_from_buff(raw.get(), size, &cnt);
    if (!(fs && cnt)) [[unlikely]] return false;
    farg.format = fs->format;
    if (1 < cnt)
        printf("only the first frame of the animation will be saved, please use gui mode.\nframe count detected: %u\n", cnt);
    const bool rev = convert_frame_write_to(&farg, fs, args->output, cnt, codec_format_from_ext(args->output->name));
    convert_frame_free(fs, cnt);
    return rev;
}

static bool convert_run_from_args(int argc, char** argv) {
    const cag_option options[] = {
        { 'o', "o", "output", "path", "the output file, by default the input name with the other extension" },
        { 'q', "q", "quality", "0-5", "quality: 0(lossless,default) 1(lowest) .. 5(highest)" },
        { 'd', "d", "duration", "ms", "the duration of a frame of the animation: 10(default) .. 200" },
        { 'h', "h", "help", NULL, "help message" },
    };

    const char* output = NULL;
    codec_writer_quality_e quality = CODEC_WRITER_QUALITY_LOSSLESS;
    uint32_t duration = DEF_JXL_MIN_DURATION;
    cag_option_context ctx;
    cag_option_init(&ctx, options, CAG_ARRAY_SIZE(options), argc, argv);

    while (cag_option_fetch(&ctx)) {
        switch (cag_option_get_identifier(&ctx)) {
        case 'h':
            misc_print_usage(argv[0], options, CAG_ARRAY_SIZE(options), stdout);
            return true;
        case 'o': {
            const char* val = cag_option_get_value(&ctx);
            if (!val || !val[0]) {
                fprintf(stderr, "the output path is missing\n");
                misc_print_usage(argv[0], options, CAG_ARRAY_SIZE(options), stderr);
                return false;
            }
            output = val;
            continue;
        }
        case 'q': {
            const char* val = cag_option_get_value(&ctx);
            if (val && '0' <= *val && *val <= '5' && '\0' == val[1]) {
                quality = (codec_writer_quality_e)(*val - '0');
                continue;
            }
            fprintf(stderr, "wrong quality value: %s\n", val ? val : "");
            misc_print_usage(argv[0], options, CAG_ARRAY_SIZE(options), stderr);
            return false;
        }
        case 'd': {
            const char* val = cag_option_get_value(&ctx);
            if (val && val[0]) {
                const long num = std::strtol(val, nullptr, 10);
                if ((long)DEF_JXL_MIN_DURATION <= num && num <= (long)DEF_JXL_MAX_DURATION) {
                    duration = (uint32_t)num;
                    continue;
                }
            }
            fprintf(stderr, "wrong duration value: %s\n", val ? val : "");
            misc_print_usage(argv[0], options, CAG_ARRAY_SIZE(options), stderr);
            return false;
        }

        case '?':
        default:
            /* 未知选项，打印 cargs 记录的错误信息 */
            cag_option_print_error(&ctx, stderr);
            misc_print_usage(argv[0], options, CAG_ARRAY_SIZE(options), stderr);
            return false;
        }
    }

    const int left = cag_option_get_index(&ctx);
    if (left >= argc || !argv[left]) {
        fprintf(stderr, "No file input\n");
        misc_print_usage(argv[0], options, CAG_ARRAY_SIZE(options), stderr);
        return false;
    }
    if (misc_check_file_support(argv[left]) && (!output || misc_check_file_support(output))) {
        misc_args_t* args = misc_args_new(argv[left], output, quality, duration);
        if (args) [[likely]] {
            bool succ = convert_run_from_args_core(args);
            misc_args_free(args);
            return succ;
        }
    }
    fprintf(stderr, "unsupport format or OOM\n");
    return false;
}

#pragma endregion // convert
#pragma region gl
//
//  OpenGL 4.6 预览，全部资源使用 DSA
//
//  三层结构（每一层都渲染到自己的 fbo，最后一层呈现到窗口）：
//      background  全屏的灰白格子（PS 图层的默认背景），画进 sink 的第 0 层
//      picture     图片，参数放在双缓冲的 UBO 里，输出预乘 alpha，画进 sink 的第 1 层
//      present     把两层合并之后呈现到窗口的默认帧缓冲
//
//  飞行帧：
//      - UBO 双缓冲，持久映射：每个帧槽一份，每一帧只写当前帧槽的那一份
//      - 每个帧槽一个 fence：要用这个帧槽之前，先等两帧之前提交的那一帧执行完
//      - 被换下来的纹理（图片 / sink）先进退休链表，DEF_GL_RETIRE_FRAMES 帧之后才删除
//
//  状态：
//      没有 state 枚举：rdr->draw 和每一层的 draw 是函数指针，需要做某件事的时候切到
//      对应的函数，做完再切回默认的函数（隐式状态机）
//
//  FLTK 窗口只调用 gl_renderer_draw / gl_renderer_resize / gl_renderer_update
//  （以及 scroll / set_mode / get_picture_size / free），GL 的操作全部在 gl_renderer_t 里面
//
#pragma region gl_private
#pragma region gl_misc

#define DEF_GL_FRAME_CNT 2               // 帧槽数量：UBO / sink / fence 都按它双缓冲
#define DEF_GL_RETIRE_FRAMES 2u          // 纹理退休之后要过几帧才能删除
#define DEF_GL_FENCE_TIMEOUT 100000000u  // 等 fence 的最长时间（纳秒）
#define DEF_STR_BUFF_SIZE 260

static uint32_t gl_create_shader(const char* src, GLenum stage) {
    uint32_t sid = glCreateShader(stage);
    if (!sid) return 0;
    glShaderSource(sid, 1, &src, NULL);
    glCompileShader(sid);
    GLint succ = 0;
    glGetShaderiv(sid, GL_COMPILE_STATUS, &succ);
    if (succ) return sid;
    char msg[DEF_STR_BUFF_SIZE] = {};
    glGetShaderInfoLog(sid, sizeof(msg) - 1, NULL, msg);
    fprintf(stderr, "cannot compile the shader: %s\n", msg);
    glDeleteShader(sid);
    return 0;
}

#pragma region gl_misc_retired
// 退休链表：被换下来的纹理先进链表，DEF_GL_RETIRE_FRAMES 帧之后才真正删除。
// 前面的帧可能还在飞行中（驱动还没有执行完），马上删除会让它们采到已经释放的纹理。

typedef struct _gl_retire_node {
    struct _gl_retire_node* next;
    uint32_t tid, cnt;
} gl_retire_node_t;

static void gl_retire_free(gl_retire_node_t* node) {
    while (node) {
        gl_retire_node_t* next = node->next;
        glDeleteTextures(1, &node->tid);
        misc_free(node);
        node = next;
    }
}

static bool gl_retire_free_until(gl_retire_node_t* node, uint32_t cnt) {
    if (node && cnt > node->cnt++) return false;
    gl_retire_free(node);
    return true;
}

static gl_retire_node_t* gl_retire_append(gl_retire_node_t* prev, uint32_t tid) {
    if (!tid) return prev;
    gl_retire_node_t* node = misc_malloc_type(gl_retire_node_t);
    node->next = prev;
    node->tid = tid;
    node->cnt = 0;
    return node;
}

#pragma endregion // gl_misc_retired
#pragma endregion // gl_misc
#pragma region gl_renderer

// 一个铺满视口的四边形：三个图层各用各的 program
typedef struct _gl_layer_frame {
    uint32_t pid, vao, vbo, ebo;
} gl_layer_frame_t;

static void gl_layer_frame_destroy(gl_layer_frame_t* frame) {
    if (!frame) return;
    glDeleteBuffers(1, &frame->vbo);
    glDeleteBuffers(1, &frame->ebo);
    glDeleteVertexArrays(1, &frame->vao);
    glDeleteProgram(frame->pid);
    std::memset(frame, 0, sizeof(gl_layer_frame_t));
}

#ifdef JXLW_DEBUG
#define gl_layer_frame_init(frame, vert, frag, name) gl_layer_frame_init_impl(frame, vert, frag, name)
static bool gl_layer_frame_init_impl(gl_layer_frame_t* frame, const char* vert, const char* frag, const char* name) {
#else
#define gl_layer_frame_init(frame, vert, frag, name) gl_layer_frame_init_impl(frame, vert, frag)
static bool gl_layer_frame_init_impl(gl_layer_frame_t* frame, const char* vert, const char* frag) {
#endif
    static const float vertices[] = {
        0.0f, 0.0f, // 左下
        0.0f, 1.0f, // 左上
        1.0f, 1.0f, // 右上
        1.0f, 0.0f  // 右下
    };
    static const uint32_t indices[] = { 0, 1, 2, 0, 2, 3 };
    char buff[DEF_STR_BUFF_SIZE] = {};
    uint32_t sv = gl_create_shader(vert, GL_VERTEX_SHADER);
    uint32_t sf = gl_create_shader(frag, GL_FRAGMENT_SHADER);
    if (!sv || !sf) {
        glDeleteShader(sv);
        glDeleteShader(sf);
        return false;
    }

    frame->pid = glCreateProgram();
    glAttachShader(frame->pid, sv);
    glAttachShader(frame->pid, sf);
    glLinkProgram(frame->pid);
    glDeleteShader(sv);
    glDeleteShader(sf);

    int succ = 0;
    glGetProgramiv(frame->pid, GL_LINK_STATUS, &succ);
    if (!succ) {
        // char log[DEF_STR_BUFF_SIZE] = {};
        glGetProgramInfoLog(frame->pid, DEF_STR_BUFF_SIZE, NULL, buff);
        fprintf(stderr, "cannot link the program: %s\n", buff);
        glDeleteProgram(frame->pid);
        frame->pid = 0;
        return false;
    }

    glCreateVertexArrays(1, &frame->vao);
    glCreateBuffers(1, &frame->vbo);
    glCreateBuffers(1, &frame->ebo);
    if (frame->vao && frame->vbo && frame->ebo) {
        glNamedBufferStorage(frame->vbo, sizeof(vertices), vertices, 0);
        glNamedBufferStorage(frame->ebo, sizeof(indices), indices, 0);
        glEnableVertexArrayAttrib(frame->vao, 0);
        glVertexArrayAttribBinding(frame->vao, 0, 0);
        glVertexArrayAttribFormat(frame->vao, 0, 2, GL_FLOAT, GL_FALSE, 0);
        glVertexArrayVertexBuffer(frame->vao, 0, frame->vbo, 0, 2 * sizeof(float));
        glVertexArrayElementBuffer(frame->vao, frame->ebo);
#ifdef JXLW_DEBUG
        succ = snprintf(buff, DEF_STR_BUFF_SIZE, "%s Program", name);
        glObjectLabel(GL_PROGRAM, frame->pid, succ, buff);

        succ = snprintf(buff, DEF_STR_BUFF_SIZE, "%s VAO", name);
        glObjectLabel(GL_VERTEX_ARRAY, frame->vao, succ, buff);

        succ = snprintf(buff, DEF_STR_BUFF_SIZE, "%s VBO", name);
        glObjectLabel(GL_BUFFER, frame->vbo, succ, buff);

        succ = snprintf(buff, DEF_STR_BUFF_SIZE, "%s EBO", name);
        glObjectLabel(GL_BUFFER, frame->ebo, succ, buff);
#endif // JXLW_DEBUG
        return true;
    }
    fprintf(stderr, "cannot create the buffer object\n");
    return false;
}

typedef struct _gl_renderer gl_renderer_t;
// 一帧里每一层要做什么：函数指针指向的函数不同，就是不同的状态
typedef void (*pfn_renderer_draw)(gl_renderer_t* rdr, Fl_Gl_Window* win);
typedef void (*pfn_renderer_notify)(gl_renderer_t* rdr);
typedef struct _gl_layer_present {
    pfn_renderer_draw draw;
    gl_layer_frame_t frame;
    uint32_t sink[DEF_GL_FRAME_CNT];   // 每个帧槽一个长度为 2 的纹理数组：0 是背景层，1 是图片层
} gl_layer_present_t;

typedef struct _gl_layer_background {
    pfn_renderer_draw draw;
    gl_layer_frame_t frame;
    uint32_t fbo[DEF_GL_FRAME_CNT];
} gl_layer_background_t;

typedef struct _gl_layer_picture_ubo {
    misc_size_t window; // 控件尺寸，或者视口尺寸，显示这张图片的区域大小
    misc_size_t picture;// 图片原始尺寸
    uint32_t x, y;      // 视口在图片里的偏移，屏幕坐标
    convert_image_mode_e mode;
} gl_layer_picture_ubo_t;

// std140：uvec2(0) uvec2(8) uint(16) uint(20) uint(24)，共 28 字节，着色器里补齐到 32
static_assert(sizeof(gl_layer_picture_ubo_t) == 28, "gl_layer_picture_ubo_t must match the std140 layout");

typedef struct _gl_layer_picture {
    pfn_renderer_draw draw;
    pfn_renderer_notify destroy;
    gl_layer_frame_t frame;
    gl_layer_picture_ubo_t buff;
    void* mapped[DEF_GL_FRAME_CNT]; // 持久映射的 UBO
    const convert_frame_t* src;  // 帧的像素数据
    uint32_t fbo[DEF_GL_FRAME_CNT];
    uint32_t ubo[DEF_GL_FRAME_CNT];
    uint32_t tid;
} gl_layer_picture_t;

typedef struct _gl_renderer {
    pfn_renderer_draw draw;
    gl_layer_present_t present;
    gl_layer_background_t background;
    gl_layer_picture_t picture;
    gl_retire_node_t* retired;     // 退休链表：被换下来的纹理
    GLContext ctx;                // 初始化时的上下文：变了就说明上下文被重建过
    GLsync sync[DEF_GL_FRAME_CNT];
    misc_size_t extent;            // 上一帧的视口尺寸（设备像素）：sink 按它建，UBO 每帧按它写
    convert_image_mode_e mode;     // 显示方式：原始分辨率 / 铺满 / 适应
    uint32_t fid;
} gl_renderer_t;

static const float def_black_transparency[] = { 0.0f, 0.0f, 0.0f, 0.0f };

static void gl_renderer_draw_void(gl_renderer_t*, Fl_Gl_Window*) {}
static void gl_renderer_void(gl_renderer_t*) {}
// static void gl_renderer_resize_now(gl_renderer_t* rdr, const misc_size_t* extent);
static void gl_renderer_frame_draw_check(gl_renderer_t* rdr, Fl_Gl_Window* win);

#pragma region gl_renderer_present
static void gl_renderer_present_draw(gl_renderer_t* rdr, Fl_Gl_Window* win);
static bool gl_renderer_present_init_shader(gl_renderer_t* rdr) {
    // clang-format off
static const char* vert = R"(#version 450 core
layout(location = 0) in vec2 inUV;
layout(location = 0) out vec2 fragUV;
void main() {
    gl_Position = vec4(inUV * 2.0 - 1.0, 0.0, 1.0);
    fragUV = inUV;
})";

static const char* frag = R"(#version 450 core
layout(location = 0) in vec2 fragUV;

layout(binding = 0) uniform sampler2DArray samp;

layout(location = 0) out vec4 outColor;

void main() {
    vec4 bg = texture(samp, vec3(fragUV, 0.0));
    vec4 pic = texture(samp, vec3(fragUV, 1.0));
    // 层内是预乘 alpha：图片在上，背景在下
    outColor = pic + bg * (1.0 - pic.a);
})";
    // clang-format on
    return gl_layer_frame_init(&rdr->present.frame, vert, frag, "Present");
}

// sink：每个帧槽一个长度为 2 的纹理数组，第 0 层给背景，第 1 层给图片
static bool gl_renderer_present_init_sink(gl_renderer_t* rdr, const misc_size_t* extent) {
#ifdef JXLW_DEBUG
    char buff[DEF_STR_BUFF_SIZE] = {};
#endif
    glCreateTextures(GL_TEXTURE_2D_ARRAY, DEF_GL_FRAME_CNT, rdr->present.sink);
    if (rdr->present.sink[0] && rdr->present.sink[DEF_GL_FRAME_CNT - 1]) {
        for (uint32_t i = 0; i < DEF_GL_FRAME_CNT; i++) {
            glTextureStorage3D(rdr->present.sink[i], 1, GL_RGBA8, (GLsizei)extent->width, (GLsizei)extent->height, 2);
            glTextureParameteri(rdr->present.sink[i], GL_TEXTURE_MIN_FILTER, GL_NEAREST);
            glTextureParameteri(rdr->present.sink[i], GL_TEXTURE_MAG_FILTER, GL_NEAREST);
            glTextureParameteri(rdr->present.sink[i], GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
            glTextureParameteri(rdr->present.sink[i], GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
#ifdef JXLW_DEBUG
            int len = snprintf(buff, DEF_STR_BUFF_SIZE, "Present Sink %u", i);
            glObjectLabel(GL_TEXTURE, rdr->present.sink[i], len, buff);
#endif
        }
        return true;

    }
    return false;
}

static bool gl_renderer_present_init(gl_renderer_t* rdr, const misc_size_t* extent) {
    if (gl_renderer_present_init_shader(rdr)) {
        if (gl_renderer_present_init_sink(rdr, extent)) {
            rdr->present.draw = gl_renderer_present_draw;
            return true;
        }
    }
    return false;
}

static void gl_renderer_present_cleanup(gl_renderer_t* rdr) {
    glDeleteTextures(DEF_GL_FRAME_CNT, rdr->present.sink);
}

static void gl_renderer_present_destroy(gl_renderer_t* rdr) {
    gl_layer_frame_destroy(&rdr->present.frame);
    gl_renderer_present_cleanup(rdr);
}

static void gl_renderer_present_draw(gl_renderer_t* rdr, Fl_Gl_Window* win) {
    // 合并背景层和图片层，呈现到窗口的默认帧缓冲
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glUseProgram(rdr->present.frame.pid);
    glBindVertexArray(rdr->present.frame.vao);
    glBindTextureUnit(0, rdr->present.sink[rdr->fid]);
    glDrawElements(GL_TRIANGLES, 6, GL_UNSIGNED_INT, 0);
}

static bool gl_renderer_present_attach_sink(gl_renderer_t* rdr, uint32_t* fbos, uint32_t layer) {
    for (uint32_t i = 0; i < DEF_GL_FRAME_CNT; i++)
        glNamedFramebufferTextureLayer(fbos[i], GL_COLOR_ATTACHMENT0, rdr->present.sink[i], 0, layer);
    for (uint32_t i = 0; i < DEF_GL_FRAME_CNT; i++) {
        if (GL_FRAMEBUFFER_COMPLETE != glCheckNamedFramebufferStatus(fbos[i], GL_FRAMEBUFFER))
            return false;
    }
    return true;
}

#pragma endregion // gl_renderer_present
#pragma region gl_renderer_background
static void gl_renderer_background_draw(gl_renderer_t* rdr, Fl_Gl_Window* win);
static bool gl_renderer_background_init_shader(gl_renderer_t* rdr) {
    // clang-format off
static const char* vert = R"(#version 450 core
layout(location = 0) in vec2 inUV;
void main() {
    gl_Position = vec4(inUV * 2.0 - 1.0, 0.0, 1.0);
})";

static const char* frag = R"(#version 450 core
layout(location = 0) out vec4 outColor;
void main() {
    // 灰白格子
    vec2 cell = floor(gl_FragCoord.xy / 10.0);
    float gray = mod(cell.x + cell.y, 2.0) < 1.0 ? 1.0 : 200.0 / 255.0;
    outColor = vec4(vec3(gray), 1.0);
})";
    // clang-format on
    return gl_layer_frame_init(&rdr->background.frame, vert, frag, "Background");
}

static bool gl_renderer_background_init(gl_renderer_t* rdr) {
    if (gl_renderer_background_init_shader(rdr)) {
        glCreateFramebuffers(DEF_GL_FRAME_CNT, rdr->background.fbo);
        if (gl_renderer_present_attach_sink(rdr, rdr->background.fbo, 0)) {
#ifdef JXLW_DEBUG
            char buff[DEF_STR_BUFF_SIZE] = {};
            for (uint32_t i = 0; i < DEF_GL_FRAME_CNT; i++) {
                int len = snprintf(buff, DEF_STR_BUFF_SIZE, "Background FBO %u", i);
                glObjectLabel(GL_FRAMEBUFFER, rdr->background.fbo[i], len, buff);
            }
#endif // JXLW_DEBUG
            rdr->background.draw = gl_renderer_background_draw;
            return true;
        }
    }
    return false;
}

static void gl_renderer_background_draw(gl_renderer_t* rdr, Fl_Gl_Window* win) {
    glBindFramebuffer(GL_FRAMEBUFFER, rdr->background.fbo[rdr->fid]);
    glUseProgram(rdr->background.frame.pid);
    glBindVertexArray(rdr->background.frame.vao);
    glDrawElements(GL_TRIANGLES, 6, GL_UNSIGNED_INT, 0);
}

static void gl_renderer_background_destroy(gl_renderer_t* rdr) {
    gl_layer_frame_destroy(&rdr->background.frame);
    glDeleteFramebuffers(DEF_GL_FRAME_CNT, rdr->background.fbo);
}

#pragma endregion // gl_renderer_background
#pragma region gl_renderer_picture
static void gl_renderer_picture_draw_null(gl_renderer_t* rdr, Fl_Gl_Window* win);
static void gl_renderer_picture_draw(gl_renderer_t* rdr, Fl_Gl_Window* win);

typedef struct _gl_renderer_picture_args {
    misc_size_t extent;
    codec_color_format_e format;
    uint32_t size;
    void* pixs;
} gl_renderer_picture_args_t;

static bool gl_renderer_picture_init_shader(gl_renderer_t* rdr) {
    // clang-format off
static const char* vert = R"(#version 450 core
layout(location = 0) in vec2 inUV;

layout(std140, binding = 0) uniform PictureArgs {
    uvec2 window;  // 视口尺寸
    uvec2 picture; // 图片原始尺寸
    uint x;        // 视口在图片里的偏移（屏幕像素）
    uint y;
    uint mode;     // 0: none 1: cover 2: contain
} args;

layout(location = 0) out vec2 fragUV;

void main() {
    vec2 window = vec2(args.window);
    vec2 picture = vec2(args.picture);
    vec2 ratio = window / picture;
    float scale = 1.0;
    if (args.mode == 1u)
        scale = max(ratio.x, ratio.y);
    else if (args.mode == 2u)
        scale = min(ratio.x, ratio.y);
    vec2 size = picture * scale;
    // 图片左上角在屏幕上的位置：比窗口小的时候居中，否则按视口偏移反向平移
    vec2 pos = vec2(args.x, args.y) * -1.0;
    if (size.x < window.x) pos.x = (window.x - size.x) * 0.5;
    if (size.y < window.y) pos.y = (window.y - size.y) * 0.5;
    vec2 pixel = pos + inUV * size;
    gl_Position = vec4(pixel.x / window.x * 2.0 - 1.0, 1.0 - pixel.y / window.y * 2.0, 0.0, 1.0);
    fragUV = inUV;
})";

static const char* frag = R"(#version 450 core
layout(location = 0) in vec2 fragUV;

layout(binding = 1) uniform sampler2D samp;

layout(location = 0) out vec4 outColor;

void main() {
    vec4 color = texture(samp, fragUV);
    // 纹理里是直通 alpha，层内按预乘 alpha 输出
    outColor = vec4(color.rgb * color.a, color.a);
})";
    // clang-format on
#ifdef JXLW_DEBUG
    char buff[DEF_STR_BUFF_SIZE] = {};
#endif
    if (!gl_layer_frame_init(&rdr->picture.frame, vert, frag, "Picture")) return false;

    // UBO 双缓冲：持久映射 + 一致，写完不用 flush
    static const GLbitfield flags = GL_MAP_WRITE_BIT | GL_MAP_PERSISTENT_BIT | GL_MAP_COHERENT_BIT;
    const uint32_t align = misc_calc_align_size(sizeof(gl_layer_picture_ubo_t));
    glCreateBuffers(DEF_GL_FRAME_CNT, rdr->picture.ubo);
    for (uint32_t i = 0; i < DEF_GL_FRAME_CNT; i++) {
        glNamedBufferStorage(rdr->picture.ubo[i], align, NULL, flags);
        rdr->picture.mapped[i] = glMapNamedBufferRange(rdr->picture.ubo[i], 0, align, flags);
        if (!rdr->picture.ubo[i] || !rdr->picture.mapped[i]) return false;
#ifdef JXLW_DEBUG
        int len = snprintf(buff, DEF_STR_BUFF_SIZE, "Picture UBO %u", i);
        glObjectLabel(GL_BUFFER, rdr->picture.ubo[i], len, buff);
#endif
    }
    return true;
}

static bool gl_renderer_picture_init(gl_renderer_t* rdr) {
    if (gl_renderer_picture_init_shader(rdr)) {
        glCreateFramebuffers(DEF_GL_FRAME_CNT, rdr->picture.fbo);
        if (gl_renderer_present_attach_sink(rdr, rdr->picture.fbo, 1)) {
#ifdef JXLW_DEBUG
            char buff[DEF_STR_BUFF_SIZE] = {};
            for (uint32_t i = 0; i < DEF_GL_FRAME_CNT; i++) {
                int len = snprintf(buff, DEF_STR_BUFF_SIZE, "Picture FBO %u", i);
                glObjectLabel(GL_FRAMEBUFFER, rdr->picture.fbo[i], len, buff);
            }
#endif // JXLW_DEBUG
            rdr->picture.draw = gl_renderer_picture_draw_null;
            return true;
        }
    }
    return false;
}

static void gl_renderer_picture_destroy(gl_renderer_t* rdr) {
    gl_layer_frame_destroy(&rdr->picture.frame);
    glDeleteBuffers(DEF_GL_FRAME_CNT, rdr->picture.ubo);
    glDeleteFramebuffers(DEF_GL_FRAME_CNT, rdr->picture.fbo);
    if (rdr->picture.tid)
        glDeleteTextures(1, &rdr->picture.tid);
}

static void gl_renderer_picture_reset(gl_renderer_t* rdr) {
    memset(&rdr->picture.buff, 0, sizeof(gl_layer_picture_ubo_t));
    rdr->picture.draw = gl_renderer_picture_draw_null;
    rdr->picture.src = nullptr;
}

// 当前模式下图片显示出来的尺寸（像素）：和图片的顶点着色器里的缩放保持一致
static void gl_renderer_picture_get_display_size(const misc_size_t* window, const misc_size_t* picture, convert_image_mode_e mode, misc_size_t* out) {
    out->width = out->height = 0;
    if (!picture->width || !picture->height) return;
    double scale = 1.0;
    if (E_CONVERT_IMAGE_MODE_COVER == mode || E_CONVERT_IMAGE_MODE_CONTAIN == mode) {
        const double rx = (double)window->width / picture->width;
        const double ry = (double)window->height / picture->height;
        if (E_CONVERT_IMAGE_MODE_COVER == mode) scale = rx > ry ? rx : ry;
        else scale = rx < ry ? rx : ry;
    }
    out->width = (uint32_t)(picture->width * scale + 0.5);
    out->height = (uint32_t)(picture->height * scale + 0.5);
    if (!out->width) out->width = 1;
    if (!out->height) out->height = 1;
}

// 视口偏移的取值范围：视口不能被拖出图片
static void gl_renderer_picture_get_offset_max(const misc_size_t* window, const misc_size_t* picture, convert_image_mode_e mode, misc_size_t* max) {
    misc_size_t size;
    gl_renderer_picture_get_display_size(window, picture, mode, &size);
    max->width = size.width > window->width ? size.width - window->width : 0;
    max->height = size.height > window->height ? size.height - window->height : 0;
}

// 视口回到图片的正中：换图片 / 换显示方式的时候用
static void gl_renderer_picture_center_offset(gl_renderer_t* rdr) {
    misc_size_t max;
    gl_renderer_picture_get_offset_max(&rdr->extent, &rdr->picture.buff.picture, rdr->mode, &max);
    rdr->picture.buff.x = max.width / 2;
    rdr->picture.buff.y = max.height / 2;
}

// 视口偏移夹到 [0, max]：窗口缩放 / 换图片 / 换显示方式之后偏移可能越界
static void gl_renderer_picture_clamp_offset(gl_renderer_t* rdr) {
    misc_size_t max;
    gl_renderer_picture_get_offset_max(&rdr->extent, &rdr->picture.buff.picture, rdr->mode, &max);
    if (rdr->picture.buff.x > max.width) rdr->picture.buff.x = max.width;
    if (rdr->picture.buff.y > max.height) rdr->picture.buff.y = max.height;
}

// 上传一张图片的纹理；通道数少于 4 的用 swizzle 补齐
static bool gl_renderer_picture_update_texture(gl_renderer_t* rdr, const gl_renderer_picture_args_t* args) {
    static const GLenum internals[] = { GL_R8, GL_RG8, GL_RGB8, GL_RGBA8 };
    static const GLenum formats[] = { GL_RED, GL_RG, GL_RGB, GL_RGBA };
    // 灰度复制到 rgb，没有 alpha 的补不透明
    static const GLint swizzles[4][4] = {
        { GL_RED, GL_RED, GL_RED, GL_ONE },
        { GL_RED, GL_RED, GL_RED, GL_GREEN },
        { GL_RED, GL_GREEN, GL_BLUE, GL_ONE },
        { GL_RED, GL_GREEN, GL_BLUE, GL_ALPHA },
    };
    if (!(args && args->size && args->pixs && args->extent.width && args->extent.height)) return false;
    if (misc_array_len(internals) <= (uint32_t)args->format) return false;

    uint32_t tid = 0;
    glCreateTextures(GL_TEXTURE_2D, 1, &tid);
    if (!tid) return false;
    // 完整的 mip 链：缩小显示的时候不闪烁
    const uint32_t level = 1 + (uint32_t)std::floor(std::log2((double)std::max(args->extent.width, args->extent.height)));
    glTextureStorage2D(tid, (GLsizei)level, internals[args->format], (GLsizei)args->extent.width, (GLsizei)args->extent.height);
    glTextureParameteri(tid, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTextureParameteri(tid, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glTextureParameteriv(tid, GL_TEXTURE_SWIZZLE_RGBA, swizzles[args->format]);
    glTextureSubImage2D(tid, 0, 0, 0, (GLsizei)args->extent.width, (GLsizei)args->extent.height, formats[args->format], GL_UNSIGNED_BYTE, args->pixs);
    if (1 < level) {
        glTextureParameteri(tid, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
        glTextureParameteri(tid, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glGenerateTextureMipmap(tid);
    }
    else {
        glTextureParameteri(tid, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTextureParameteri(tid, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    }
#ifdef JXLW_DEBUG
    glObjectLabel(GL_TEXTURE, tid, -1, "Picture Texture");
#endif // JXLW_DEBUG
    // 有图片了：这一层从"清空"切到"画图片"
    rdr->picture.draw = gl_renderer_picture_draw;
    rdr->picture.buff.picture.width = args->extent.width;
    rdr->picture.buff.picture.height = args->extent.height;
    rdr->picture.tid = tid;
    return true;
}

static void gl_renderer_picture_draw(gl_renderer_t* rdr, Fl_Gl_Window* win) {
    // 视口尺寸和显示方式每一帧都可能变（窗口缩放 / 菜单），UBO 每帧重写一次
    rdr->picture.buff.window.width = rdr->extent.width;
    rdr->picture.buff.window.height = rdr->extent.height;
    rdr->picture.buff.mode = rdr->mode;
    gl_renderer_picture_clamp_offset(rdr);
    std::memcpy(rdr->picture.mapped[rdr->fid], &rdr->picture.buff, sizeof(gl_layer_picture_ubo_t));
    // 这一层是预乘 alpha：先清成透明，再画图片
    glClearNamedFramebufferfv(rdr->picture.fbo[rdr->fid], GL_COLOR, 0, def_black_transparency);

    glUseProgram(rdr->picture.frame.pid);
    glBindVertexArray(rdr->picture.frame.vao);
    glBindBufferBase(GL_UNIFORM_BUFFER, 0, rdr->picture.ubo[rdr->fid]);
    glBindTextureUnit(1, rdr->picture.tid);
    glDrawElements(GL_TRIANGLES, 6, GL_UNSIGNED_INT, 0);
}

static void gl_renderer_picture_draw_after_upload(gl_renderer_t* rdr, Fl_Gl_Window* win) {
    if (!(rdr->picture.src && rdr->picture.src->size && rdr->picture.src->pixs)) {
        rdr->picture.draw = gl_renderer_picture_draw_null;
        gl_renderer_picture_reset(rdr);
        gl_renderer_picture_draw_null(rdr, win);
        return;
    }
    const gl_renderer_picture_args_t args = {
        .extent = { rdr->picture.src->width, rdr->picture.src->height },
        .format = rdr->picture.src->format,
        .size = rdr->picture.src->size,
        .pixs = rdr->picture.src->pixs
    };
    const uint32_t tid = rdr->picture.tid;
    if (gl_renderer_picture_update_texture(rdr, &args)) {
        rdr->retired = gl_retire_append(rdr->retired, tid);
        gl_renderer_picture_center_offset(rdr);
        rdr->draw = gl_renderer_frame_draw_check;
    }
    gl_renderer_picture_draw(rdr, win);
}

// 没有图片：这一层清成透明，否则上一张图片会留在合并的结果里
static void gl_renderer_picture_draw_null(gl_renderer_t* rdr, Fl_Gl_Window* win) {
    glClearNamedFramebufferfv(rdr->picture.fbo[rdr->fid], GL_COLOR, 0, def_black_transparency);
}

#pragma endregion // gl_renderer_picture

// 一帧：背景层 -> 图片层 -> 合并呈现
static void gl_renderer_frame_draw(gl_renderer_t* rdr, Fl_Gl_Window* win) {
    glClientWaitSync(rdr->sync[rdr->fid], GL_SYNC_FLUSH_COMMANDS_BIT, DEF_GL_FENCE_TIMEOUT);
    glDeleteSync(rdr->sync[rdr->fid]);

    rdr->background.draw(rdr, win);
    rdr->picture.draw(rdr, win);
    rdr->present.draw(rdr, win);

    rdr->sync[rdr->fid] = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
    rdr->fid ^= 1;
}

static void gl_renderer_frame_draw_check(gl_renderer_t* rdr, Fl_Gl_Window* win) {
    if (gl_retire_free_until(rdr->retired, DEF_GL_RETIRE_FRAMES)) {
        rdr->draw = gl_renderer_frame_draw;
        rdr->retired = nullptr;
    }
    gl_renderer_frame_draw(rdr, win);
}

static void gl_renderer_cleanup(gl_renderer_t* rdr) {
    gl_renderer_present_cleanup(rdr);
}

static void gl_renderer_destroy(gl_renderer_t* rdr) {
    gl_renderer_present_destroy(rdr);
    gl_renderer_background_destroy(rdr);
    gl_renderer_picture_destroy(rdr);
    gl_retire_free(rdr->retired);
    for (uint32_t i = 0; i < DEF_GL_FRAME_CNT; i++)
        glDeleteSync(rdr->sync[i]);
}

#ifdef _WIN32
static GLADapiproc gl_renderer_get_proc(const char* name) {
    static HMODULE gl = LoadLibraryW(L"opengl32.dll");
    void* proc = (void*)wglGetProcAddress(name);
    if (!proc || (void*)1 == proc || (void*)2 == proc || (void*)3 == proc || (void*)-1 == proc)
        proc = gl ? (void*)GetProcAddress(gl, name) : nullptr;
    return (GLADapiproc)proc;
}

static GLContext gl_renderer_create_context(Fl_Gl_Window* win) {
    typedef HGLRC(WINAPI* pfn_wgl_create_context_attribs)(HDC, HGLRC, const int*);
    pfn_wgl_create_context_attribs create = (pfn_wgl_create_context_attribs)wglGetProcAddress("wglCreateContextAttribsARB");
    HDC hdc = wglGetCurrentDC();
    if (!(create && hdc)) return nullptr;
    const int attribs[] = {
        0x2091, 4,          // WGL_CONTEXT_MAJOR_VERSION_ARB
        0x2092, 6,          // WGL_CONTEXT_MINOR_VERSION_ARB
        0x9126, 0x00000001, // WGL_CONTEXT_PROFILE_MASK_ARB, WGL_CONTEXT_CORE_PROFILE_BIT_ARB
        0
    };
    HGLRC ctx = create(hdc, 0, attribs);
    if (!ctx) return nullptr;
    // FLTK 原来的上下文只用来拿到 wglCreateContextAttribsARB，换成 4.6 core 之后交给 FLTK 管理
    wglMakeCurrent(hdc, NULL);
    return (GLContext)ctx;
}
#else // _WIN32

static GLADapiproc gl_renderer_get_proc(const char* name) {
    void* proc = nullptr;
    // X11 用 GLX，Wayland 用 EGL；当前上下文决定用哪个接口取函数地址
    if (glXGetCurrentContext())
        proc = (void*)glXGetProcAddressARB((const GLubyte*)name);
    if (!proc && EGL_NO_CONTEXT != eglGetCurrentContext())
        proc = (void*)eglGetProcAddress(name);
    if (!proc) proc = dlsym(RTLD_DEFAULT, name);
    return (GLADapiproc)proc;
}

static GLContext gl_renderer_create_x11_context() {
    Display* display = glXGetCurrentDisplay();
    GLXContext current = glXGetCurrentContext();
    if (!(display && current)) return nullptr;
    typedef GLXContext (*pfn_glx_create_context_attribs)(Display*, GLXFBConfig, GLXContext, Bool, const int*);
    pfn_glx_create_context_attribs create = (pfn_glx_create_context_attribs)glXGetProcAddressARB((const GLubyte*)"glXCreateContextAttribsARB");
    if (!create) return nullptr;

    // 新上下文必须和 FLTK 当前 drawable 使用同一个 FBConfig
    int screen = DefaultScreen(display), fbconfig_id = 0;
    glXQueryContext(display, current, GLX_SCREEN, &screen);
    glXQueryContext(display, current, GLX_FBCONFIG_ID, &fbconfig_id);
    if (!fbconfig_id) {
        const GLXDrawable drawable = glXGetCurrentDrawable();
        unsigned int id = 0;
        if (drawable) glXQueryDrawable(display, drawable, GLX_FBCONFIG_ID, &id);
        fbconfig_id = (int)id;
    }
    if (screen < 0 || ScreenCount(display) <= screen) screen = DefaultScreen(display);

    GLXFBConfig config = nullptr;
    int count = 0;
    GLXFBConfig* configs = glXGetFBConfigs(display, screen, &count);
    if (configs) {
        for (int i = 0; i < count; i++) {
            int id = 0;
            if (glXGetFBConfigAttrib(display, configs[i], GLX_FBCONFIG_ID, &id) == 0 && id == fbconfig_id) {
                config = configs[i];
                break;
            }
        }
        XFree(configs);
    }
    if (!config) return nullptr;

    const int attribs[] = {
        0x2091, 4,          // GLX_CONTEXT_MAJOR_VERSION_ARB
        0x2092, 6,          // GLX_CONTEXT_MINOR_VERSION_ARB
        0x9126, 0x00000001, // GLX_CONTEXT_PROFILE_MASK_ARB, GLX_CONTEXT_CORE_PROFILE_BIT_ARB
        0
    };
    GLXContext ctx = create(display, config, nullptr, True, attribs);
    if (!ctx) return nullptr;
    glXMakeCurrent(display, None, nullptr);
    return (GLContext)ctx;
}

static GLContext gl_renderer_create_egl_context() {
    EGLDisplay display = eglGetCurrentDisplay();
    EGLContext current = eglGetCurrentContext();
    if (EGL_NO_DISPLAY == display || EGL_NO_CONTEXT == current) return nullptr;

    EGLint fbconfig_id = 0;
    if (!eglQueryContext(display, current, EGL_CONFIG_ID, &fbconfig_id)) return nullptr;
    EGLint count = 0;
    if (!eglGetConfigs(display, nullptr, 0, &count) || 0 >= count) return nullptr;
    std::vector<EGLConfig> configs((size_t)count);
    if (!eglGetConfigs(display, configs.data(), count, &count)) return nullptr;
    EGLConfig config = nullptr;
    for (EGLint i = 0; i < count; i++) {
        EGLint id = 0;
        if (eglGetConfigAttrib(display, configs[(size_t)i], EGL_CONFIG_ID, &id) && id == fbconfig_id) {
            config = configs[(size_t)i];
            break;
        }
    }
    if (!config) return nullptr;

    const EGLint attribs[] = {
        EGL_CONTEXT_MAJOR_VERSION, 4,
        EGL_CONTEXT_MINOR_VERSION, 6,
        EGL_CONTEXT_OPENGL_PROFILE_MASK, EGL_CONTEXT_OPENGL_CORE_PROFILE_BIT,
        EGL_NONE
    };
    EGLContext ctx = eglCreateContext(display, config, EGL_NO_CONTEXT, attribs);
    if (!ctx) return nullptr;
    eglMakeCurrent(display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    return (GLContext)ctx;
}

static GLContext gl_renderer_create_context(Fl_Gl_Window* win) {
    (void)win;
    if (glXGetCurrentContext()) return gl_renderer_create_x11_context();
    if (EGL_NO_CONTEXT != eglGetCurrentContext()) return gl_renderer_create_egl_context();
    return nullptr;
}
#endif // _WIN32

// 第一次绘制，或者上下文被重建之后：创建 4.6 core 上下文和全部 GL 资源
static void gl_renderer_init(gl_renderer_t* rdr, Fl_Gl_Window* win) {
    GLContext ctx = gl_renderer_create_context(win);
    if (ctx) {
        const misc_size_t extent = { (uint32_t)win->pixel_w(), (uint32_t)win->pixel_h() };
        win->context(ctx, 1);
        win->make_current();
        if (gladLoadGL(gl_renderer_get_proc)) {
            bool succ = gl_renderer_present_init(rdr, &extent);
            succ = succ && gl_renderer_background_init(rdr);
            if (succ && gl_renderer_picture_init(rdr)) {
                // 图片的行不一定是 4 字节对齐的
                glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
                glViewport(0, 0, extent.width, extent.height);

                // 各层先清空再画，混合按预乘 alpha
                glEnable(GL_BLEND);
                glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
                glEnable(GL_SAMPLE_SHADING);
                glMinSampleShading(0.2f);
#ifdef JXLW_DEBUG
                glEnable(GL_DEBUG_OUTPUT);
                glEnable(GL_DEBUG_OUTPUT_SYNCHRONOUS);
                glDebugMessageCallback([](GLenum source, GLenum type, GLuint id, GLenum severity, GLsizei len, const GLchar* msg, const void* usd) {
                    if (GL_DEBUG_SEVERITY_HIGH == severity) {
                        fprintf(stderr, "Error: %s\n", msg);
                        return;
                    }
                    if (GL_DEBUG_SEVERITY_MEDIUM == severity) {
                        fprintf(stderr, "Warning: %s\n", msg);
                        return;
                    }
                    if (GL_DEBUG_SEVERITY_LOW == severity) {
                        fprintf(stdout, "Info: %s\n", msg);
                        return;
                    }
                    fprintf(stdout, "OpenGL: %s\n", msg);
                }, NULL);
#endif // JXLW_DEBUG
                rdr->ctx = win->context();
                rdr->extent.width = extent.width;
                rdr->extent.height = extent.height;
                // rdr->dirty = false;/
                for (uint32_t i = 0; i < DEF_GL_FRAME_CNT; i++)
                    rdr->sync[i] = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
                rdr->draw = gl_renderer_frame_draw;
                rdr->picture.draw = gl_renderer_picture_draw_after_upload;

                gl_renderer_frame_draw(rdr, win);
                return;
            }
            fprintf(stderr, "cannot create the OpenGL 4.6 renderer\n");
        }
        else
            fprintf(stderr, "cannot load the OpenGL 4.6 functions\n");
    }
    else
        fprintf(stderr, "cannot create the OpenGL 4.6 context\n");
    // rdr->ctx = rdr->win->context();
    rdr->draw = gl_renderer_draw_void;
}

static void gl_renderer_resize(gl_renderer_t* rdr, const misc_size_t* extent) {
    if (!(rdr->ctx && extent && extent->width && extent->height)) return;
    glFinish();
    gl_renderer_present_cleanup(rdr);
    bool succ = gl_renderer_present_init_sink(rdr, extent);
    succ = succ && gl_renderer_present_attach_sink(rdr, rdr->background.fbo, 0);
    if (succ && gl_renderer_present_attach_sink(rdr, rdr->picture.fbo, 1)) {
        glViewport(0, 0, extent->width, extent->height);
        std::memcpy(&rdr->extent, extent, sizeof(misc_size_t));
        gl_retire_free(rdr->retired);
        rdr->retired = nullptr;
        return;
    }

    fprintf(stderr, "cannot resize the OpenGL renderer to %u*%u\n", extent->width, extent->height);
    rdr->draw = gl_renderer_draw_void;
}

#pragma endregion // gl_private

// 分配渲染器：不碰 GL，GL 资源在第一次绘制的时候创建
static gl_renderer_t* gl_renderer_new(Fl_Gl_Window* win) {
    gl_renderer_t* rdr = misc_malloc0_type(gl_renderer_t);
    rdr->draw = gl_renderer_init;
    return rdr;
}

// 释放渲染器：窗口隐藏之后上下文已经被 FLTK 销毁了，GL 对象也跟着没了，只释放内存
static void gl_renderer_free(gl_renderer_t* rdr) {
    if (!rdr) return;
    gl_renderer_destroy(rdr);
    misc_free(rdr);
}

// 一帧：FLTK 的 draw() 里调用
static void gl_renderer_draw(gl_renderer_t* rdr, Fl_Gl_Window* win) {
    if (!rdr) return;
    // 窗口隐藏之后又显示：FLTK 销毁并重建了上下文，旧的 GL 对象全部失效
    if (rdr->ctx != win->context()) {
        gl_renderer_init(rdr, win);
        return;
    }
    const misc_size_t extent = {
        (uint32_t)win->pixel_w(), (uint32_t)win->pixel_h()
    };
    if (std::memcmp(&rdr->extent, &extent, sizeof(misc_size_t)))
        gl_renderer_resize(rdr, &extent);
    rdr->draw(rdr, win);
}

// 新图片 NULL 表示没有图片：只记下来，上传放在下一帧（那时上下文是当前的）
static void gl_renderer_update_picture(gl_renderer_t* rdr, const convert_frame_t* frame) {
    if (!rdr) return;
    if (!frame) {
        rdr->picture.src = nullptr;
        rdr->picture.draw = gl_renderer_picture_draw_null;
        return;
    }
    rdr->picture.src = frame;
    rdr->picture.draw = gl_renderer_picture_draw_after_upload;
}

// 切换显示方式：原始分辨率 / 铺满 / 适应
static void gl_renderer_set_mode(gl_renderer_t* rdr, convert_image_mode_e mode) {
    if (!rdr || E_CONVERT_IMAGE_MODE_CNT <= mode || rdr->mode == mode) return;
    rdr->mode = mode;
    gl_renderer_picture_center_offset(rdr);
}

// 当前模式下图片显示出来的尺寸（像素）：还没有图片的时候是 0
static void gl_renderer_get_picture_size(const gl_renderer_t* rdr, misc_size_t* size) {
    size->width = size->height = 0;
    if (!(rdr && rdr->picture.src)) return;
    const misc_size_t picture = { rdr->picture.src->width, rdr->picture.src->height };
    gl_renderer_picture_get_display_size(&rdr->extent, &picture, rdr->mode, size);
}

// 拖动：dx / dy 是屏幕像素，图片跟着鼠标走
static void gl_renderer_scroll(gl_renderer_t* rdr, int32_t dx, int32_t dy) {
    if (!(rdr && rdr->picture.buff.picture.width && rdr->picture.buff.picture.height)) return;
    // contain：图片完整显示在视口里，没有可以拖动的部分
    if (E_CONVERT_IMAGE_MODE_CONTAIN == rdr->mode) return;
    misc_size_t max;
    gl_renderer_picture_get_offset_max(&rdr->extent, &rdr->picture.buff.picture, rdr->mode, &max);
    // 鼠标往右下拖：图片跟着走，视口在图片里的偏移反向变化；视口不能被拖出图片
    const int64_t x = (int64_t)rdr->picture.buff.x - dx;
    const int64_t y = (int64_t)rdr->picture.buff.y - dy;
    rdr->picture.buff.x = (uint32_t)(0 > x ? 0 : (x > max.width ? max.width : x));
    rdr->picture.buff.y = (uint32_t)(0 > y ? 0 : (y > max.height ? max.height : y));
}


#pragma endregion // gl_renderer
#pragma endregion // gl

// 系统提示音：保存完成之后响一声
static void misc_ding() {
#ifdef _WIN32
    MessageBeep(MB_OK);
#else
    // 没有系统提示音接口的平台：终端响铃
    std::fputc('\a', stderr);
    std::fflush(stderr);
#endif  // _WIN32
}

#pragma region gui

#define DEF_GUI_MIN_HEIGHT 400
#define DEF_GUI_MIN_WIDTH 400
#define DEF_GUI_MAX_HEIGHT 1200
#define DEF_GUI_MAX_WIDTH 1600
#ifdef JXLW_BUILD_WITH_IMGW
#ifdef JXLW_DEBUG
#define DEF_GUI_WINDOW_TITLE "[DEBUG]imgw convert"
#else   // JXLW_DEBUG
#define DEF_GUI_WINDOW_TITLE "imgw convert"
#endif  // JXLW_DEBUG
#else   // JXLW_BUILD_WITH_IMGW
#ifdef JXLW_DEBUG
#define DEF_GUI_WINDOW_TITLE "[DEBUG]jxlw convert"
#else   // JXLW_DEBUG
#define DEF_GUI_WINDOW_TITLE "jxlw convert"
#endif  // JXLW_DEBUG
#endif  // JXLW_BUILD_WITH_IMGW
#define DEF_GUI_ACTION_HEIGHT 50
#define DEF_GUI_BTN_SIZE 30
#define DEF_GUI_GAP 10
#define DEF_GUI_MSG_HEIGHT 30       // 信息栏的高度：2em
#define DEF_GUI_TOAST_HEIGHT 36     // 顶部信息栏的高度
#define DEF_GUI_TOAST_BTN_WIDTH 90  // 信息栏关闭按钮的宽度
#define DEF_GUI_TOAST_SECONDS 5     // 保存成功后自动关闭的秒数

#define DEF_GUI_BUFF_SIZE 260

//
//  拖放打开文件：整个窗口都是拖放目标
//
//  FL_DND_* 只能由叶子控件接受：Fl_Group::handle 从上往下找第一个对 FL_DND_ENTER 返回 1 的子控件，
//  找不到就返回 0，分组和窗口自己永远不是拖放目标。
//  铺满窗口的 box 也不行：放在最下面会被别的控件盖住，放在最上面会先被 FL_ENTER / FL_MOVE 命中，
//  它下面的控件每次鼠标移动都要收到一轮 FL_LEAVE + FL_ENTER，悬停高亮和 tooltip 全部失效。
//  所以在窗口的 handle 里拦截，并把 Fl::belowmouse() 固定成窗口：
//  各平台松手之后都是把 FL_PASTE 发给 Fl::belowmouse()，文件列表一定会回到窗口。
class DnDWindow : public Fl_Window {
public:
    DnDWindow(int w, int h, const char* title) : Fl_Window(w, h, title) {}

    // 拖放事件：返回 1 表示接受，其它事件返回 0
    //   OS 级的子窗口（GL 预览、顶部信息栏）收到拖放事件时转发到这里
    int dnd_handle(int event) {
        switch (event) {
        case FL_DND_ENTER:
        case FL_DND_DRAG:
        case FL_DND_RELEASE:
            Fl::belowmouse(this);
            return 1;
        case FL_PASTE:
            return dnd_paste();
        default:
            return 0;
        }
    }
    int handle(int event) override {
        if (dnd_handle(event)) return 1;
        return Fl_Window::handle(event);
    }

protected:
    // 拖放进来的文件：每行一个本地路径
    virtual void on_drop_files(std::vector<misc_string_ptr>&& files) = 0;

private:
    // FL_PASTE：拖放的文件列表
    int dnd_paste() {
        const char* text = Fl::event_text();
        const int len = Fl::event_length();
        if (!(text && 0 < len)) return 0;
        std::vector<misc_string_ptr> files;
        std::string line;
        for (int i = 0; i <= len; i++) {
            const char c = i < len ? text[i] : '\n';
            if ('\n' == c || '\r' == c) {
                if (dnd_line_to_path(line)) files.emplace_back(line.c_str());
                line.clear();
            }
            else if ('\0' != c) line.push_back(c);
        }
        if (files.empty()) return 0;
        on_drop_files(std::move(files));
        return 1;
    }
    // 协议头的长度（冒号的位置），没有协议头返回 0；盘符 C: 只有一个字符，不算协议
    static size_t dnd_scheme_len(const std::string& line) {
        if (line.size() < 2 || !std::isalpha((unsigned char)line[0])) return 0;
        for (size_t i = 1; i < line.size(); i++) {
            const char c = line[i];
            if (':' == c) return i;
            if (!(std::isalnum((unsigned char)c) || '+' == c || '-' == c || '.' == c)) return 0;
        }
        return 0;
    }
    // 一行拖放文本 → 本地路径；不是本地文件（http:// 之类的 URL、注释行）返回 false
    static bool dnd_line_to_path(std::string& line) {
        if (line.empty() || '#' == line[0]) return false;
        if (1 < dnd_scheme_len(line)) {
            if (0 != line.compare(0, 5, "file:")) return false;
            line.erase(0, 5);
            // 去掉 authority：file:///x → /x，file://localhost/x → /x
            //   别的 authority（file://server/share）保留成 //server/share，Windows 上就是 UNC 路径
            if (0 == line.compare(0, 2, "//")) {
                const size_t slash = line.find('/', 2);
                if (std::string::npos == slash) line.clear();
                else if (2 == slash) line.erase(0, 2);
                else if (9 == slash - 2 && 0 == line.compare(2, 9, "localhost")) line.erase(0, slash);
            }
            dnd_decode_uri(line);
#ifdef _WIN32
            // file:///C:/x → C:/x
            if (2 < line.size() && '/' == line[0] && std::isalpha((unsigned char)line[1]) && ':' == line[2]) line.erase(0, 1);
#endif
        }
        return !line.empty();
    }
    // %XX → 原始字节：X11 的 text/uri-list 里非 ASCII 字节都是 %XX
    static void dnd_decode_uri(std::string& line) {
        size_t w = 0;
        for (size_t r = 0; r < line.size();) {
            if ('%' == line[r] && r + 2 < line.size() && std::isxdigit((unsigned char)line[r + 1]) && std::isxdigit((unsigned char)line[r + 2])) {
                const char hex[3] = { line[r + 1], line[r + 2], 0 };
                line[w++] = (char)std::strtol(hex, nullptr, 16);
                r += 3;
            }
            else line[w++] = line[r++];
        }
        line.resize(w);
    }
};

// 浮在主窗口底部的信息栏：是主窗口的子窗口，不参与布局，不占文档流
//   放在底部是为了避开 GL 预览子窗口：Windows 上 GL 是独立子 HWND，会盖住和它重叠的
//   FLTK 浮动窗口，而底部只盖住操作栏；Wayland 上子窗口是主窗口的 subsurface，
//   位置相对主窗口，随主窗口一起移动
//   success：深蓝字 + 淡蓝底，DEF_GUI_TOAST_SECONDS 秒后自动关闭
//   error  ：淡红字 + 较深的红底，不自动关闭，只能手动关闭
class GuiToast : public Fl_Window {
    Fl_Box* text = nullptr;
    Fl_Button* btn = nullptr;
    int left = 0;                // 剩余秒数，0 表示不自动关闭
    DnDWindow* owner = nullptr;  // 主窗口：位置、宽度和可见性都跟着它
    bool wanted = false;         // 应该显示；主窗口隐藏时先收起来
public:
    GuiToast(DnDWindow* owner, int w, int h) : Fl_Window(0, 0, w, h), owner(owner) {
        border(0);
        set_non_modal();
        box(FL_FLAT_BOX);
        text = new Fl_Box(0, 0, 1, 1);
        text->box(FL_NO_BOX);
        text->align(FL_ALIGN_LEFT | FL_ALIGN_INSIDE | FL_ALIGN_CLIP);
        btn = new Fl_Button(0, 0, 1, 1);
        btn->callback(btn_cb, this);
        end();
        hide();
        resize(0, 0, w, h);
    }
    ~GuiToast() override {
        Fl::remove_timeout(tick_cb, this);
    }
    void resize(int x, int y, int w, int h) override {
        Fl_Window::resize(x, y, w, h);
        const int bw = DEF_GUI_TOAST_BTN_WIDTH;
        if (text) text->resize(DEF_GUI_GAP, 0, w - bw - DEF_GUI_GAP * 2, h);
        if (btn) btn->resize(w - bw - DEF_GUI_GAP, 4, bw, h - 8);
    }
    // 信息栏浮在主窗口上：拖到它这里也要能打开文件
    int handle(int event) override {
        if (owner && owner->dnd_handle(event)) return 1;
        return Fl_Window::handle(event);
    }
    // 跟随主窗口：位置、宽度和可见性；底部覆盖原来的操作栏
    void sync() {
        if (!owner) return;
        if (!owner->visible()) {
            if (visible()) hide();
            return;
        }
        const int ox = 0;
        const int oy = owner->h() - DEF_GUI_TOAST_HEIGHT;
        const int ow = owner->w();
        if (x() != ox || y() != oy || w() != ow || h() != DEF_GUI_TOAST_HEIGHT)
            resize(ox, oy, ow, DEF_GUI_TOAST_HEIGHT);
        if (wanted && !visible()) show();
    }
    // 保存成功：5 秒后自动关闭
    void success(const char* msg) { show_message(msg, true); }
    // 保存失败：不自动关闭
    void error(const char* msg) { show_message(msg, false); }
    void dismiss() {
        Fl::remove_timeout(tick_cb, this);
        left = 0;
        wanted = false;
        if (visible()) hide();
    }
private:
    void show_message(const char* msg, bool ok) {
        Fl::remove_timeout(tick_cb, this);
        text->copy_label(msg ? msg : "");
        if (ok) {
            color(fl_rgb_color(173, 216, 230));           // 淡蓝色
            text->labelcolor(fl_rgb_color(0, 0, 139));     // 深蓝色
            left = DEF_GUI_TOAST_SECONDS;
        }
        else {
            color(fl_rgb_color(139, 0, 0));                // 较深的红色
            text->labelcolor(fl_rgb_color(255, 182, 193)); // 淡红色
            left = 0;
        }
        update_button();
        wanted = true;
        sync();     // 先摆到主窗口底部，再显示
        show();
        redraw();
        if (ok) Fl::add_timeout(1.0, tick_cb, this);
    }
    // 按钮上的文字：关闭 + 剩余秒数
    void update_button() {
        char buff[64] = {};
        if (0 < left)
            std::snprintf(buff, sizeof(buff), "Close %d", left);
        else
            std::snprintf(buff, sizeof(buff), "Close");
        btn->copy_label(buff);
    }
    static void tick_cb(void* usd) {
        GuiToast* self = static_cast<GuiToast*>(usd);
        if (!self->wanted) return;
        if (0 >= --self->left) {
            self->dismiss();
            return;
        }
        self->update_button();
        Fl::repeat_timeout(1.0, tick_cb, self);
    }
    static void btn_cb(Fl_Widget* w, void* usd) {
        static_cast<GuiToast*>(usd)->dismiss();
    }
};

// 显示方式的名字：下标就是 convert_image_mode_e
static const char* const def_mode_names[] = { "Actual", "Fill", "Fit" };

// 预览控件：三层渲染（fbo0 / fbo1 / fbo2）都在这里
//   左键拖动图片，右键菜单切换缩放 / 对齐方式
// 预览控件：左键拖动图片，右键菜单切换缩放 / 对齐方式
//   GL 的操作都在 gl_renderer_t 里，这里只负责把 FLTK 的事件翻译成渲染器的调用
class GuiPreview : public Fl_Gl_Window {
    using pfn_changed = void (*)(void*);

    gl_renderer_t* rdr = nullptr;
    Fl_Menu_Button* menu = nullptr;           // 右键菜单：缩放 / 对齐方式
    convert_image_mode_e mode = E_CONVERT_IMAGE_MODE_NONE;
    bool dragging = false;
    int drag_x = 0, drag_y = 0;
    pfn_changed changed_cb = nullptr;
    void* changed_usd = nullptr;
    DnDWindow* dnd_owner = nullptr;           // 拖放事件转给主窗口
    // 菜单项的回调参数：不依赖回调的第一个参数（FLTK 不同版本传的东西不一样）
    struct menu_item_t {
        GuiPreview* self;
        convert_image_mode_e mode;
    };
    menu_item_t items[E_CONVERT_IMAGE_MODE_CNT] = {};

    // 刷新单选项的勾选状态：只改标志位，不重建菜单（回调里重建会让 FLTK 手里的指针失效）
    void sync_menu() {
        if (!menu) return;
        for (uint32_t i = 0; i < E_CONVERT_IMAGE_MODE_CNT; i++)
            menu->mode((int)i, FL_MENU_RADIO | ((convert_image_mode_e)i == mode ? FL_MENU_VALUE : 0));
    }

    static void menu_cb(Fl_Widget* w, void* usd) {
        const menu_item_t* item = static_cast<const menu_item_t*>(usd);
        if (item && item->self) item->self->set_mode(item->mode);
    }
public:
    GuiPreview(int x, int y, int w, int h) : Fl_Gl_Window(x, y, w, h) {
        rdr = gl_renderer_new(this);
    }
    ~GuiPreview() override {
        gl_renderer_free(rdr);
    }

    void set_menu(Fl_Menu_Button* m) {
        menu = m;
        if (!menu) return;
        menu->clear();
        menu->when(FL_WHEN_RELEASE);
        menu->user_data(this);
        for (uint32_t i = 0; i < E_CONVERT_IMAGE_MODE_CNT; i++) {
            items[i].self = this;
            items[i].mode = (convert_image_mode_e)i;
            menu->add(def_mode_names[i], 0, menu_cb, &items[i], FL_MENU_RADIO);
        }
        sync_menu();
    }
    // 切换显示方式：菜单里选中的那一项
    void set_mode(convert_image_mode_e m) {
        if (E_CONVERT_IMAGE_MODE_CNT <= m || m == mode) return;
        mode = m;
        gl_renderer_set_mode(rdr, mode);
        sync_menu();
        redraw();
        if (changed_cb) changed_cb(changed_usd);
    }
    // 模式变化时通知 Gui 刷新提示
    void changed(pfn_changed cb, void* usd) {
        changed_cb = cb;
        changed_usd = usd;
    }
    // Windows 上预览是独立的 HWND：拖到它上面时 FLTK 把拖放事件发给它，不会发给主窗口
    void set_dnd_owner(DnDWindow* owner) { dnd_owner = owner; }
    // 新的帧：像素归调用方所有，绘制的时候才上传
    void set_image(const convert_frame_t* frame) {
        gl_renderer_update_picture(rdr, frame);
        redraw();
    }
    convert_image_mode_e get_mode() const { return mode; }
    // 当前模式下图片显示出来的尺寸：给提示用
    void get_picture_size(misc_size_t* size) { gl_renderer_get_picture_size(rdr, size); }

    void draw() override {
        gl_renderer_draw(rdr, this);
    }
    void resize(int x, int y, int w, int h) override {
        const misc_size_t size = { (uint32_t)w, (uint32_t)h };
        Fl_Gl_Window::resize(x, y, w, h);
        gl_renderer_resize(rdr, &size);
    }
    int handle(int event) override {
        if (dnd_owner && dnd_owner->dnd_handle(event)) return 1;
        if (!active()) return Fl_Gl_Window::handle(event);
        switch (event) {
        case FL_PUSH: {
            const int btn = Fl::event_button();
            if (FL_RIGHT_MOUSE == btn) {
                if (menu) {
                    // 菜单按钮是隐藏的子控件：把它挪到鼠标的位置，菜单就从那里弹出来
                    menu->position(x_root() - window()->x_root() + Fl::event_x(), y_root() - window()->y_root() + Fl::event_y());
                    menu->popup();
                }
                return 1;
            }
            if (FL_LEFT_MOUSE == btn) {
                dragging = true;
                drag_x = Fl::event_x();
                drag_y = Fl::event_y();
                return 1;
            }
            break;
        }
        case FL_DRAG:
            if (dragging) {
                // 鼠标坐标是 FLTK 单位，换算成设备像素
                const float scale = w() ? (float)pixel_w() / (float)w() : 1.0f;
                const int32_t dx = (int32_t)((Fl::event_x() - drag_x) * scale);
                const int32_t dy = (int32_t)((Fl::event_y() - drag_y) * scale);
                drag_x = Fl::event_x();
                drag_y = Fl::event_y();
                if (dx || dy) {
                    gl_renderer_scroll(rdr, dx, dy);
                    redraw();
                }
                return 1;
            }
            break;
        case FL_RELEASE:
            if (dragging) {
                dragging = false;
                return 1;
            }
            break;
        default:
            break;
        }
        return Fl_Gl_Window::handle(event);
    }
};

//
//  注意：顶层不能用 Fl_Double_Window。
//  它会先把整窗画到离屏位图再贴回窗口，GL 子窗口的输出会被贴掉。
//
class Gui : public DnDWindow {
    struct gui_widgets {
        GuiPreview* preview = nullptr;
        Fl_Button* btn_open = nullptr;
        Fl_Button* btn_toggle = nullptr;
        Fl_Slider* slider = nullptr;
        Fl_Value_Input* duration = nullptr;
        Fl_Choice* quality = nullptr;
        Fl_Button* btn_save = nullptr;
    } widgets;
    GuiToast* toast = nullptr;         // 窗口底部浮动的信息栏（非阻塞）
    Fl_Box* msg = nullptr;             // 预览和操作栏之间的信息栏
    Fl_Menu_Button* menu = nullptr;    // 预览的右键菜单

    // 保存线程送回 FLTK 线程的数据
    struct gui_save_done_t {
        Gui* gui;
        convert_worker_args_t* args;
        bool succ;
    };
    // 打开文件的线程数据：子线程解码，FLTK 线程接管结果
    struct gui_open_data_t {
        Gui* gui;
        std::vector<misc_string_ptr> files;
        std::vector<convert_image_ptr> frames;
    };

    std::vector<convert_image_ptr> frames;
    uint32_t curr = 0; // 当前显示的帧
    enum class state {
        idle, loading, ready, playing, saving
    } st = state::idle;

    // 子线程交给 FLTK 线程的回调数据：事件循环结束之后不会再有人来取，
    // 关闭窗口的时候要把还在里面的释放掉
    std::mutex pending_mtx;
    std::vector<gui_save_done_t*> pending_saves;
    std::vector<gui_open_data_t*> pending_opens;
#pragma region actions
    void set_current_frame(uint32_t idx) {
        if (idx < frames.size()) {
            widgets.preview->set_image(&frames[idx]->frame);
            curr = idx;
        }
        else {
            widgets.preview->set_image(nullptr);
            curr = 0;
        }
        widgets.slider->value(curr);
        update_frame_tooltip(curr);
    }

// 没有打开文件
    void set_state_idle() {
        set_widget_disabled("No file open");
        widgets.btn_open->activate();
        widgets.btn_open->tooltip("Open file");
        st = state::idle;
        update_frame_tooltip(0);  // 信息栏和它的 tooltip：No file open
    }
    // 正在打开文件
    void set_state_loading() {
        set_widget_disabled("Please wait...");
        update_message("Please wait...");
        st = state::loading;
    }
    // 保存按钮的提示：一张图和多张图能存的东西不一样
    void update_save_tooltip() {
        if (!widgets.btn_save) return;
        if (1 < frames.size())
            widgets.btn_save->tooltip("Save all frames as jxl/webp\nSave current frame as other formats");
        else
            widgets.btn_save->tooltip("Save as the chosen format, jxl by default");
    }
    // 打开完成：按帧数决定哪些控件可用
    void set_state_ready_core() {
        widgets.preview->activate();
        widgets.btn_open->activate();
        widgets.btn_open->tooltip("Open file");
        if (frames.size()) {
            // 播放和时长只有多帧的时候用得上，提示两种情况都要有
            widgets.btn_toggle->tooltip("Play");
            widgets.duration->tooltip("Frame duration(ms)");
            if (1 < frames.size()) {
                widgets.btn_toggle->activate();
                widgets.btn_toggle->label("@>");

                widgets.slider->activate();
                widgets.slider->range(0.0, frames.size() - 1.0);

                widgets.duration->activate();
            }
            widgets.quality->activate();
            widgets.quality->tooltip("Quality");
            widgets.btn_save->activate();
            update_save_tooltip();
        }
        st = state::ready;
        // 还原信息栏和滑块 / 预览的提示：保存的时候它们被改成了 Saving...
        update_frame_tooltip(curr);
    }
    void set_state_ready(uint32_t idx) {
        if (state::playing == st)
            Fl::remove_timeout(timer_cb, this);
        set_state_ready_core();
        set_current_frame(idx);
    }
    // 正在播放
    void set_state_playing() {
        if (1 < frames.size() && state::ready == st) {
            widgets.btn_toggle->label("@||");
            widgets.btn_toggle->tooltip("Pause");
            st = state::playing;
            Fl::add_timeout(widgets.duration->value() / 1000.0, timer_cb, this);
        }
    }
    // 正在保存：所有控件禁用
    void set_state_saving() {
        if (state::playing == st)
            Fl::remove_timeout(timer_cb, this);
        // if (tip) tip->hide();
        set_widget_disabled("Saving...");
        update_message("Saving...");
        st = state::saving;
    }
// 所有控件的指针都在 widgets 里，可以按数组遍历
    void set_widget_disabled(const char* tip) {
        static_assert(!(sizeof(widgets) % sizeof(Fl_Widget*)), "widgets size must be multiple of Fl_Widget*");
        const uint32_t cnt = sizeof(widgets) / sizeof(Fl_Widget*);
        for (uint32_t i = 0; i < cnt; ++i) {
            Fl_Widget* pw = ((Fl_Widget**)&widgets)[i];
            pw->tooltip(tip);
            pw->deactivate();
        }
    }
// 更新滑块和预览区域的提示：没有文件 / 1 个文件 / 多个文件
    void update_frame_tooltip(uint32_t idx) {
        static const char* const formats[] = { "GRAY", "GRAYA", "RGB", "RGBA" };
        static char buff[DEF_GUI_BUFF_SIZE];
        if (frames.size()) {
            const convert_image_t* img;
            uint32_t left;
            std::memset(buff, 0, sizeof(buff));
            if (1 < frames.size() && idx < frames.size()) {
                img = frames[idx].get();
                left = std::snprintf(buff, sizeof(buff), "%u/%u\n%s\n%u*%u", idx + 1, (uint32_t)frames.size(), img->path.name, img->frame.width, img->frame.height);
            }
            else {
                img = frames[0].get();
                left = std::snprintf(buff, sizeof(buff), "%s\n%u*%u", img->path.name, img->frame.width, img->frame.height);
                idx = 0;
            }
            // 文件名很长的时候前面的 snprintf 可能已经写满了：后面的追加不能越界
            if (sizeof(buff) - 1 < left) left = sizeof(buff) - 1;
            // 铺满 / 适应：再补上缩放之后的尺寸
            if (widgets.preview->get_mode()) {
                misc_size_t size;
                widgets.preview->get_picture_size(&size);
                left += std::snprintf(buff + left, sizeof(buff) - left, "|%u*%u", size.width, size.height);
                if (sizeof(buff) - 1 < left) left = sizeof(buff) - 1;
            }
            if (img->frame.format < misc_array_len(formats))
                std::snprintf(buff + left, sizeof(buff) - left, "\n%s", formats[img->frame.format]);
            else
                std::snprintf(buff + left, sizeof(buff) - left, "\nUNKNOWN");
            widgets.slider->tooltip(buff);
            widgets.preview->tooltip(buff);
            update_message(buff);
            return;
        }
        widgets.slider->tooltip("No file open");
        widgets.preview->tooltip("No file open");
        update_message("No file open");
    }
// 信息栏：显示滑块 / 预览的提示，换行符换成 |；没有文件的时候显示 No file open
//   tooltip 用没有压平的原文：信息栏放不下的部分（文件名、尺寸、格式）鼠标停上去就能看到
    void update_message(const char* text) {
        if (!msg) return;
        static char buff[DEF_GUI_BUFF_SIZE];
        std::memset(buff, 0, sizeof(buff));
        std::strncpy(buff, text, sizeof(buff));
        char* token = std::strstr(buff, "\n");
        while (token) {
            *token = '|';
            token = std::strstr(token + 1, "\n");
        }
        msg->label(buff);
        msg->tooltip(text);
    }
    // 打开文件：解码很慢，放到子线程里做，完成后回 FLTK 线程
    //   正在打开 / 保存的时候不能换掉 frames：保存线程还在读里面的像素
    void open_files(std::vector<misc_string_ptr>&& files) {
        if (files.empty() || state::loading == st || state::saving == st) [[unlikely]] return;
        gui_open_data_t* data = new gui_open_data_t{ this, std::move(files), {} };
        std::thread([data]() {
            data->frames = convert_image_new_all(data->files);
            Fl::awake(open_done_cb, data);
        }).detach();
        set_state_loading();
    }
    // 拖放进来的文件：只留下打开对话框里列出的格式，别的文件会把现在的预览清空
    void on_drop_files(std::vector<misc_string_ptr>&& files) override {
        if (state::loading == st || state::saving == st) {
            if (toast) toast->error("Background task running, please try again later");
            return;
        }
        std::vector<misc_string_ptr> picked;
        for (const auto& file : files) {
            if (misc_check_file_support(file.get()))
                picked.emplace_back(file.get());
        }
        if (picked.empty()) {
            if (toast) toast->error("No file to open");
            return;
        }
        open_files(std::move(picked));
    }
#pragma endregion actions
#pragma region callbacks
    // FLTK 线程：还原控件和信息栏，成功弹 toast.success，失败弹 toast.error
    static void save_done_cb(void* usd) {
        char buff[DEF_GUI_BUFF_SIZE] = {};
        convert_worker_args_t* args = static_cast<convert_worker_args_t*>(usd);
        Gui* gui = static_cast<Gui*>(args->usd);
        if (args->succ) {
            std::snprintf(buff, sizeof(buff), "%s%s", "Saved:", args->path);
            if (gui->toast)
                gui->toast->success(buff);
            misc_ding();
        }
        else {
            std::snprintf(buff, sizeof(buff), "%s%s", "Failed:", args->path);
            if (gui->toast)
                gui->toast->error(buff);
        }
        gui->set_state_ready_core();
        convert_worker_args_free(args);
    }
    // 保存线程的回调：控件和定时器只能在 FLTK 线程里动，把结果送回主线程
    static void save_notify_cb(convert_worker_args_t* args, bool succ, void* usd) {
        args->succ = succ;
        Fl::awake(save_done_cb, args);
    }
    // FLTK 线程：接管解码结果并刷新控件
    static void open_done_cb(void* usd) {
        if (!usd) return;
        gui_open_data_t* data = static_cast<gui_open_data_t*>(usd);
        Gui* gui = data->gui;
        gui->frames = std::move(data->frames);
        gui->set_state_ready(0);
        delete data;
    }
    static void btn_open_cb(Fl_Widget* w, void* usd) {
        Gui* gui = static_cast<Gui*>(usd);
        if (state::idle != gui->st && state::ready != gui->st) {
            if (state::playing != gui->st)
                return;
            btn_toggle_cb(w, usd);
        }
        auto dir = misc_get_home_path();
        char* picked = tinyfd_openFileDialog("Open images", (char*)dir.get(), misc_array_len(def_open_filters), def_open_filters, "Images", 1);
        if (!picked) return;
        char *sp, *token = strtok_r(picked, "|", &sp);
        std::vector<misc_string_ptr> files;
        while (token) {
            if (misc_check_file_support(token))
                files.emplace_back(token);
            token = strtok_r(NULL, "|", &sp);
        }

        gui->open_files(std::move(files));
    }
    static void btn_save_cb(Fl_Widget* w, void* usd) {
        Gui* gui = static_cast<Gui*>(usd);
        if (state::ready != gui->st || !gui->frames.size()) {
            if (state::playing != gui->st)
                return;
            btn_toggle_cb(w, usd);
        }

        char folder[MAX_PATH] = {};
        memcpy(folder, gui->frames[gui->curr]->path.path, gui->frames[gui->curr]->path.name - gui->frames[gui->curr]->path.path);
        char* path = tinyfd_saveFileDialog("Save", folder, (int)misc_array_len(def_save_filters), def_save_filters, NULL);
        if (!path) return;
        // 目标格式只看后缀名，认不出来的一律存 jxl（单帧也可以）
        codec_format_e format = codec_format_from_ext(path);
        if (!codec_format_support(format)) format = CODEC_FORMAT_JXL;
        // 后缀名要和格式对得上
        const char* ext = codec_format_ext(format);
        const char* dot = strrchr(path, '.');
        if (!dot) {
            const uint32_t len = (uint32_t)strnlen(path, MAX_PATH);
            std::memcpy(path + len, ext, std::strlen(ext) + 1);
        }
        else if (misc_strncasecmp(dot, ext, std::strlen(ext) + 1))
            std::memcpy(path + (dot - path), ext, std::strlen(ext) + 1);

        codec_writer_quality_e quality = (codec_writer_quality_e)gui->widgets.quality->value();
        if (codec_format_support_multi_frame(format)) {
            // jxl / webp 存所有的帧，其它的格式只存当前帧
            const uint32_t duration = 1 < gui->frames.size() ? static_cast<uint32_t>(gui->widgets.duration->value()) : 0;
            convert_worker_args_t* args = convert_worker_args_new(quality, duration, path, save_notify_cb, gui);
            convert_images_to_codec(&gui->frames, args, format);
        }
        else {
            convert_worker_args_t* args = convert_worker_args_new(quality, 0, path, save_notify_cb, gui);
            convert_image_to_codec(gui->frames[gui->curr], args, format);
        }
        gui->set_state_saving();
    }

    static void btn_toggle_cb(Fl_Widget* w, void* usd) {
        Gui* gui = static_cast<Gui*>(usd);
        if (1 < gui->frames.size()) {
            if (state::playing == gui->st) {
                gui->set_state_ready_core();    // 例外：不能修改现在的 idx
                Fl::remove_timeout(timer_cb, gui);
                return;
            }
            gui->set_state_playing();
        }
    }

    static void slider_change_cb(Fl_Widget* w, void* usd) {
        Gui* gui = static_cast<Gui*>(usd);
        Fl_Slider* slider = static_cast<Fl_Slider*>(w);
        if (state::playing == gui->st) {
            Fl::remove_timeout(timer_cb, gui);
            gui->st = state::ready;
        }
        gui->set_current_frame(slider->value());
    }
    static void timer_cb(void* usd) {
        Gui* gui = static_cast<Gui*>(usd);
        if (1 < gui->frames.size() && state::playing == gui->st) {
            gui->set_current_frame((gui->curr + 1) % (uint32_t)gui->frames.size());
            Fl::repeat_timeout(gui->widgets.duration->value() / 1000.0, timer_cb, gui);
        }
    }
#pragma endregion callbacks

    static void preview_changed_cb(void* usd) {
        Gui* gui = static_cast<Gui*>(usd);
        if (state::ready != gui->st) return;
        gui->update_frame_tooltip(gui->curr);
    }

public:
    Gui() : DnDWindow(DEF_GUI_MIN_WIDTH, DEF_GUI_MIN_HEIGHT, DEF_GUI_WINDOW_TITLE) {
        Fl_Flex* root = new Fl_Flex(0, 0, DEF_GUI_MIN_WIDTH, DEF_GUI_MIN_HEIGHT, Fl_Flex::VERTICAL);
        root->margin(DEF_GUI_GAP);

        // 预览的分组：有边框，可以改变大小
        Fl_Flex* pv = new Fl_Flex(0, 0, 1, 1, Fl_Flex::VERTICAL);
        pv->box(FL_ENGRAVED_BOX);
        pv->margin(DEF_GUI_GAP);
        widgets.preview = new GuiPreview(0, 0, 1, 1);
        widgets.preview->changed(preview_changed_cb, this);
        widgets.preview->set_dnd_owner(this);
        pv->resizable(widgets.preview);
        pv->end();

        // 信息栏：在预览和操作栏之间，显示滑块 / 预览的提示
        msg = new Fl_Box(0, 0, 1, 1);
        msg->box(FL_NO_BOX);
        msg->align(FL_ALIGN_LEFT | FL_ALIGN_INSIDE | FL_ALIGN_CLIP);

        Fl_Flex* act = new Fl_Flex(0, 0, 1, 1, Fl_Flex::HORIZONTAL);
        widgets.btn_open = new Fl_Button(0, 0, 1, 1, "@fileopen");
        widgets.btn_open->callback(btn_open_cb, this);

        widgets.btn_toggle = new Fl_Button(0, 0, 1, 1, "@>");
        widgets.btn_toggle->callback(btn_toggle_cb, this);

        widgets.slider = new Fl_Slider(0, 0, 1, 1);
        widgets.slider->when(FL_WHEN_CHANGED);
        widgets.slider->type(FL_HORIZONTAL);
        widgets.slider->step(1.0);
        widgets.slider->callback(slider_change_cb, this);

        widgets.duration = new Fl_Value_Input(0, 0, 1, 1);
        widgets.duration->range(DEF_JXL_MIN_DURATION, DEF_JXL_MAX_DURATION);
        widgets.duration->step(10.0);
        widgets.duration->value(DEF_JXL_MIN_DURATION);

        widgets.quality = new Fl_Choice(0, 0, 1, 1);
        for (uint32_t i = 0; i < misc_array_len(def_quality_names); i++)
            widgets.quality->add(def_quality_names[i]);
        widgets.quality->value(0);


        widgets.btn_save = new Fl_Button(0, 0, 1, 1, "@filesave");
        widgets.btn_save->callback(btn_save_cb, this);

        act->fixed(widgets.btn_open, DEF_GUI_BTN_SIZE);
        act->fixed(widgets.btn_toggle, DEF_GUI_BTN_SIZE);
        act->resizable(widgets.slider);
        act->fixed(widgets.duration, 60);
        act->fixed(widgets.quality, 90);
        act->fixed(widgets.btn_save, DEF_GUI_BTN_SIZE);
        act->end();

        root->resizable(pv);
        root->fixed(msg, DEF_GUI_BTN_SIZE);
        root->fixed(act, DEF_GUI_BTN_SIZE);
        root->end();

        // 右键菜单是窗口的子控件：放在 root 之后，不参与弹性布局
        menu = new Fl_Menu_Button(0, 0, 1, 1);
        menu->hide();
        widgets.preview->set_menu(menu);

        // 底部信息栏是主窗口的子窗口：同样不参与 root 布局，浮在其他控件上面
        toast = new GuiToast(this, DEF_GUI_MIN_WIDTH, DEF_GUI_TOAST_HEIGHT);
        toast->hide();
        end();

        resizable(root);
        size_range(DEF_GUI_MIN_WIDTH, DEF_GUI_MIN_HEIGHT, DEF_GUI_MAX_WIDTH, DEF_GUI_MAX_HEIGHT);

        // 关窗口的时候要自己判断能不能关（正在打开 / 保存的时候要问一下）
        callback(close_cb, this);
        set_state_idle();
    }
    ~Gui() {
        delete toast;
    }
    static void close_cb(Fl_Widget* w, void* usd) {
        Gui* gui = static_cast<Gui*>(usd);
        if (state::loading == gui->st || state::saving == gui->st) {
            if (!tinyfd_messageBox("Quit", "Background task is running.\nQuit anyway?", "yesno", "question", 0))
                return;
        }
        w->hide();
    }

    void resize(int x, int y, int w, int h) override {
        Fl_Window::resize(x, y, w, h);
        if (toast) toast->sync();
        if (state::ready != st) return;
        update_frame_tooltip(curr);
    }
    // 主窗口显示 / 激活时让信息栏同步，隐藏时一起收起来
    int handle(int event) override {
        switch (event) {
        case FL_SHOW:
        case FL_FOCUS:
            if (toast) toast->sync();
            break;
        case FL_HIDE:
            if (toast) toast->hide();
            break;
        default:
            break;
        }
        return DnDWindow::handle(event);
    }
};

#pragma endregion // gui

int main(int argc, char** argv) {
#ifdef _WIN32
    setlocale(LC_ALL, ".utf-8");
#endif

    if (1 < argc) {
        if (convert_run_from_args(argc, argv))
            return EXIT_SUCCESS;
        return EXIT_FAILURE;
    }

    Gui gui;
    gui.show();
    // 在 POSIX 平台上 Fl::awake() 需要先调用 Fl::lock() 初始化线程通信管道
    Fl::lock();
    return Fl::run();
}
