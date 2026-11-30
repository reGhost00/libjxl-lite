/*
 * imgw_cli - convert a picture from one format into another one.
 *
 *   imgw_cli [options] <input>
 *
 * The input can be any format the library is able to read (jpeg, jpeg xl,
 * png, qoi and everything stb_image understands), the output format is
 * taken from the extension of the output file (or from the -t option).
 *
 * When the input (or the output) is not given on the command line, a file
 * dialog is shown.  The usage is printed only when the user cancels.
 *
 *   -o, --output <file>    the output file
 *   -t, --type <fmt>       jpg | jxl | png | qoi | bmp | tga
 *   -q, --quality <0..5>   0 lossless, 1 lowest, 2 low, 3 default,
 *                          4 high, 5 highest
 *   -h, --help             this text
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "img.h"
#include "tinyfiledialogs.h"

#define APP_PATH_MAX 4096

// 打开和保存的对话框里面可以看到的文件
static const char* const g_img_filters[] = { "*.jpg", "*.jpeg", "*.jxl", "*.png", "*.qoi", "*.bmp", "*.tga" };
#define APP_FILTER_CNT (sizeof(g_img_filters) / sizeof(g_img_filters[0]))

typedef struct _app_options {
    char input[APP_PATH_MAX];
    char output[APP_PATH_MAX];
    int have_output;
    imgw_codec_format_e codec;
    imgw_writer_quality_e quality;
} app_options_t;

static const char* app_codec_name(imgw_codec_format_e codec) {
    switch (codec) {
    case IMGW_CODEC_FORMAT_JPEG: return "jpeg";
    case IMGW_CODEC_FORMAT_JXL: return "jxl";
    case IMGW_CODEC_FORMAT_PNG: return "png";
    case IMGW_CODEC_FORMAT_QOI: return "qoi";
    case IMGW_CODEC_FORMAT_BMP: return "bmp";
    case IMGW_CODEC_FORMAT_TGA: return "tga";
    default: break;
    }
    return "unknown";
}

static const char* app_color_name(imgw_color_format_e color) {
    switch (color) {
    case IMGW_COLOR_FORMAT_GRAY: return "gray";
    case IMGW_COLOR_FORMAT_GRAYA: return "gray+alpha";
    case IMGW_COLOR_FORMAT_RGB: return "rgb";
    case IMGW_COLOR_FORMAT_RGBA: return "rgb+alpha";
    default: break;
    }
    return "unknown";
}

static bool app_str_ieq(const char* a, const char* b) {
    while (*a && *b) {
        const char ca = (*a >= 'A' && *a <= 'Z') ? (char)(*a - 'A' + 'a') : *a;
        const char cb = (*b >= 'A' && *b <= 'Z') ? (char)(*b - 'A' + 'a') : *b;
        if (ca != cb) return false;
        a++;
        b++;
    }
    return *a == *b;
}

static void app_strcpy(char* dst, size_t size, const char* src) {
    if (!size) return;
    size_t len = strlen(src);
    if (len >= size) len = size - 1;
    memcpy(dst, src, len);
    dst[len] = '\0';
}

/**
 * Take the format of the file from its extension.
 */
static imgw_codec_format_e app_codec_from_path(const char* path) {
    const char* dot = strrchr(path, '.');
    if (!dot) return IMGW_CODEC_FORMAT_UNKNOW;
    if (app_str_ieq(dot, ".jpg") || app_str_ieq(dot, ".jpeg")) return IMGW_CODEC_FORMAT_JPEG;
    if (app_str_ieq(dot, ".jxl")) return IMGW_CODEC_FORMAT_JXL;
    if (app_str_ieq(dot, ".png")) return IMGW_CODEC_FORMAT_PNG;
    if (app_str_ieq(dot, ".qoi")) return IMGW_CODEC_FORMAT_QOI;
    if (app_str_ieq(dot, ".bmp")) return IMGW_CODEC_FORMAT_BMP;
    if (app_str_ieq(dot, ".tga")) return IMGW_CODEC_FORMAT_TGA;
    return IMGW_CODEC_FORMAT_UNKNOW;
}

static bool app_parse_codec(const char* text, imgw_codec_format_e* codec) {
    if (!text) return false;
    if (app_str_ieq(text, "jpg") || app_str_ieq(text, "jpeg")) {
        *codec = IMGW_CODEC_FORMAT_JPEG;
        return true;
    }
    if (app_str_ieq(text, "jxl")) {
        *codec = IMGW_CODEC_FORMAT_JXL;
        return true;
    }
    if (app_str_ieq(text, "png")) {
        *codec = IMGW_CODEC_FORMAT_PNG;
        return true;
    }
    if (app_str_ieq(text, "qoi")) {
        *codec = IMGW_CODEC_FORMAT_QOI;
        return true;
    }
    if (app_str_ieq(text, "bmp")) {
        *codec = IMGW_CODEC_FORMAT_BMP;
        return true;
    }
    if (app_str_ieq(text, "tga")) {
        *codec = IMGW_CODEC_FORMAT_TGA;
        return true;
    }
    return false;
}

static void app_print_usage() {
    printf("imgw_cli - convert a picture from one format into another one\n"
           "\n"
           "  imgw_cli [options] <input>\n"
           "\n"
           "  没有给出输入文件的时候会弹出打开文件的对话框，没有给出输出文件\n"
           "  的时候会弹出保存文件的对话框，取消的时候才会打印这个说明。\n"
           "\n"
           "  -o, --output <file>    the output file\n"
           "  -t, --type <fmt>       jpg | jxl | png | qoi | bmp | tga\n"
           "  -q, --quality <0..5>   0 lossless, 1 lowest, 2 low, 3 default,\n"
           "                        4 high, 5 highest\n"
           "  -h, --help             this text\n");
}

// 参数解析的结果
#define APP_PARSE_ERROR (-1)
#define APP_PARSE_OK 0
#define APP_PARSE_HELP 1

static int app_parse_args(app_options_t* opt, int argc, char** argv) {
    for (int i = 1; i < argc; i++) {
        const char* arg = argv[i];
        if (0 == strcmp(arg, "-h") || 0 == strcmp(arg, "--help")) {
            return APP_PARSE_HELP;
        }
        if (0 == strcmp(arg, "-o") || 0 == strcmp(arg, "--output")) {
            if (i + 1 >= argc) {
                printf("%s: the argument is missing\n", arg);
                return APP_PARSE_ERROR;
            }
            app_strcpy(opt->output, sizeof(opt->output), argv[++i]);
            opt->have_output = 1;
            continue;
        }
        if (0 == strcmp(arg, "-t") || 0 == strcmp(arg, "--type")) {
            if (i + 1 >= argc || !app_parse_codec(argv[i + 1], &opt->codec)) {
                printf("%s: unknown format\n", arg);
                return APP_PARSE_ERROR;
            }
            i++;
            continue;
        }
        if (0 == strcmp(arg, "-q") || 0 == strcmp(arg, "--quality")) {
            if (i + 1 >= argc) {
                printf("%s: the argument is missing\n", arg);
                return APP_PARSE_ERROR;
            }
            const int quality = atoi(argv[++i]);
            if (quality < 0 || quality >= (int)IMGW_WRITER_QUALITY_CNT) {
                printf("%s: the quality has to be between 0 and %d\n", arg, (int)IMGW_WRITER_QUALITY_CNT - 1);
                return APP_PARSE_ERROR;
            }
            opt->quality = (imgw_writer_quality_e)quality;
            continue;
        }
        if (arg[0] == '-' && arg[1]) {
            printf("unknown option: %s\n", arg);
            return APP_PARSE_ERROR;
        }
        if (!opt->input[0]) app_strcpy(opt->input, sizeof(opt->input), arg);
        else {
            printf("too many input files: %s\n", arg);
            return APP_PARSE_ERROR;
        }
    }
    return APP_PARSE_OK;
}

/**
 * The default name of the result: the name of the input with another
 * extension.
 */
static void app_make_default_output(const char* input, imgw_codec_format_e codec, char* output, size_t size) {
    app_strcpy(output, size, input);
    // 去掉扩展名，目录里的点要保留
    char* base = output + strlen(output);
    while (base > output) {
        const char c = base[-1];
        if ('.' == c) {
            base--;
            break;
        }
        if ('/' == c || '\\' == c) break;
        base--;
    }
    *base = '\0';
    const char* ext = ".png";
    switch (codec) {
    case IMGW_CODEC_FORMAT_JPEG: ext = ".jpg"; break;
    case IMGW_CODEC_FORMAT_JXL: ext = ".jxl"; break;
    case IMGW_CODEC_FORMAT_PNG: ext = ".png"; break;
    case IMGW_CODEC_FORMAT_QOI: ext = ".qoi"; break;
    case IMGW_CODEC_FORMAT_BMP: ext = ".bmp"; break;
    case IMGW_CODEC_FORMAT_TGA: ext = ".tga"; break;
    default: break;
    }
    const size_t len = strlen(output);
    if (len + strlen(ext) + 1 > size) return;
    strcpy(output + len, ext);
}

/**
 * Ask the user for the input file, NULL when the dialog is cancelled.
 */
static char* app_ask_input(void) {
    char* path = tinyfd_openFileDialog("Open image", NULL, (int)APP_FILTER_CNT, g_img_filters, "Image files", 0);
    if (!path || !path[0]) return NULL;
    return path;
}

/**
 * Ask the user where to save the result, NULL when the dialog is cancelled.
 */
static char* app_ask_output(const char* default_path) {
    char* path = tinyfd_saveFileDialog("Save image as", default_path, (int)APP_FILTER_CNT, g_img_filters, "Image files");
    if (!path || !path[0]) return NULL;
    return path;
}

int main(int argc, char** argv) {
    app_options_t opt;
    memset(&opt, 0, sizeof(opt));
    opt.quality = IMGW_WRITER_QUALITY_DEFAULT;

    const int parsed = app_parse_args(&opt, argc, argv);
    if (APP_PARSE_HELP == parsed) {
        app_print_usage();
        return 0;
    }
    if (APP_PARSE_ERROR == parsed) {
        app_print_usage();
        return -1;
    }

    // 没有输入文件的时候弹框选一个
    if (!opt.input[0]) {
        char* path = app_ask_input();
        if (!path) {
            // 用户取消了
            app_print_usage();
            return -1;
        }
        app_strcpy(opt.input, sizeof(opt.input), path);
        free(path);
    }

    // 读进来
    imgw_reader_t* rd = imgw_reader_new_from_path(opt.input);
    if (!rd) {
        printf("cannot read %s: %s\n", opt.input, imgw_get_status_string(imgw_get_last_error()));
        return -1;
    }
    imgw_info_t info;
    memset(&info, 0, sizeof(info));
    if (!imgw_reader_query_info(rd, &info)) {
        printf("cannot query info of %s: %s\n", opt.input, imgw_get_status_string(imgw_get_last_error()));
        imgw_reader_free(rd);
        return -1;
    }
    uint32_t size = 0;
    uint8_t* pixels = imgw_reader_unref_to_blob(rd, &size);
    if (!pixels) {
        printf("cannot decode %s: %s\n", opt.input, imgw_get_status_string(imgw_get_last_error()));
        return -1;
    }
    printf("%s: %s, %ux%u, %s\n", opt.input, app_codec_name(info.codec), info.width, info.height, app_color_name(info.color));

    // 没有输出文件的时候弹框选一个
    if (!opt.have_output) {
        char default_path[APP_PATH_MAX];
        app_make_default_output(opt.input, info.codec, default_path, sizeof(default_path));
        char* path = app_ask_output(default_path);
        if (!path) {
            // 用户取消了
            imgw_free(pixels);
            app_print_usage();
            return -1;
        }
        app_strcpy(opt.output, sizeof(opt.output), path);
        free(path);
        opt.have_output = 1;
    }

    // 输出格式：命令行优先，其次是输出文件的扩展名
    imgw_codec_format_e codec = opt.codec;
    if (IMGW_CODEC_FORMAT_UNKNOW == codec) codec = app_codec_from_path(opt.output);
    if (IMGW_CODEC_FORMAT_UNKNOW == codec) {
        printf("cannot know the format of the result, use -t or -o\n");
        imgw_free(pixels);
        app_print_usage();
        return -1;
    }

    // 写出去
    imgw_writer_t* wr = imgw_writer_new(codec);
    if (!wr) {
        printf("cannot create the writer: %s\n", imgw_get_status_string(imgw_get_last_error()));
        imgw_free(pixels);
        return -1;
    }
    imgw_writer_args_u args;
    memset(&args, 0, sizeof(args));
    args.input.quality = opt.quality;
    args.input.width = info.width;
    args.input.height = info.height;
    args.input.channels = imgw_format_channels(info.color);
    const imgw_status_e st = imgw_writer_write_with_path(wr, pixels, opt.output, &args);
    imgw_writer_unref(wr);
    imgw_free(pixels);
    if (IMGW_STATUS_OK != st) {
        printf("cannot write %s: %s\n", opt.output, imgw_get_status_string(st));
        return -1;
    }
    printf("%s written\n", opt.output);
    return 0;
}
