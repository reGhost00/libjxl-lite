# libjxl-lite

<img src="assets/jxl.svg" width="100" align="right" alt="JXL logo">

[English](README.md)

`libjxl-lite` 是 [libjxl](https://github.com/libjxl/libjxl) 的精简 fork，面向需要以子模块或轻量静态库方式嵌入 JPEG XL 编解码器的项目。
项目还在 [`wrap/`](wrap/) 中增加了统一图像编解码封装和一个转换工具。

- 核心基线：上游 libjxl **0.12.0**
- 本 fork 新增：`jxlw`（JPEG + JPEG XL）、`imgw`（增加 PNG / QOI / WebP / BMP / TGA）、内置 `webplite`、可选内存池，以及 `jxlw.convert`（命令行 + FLTK 图形界面）

## 与上游的差异

1. 仅构建核心编码/解码库；上游的 tools、tests、extras、benchmark 和安装规则已移除或禁用。
2. 仅构建静态库（`BUILD_SHARED_LIBS=OFF`），没有 install 规则。
3. 颜色管理固定使用内置 `skcms`；`highway`、`brotli`、`skcms` 均从仓库内子模块构建。
4. 封装层的 JPEG 支持来自仓库内的 `lib/jpegli/`，由 fork 自有的 `cmake/jpegli.cmake` 构建（不使用 libjpeg-turbo 库，只使用 `third_party/libjpeg-turbo/` 中 vendored 的头文件）。
5. 所有 fork 新增功能都位于 `wrap/` 以及 `lib/` 之外的 fork 自有构建文件中，因此更新上游核心时基本不会冲突。
6. 目标工具链：较新的 GCC / Clang（支持 C23 / C++26；核心 libjxl 在无 C++26 时可回退到 C++17），主要面向 Windows（MSYS2 / MinGW）和 Linux 的 x86_64。不支持 MSVC。

## 组件

| 组件 | CMake target | 公开头文件 | 说明 |
|------|--------------|------------|------|
| libjxl 核心 | `jxl`、`jxl_dec`、`jxl_cms`、`jxl_threads` | `lib/include/jxl/*.h` | 上游 JPEG XL 编解码器、CMS 和线程运行器 |
| jpegli | `jpegli-static` | 内部使用 | 仓库内 JPEG 编解码器，作为 `jxlw` 的 JPEG 后端 |
| `jxlw` | `jxlw` | `wrap/jxlw.h` | 纯 C、stb 风格的 JPEG / JPEG XL 统一 API |
| `imgw` | `imgw`、`webplite` | `wrap/imgw/imgw.h` | 在 `jxlw` 基础上增加 PNG、QOI、WebP、BMP、TGA |
| 内存池 | `slim` 或 `rpmalloc` | - | `jxlw` / `imgw` / `webplite` 可选共享分配器 |
| `jxlw.convert` | `jxlw.convert` | `wrap/tools/main.cc` | 命令行及 FLTK 图形界面转换工具 |

### `wrap/jxlw`

- 用一套 C API 封装 libjxl（JPEG XL）与 lib/jpegli（JPEG）。
- 饿汉式 reader（`jxlw_reader_new*`）：创建时解码整个码流并保留所有帧，读取时返回像素拷贝。
- 饿汉式 writer（`jxlw_writer_new` + `jxlw_writer_add_frame` + `jxlw_writer_unref*`）：释放时编码。JPEG 只支持灰度/RGB；JPEG XL 支持 alpha 和多帧动画。
- 支持文件、内存 blob 和自定义 VFS；支持自定义分配器、日志处理器、状态码以及 C++ RAII 辅助接口（`namespace jxlw`）。
- `wrap/srcs/jxlimg_jpeg.cc` 为 jpegli 安装了基于 `setjmp`/`longjmp` 的错误处理器，损坏文件不会导致进程 `exit()`。

### `wrap/imgw`

- 与 `jxlw` 使用相同的 reader/writer 模型和接口风格，函数前缀为 `imgw_`。
- 支持格式：

| 格式 | 解码 | 编码 | 多帧 |
|------|------|------|------|
| JPEG | 是 | 是 | 否 |
| JPEG XL | 是 | 是 | 是 |
| PNG | 是 | 是 | 否 |
| QOI | 是 | 是 | 否 |
| WebP | 是 | 是 | 是 |
| BMP / TGA | 是 | 是 | 否 |

- 后端：`jxlw`（JPEG/JPEG XL）、`spng` + 内置 `miniz`（PNG）、`qoi.h`、`webplite`（WebP）、`stb_image` / `stb_image_write`（BMP/TGA 以及兜底解码）。
- 内置 `webplite`（`wrap/comm/wpl`）是单文件 WebP 编解码实现，带 SSE2 / SSE4.1 / AVX2 / NEON 检测与 C 回退。
- 像素格式为 8-bit 交错的 GRAY / GRAYA / RGB / RGBA；不暴露 ICC/EXIF 等元数据。

### 内存池

- `JXLW_BUILD_WITH_HOARD=ON`：使用内嵌的 `slim` Hoard 分配器（`wrap/comm/slim`）。
- `JXLW_BUILD_WITH_RPMALLOC=ON`：使用 `rpmalloc`（`wrap/comm/alloc`，用于支持 Android）。
- 两个选项互斥。Debug 构建会开启 `jxlw` 和 `jxlw.convert` 的分配跟踪/泄漏报告。

### `jxlw.convert`

命令行模式：

```text
jxlw.convert [options] <input>
  -o, --output <path>   输出路径；默认把输入文件后缀换成另一种格式
  -q, --quality <0-5>   质量：0 = 无损（默认），1 = 最低 .. 5 = 最高
  -d, --duration <ms>   动画每帧时长（10..320，默认 10）
  -h, --help            显示帮助
```

- 命令行模式只保存动画的第一帧（会打印提示）；保存所有帧请使用 GUI 模式。
- 未指定输出路径时，非 JXL 输入输出为 `.jxl`，JXL 输入输出为 `.jpg`。
- 不带参数运行时打开 FLTK 图形界面：多文件预览、拖放、右键菜单切换缩放/对齐方式、动画播放、后台异步加载/保存，并支持把 JXL/WebP 的所有帧一起保存。
- 仅启用 `jxlw` 时支持 JPEG/JXL；启用 `imgw` 时支持 JPEG/JXL/PNG/QOI/WebP/BMP/TGA（只有 JXL/WebP 支持多帧）。

## 目录结构

```text
lib/                 核心 libjxl + lib/jpegli（上游同步区）
lib/include/jxl/     公开的 JPEG XL 头文件
third_party/         brotli / highway / skcms 子模块，vendored libjpeg-turbo 头文件
cmake/               fork 自有构建模块，包括 cmake/jpegli.cmake
wrap/                fork 新增内容：
  jxlw.h、srcs/        jxlw：JPEG + JPEG XL 统一 C API
  imgw/                imgw：扩展图像编解码（PNG/QOI/WebP/BMP/TGA）
  comm/                vendored 工具和编解码器（cter、cargs、spng、miniz、qoi、
                       stb、wpl/webplite、glad、tinyfiledialogs、slim、rpmalloc）
  tools/main.cc        jxlw.convert
docs/                设计及上游同步文档（中文）
CMakePresets.json    libjxl / jxlw / imgw 的 Debug/Release preset
```

## 构建

### 依赖

- CMake >= 4.0、Ninja、较新的 GCC 或 Clang（Windows 上为 MSYS2 UCRT64 / MinGW，Linux 上为 GCC / Clang）。
- 先初始化子模块：

```bash
git submodule update --init --recursive
```

- 构建 `jxlw.convert` 需要 FLTK（`find_package(FLTK REQUIRED)`）。Linux 上还需要 pkg-config 找到 `cairo`、`egl`、`gl`、`x11`。GUI 预览需要 OpenGL 4.6。
- 不依赖系统的 zlib / libpng / libwebp / libjpeg：PNG 使用内置 `spng` + `miniz`，WebP 使用 `webplite`，JPEG 使用 `jpegli`。

### 使用 Preset

所有 configure preset 都共用 `build/` 目录。常用配置：

| Preset | 构建内容 |
|--------|----------|
| `libjxl-debug` / `libjxl-release` | 仅核心 libjxl + jpegli |
| `jxlw-debug` / `jxlw-release` | 核心 + `jxlw` |
| `jxlw-release-with-tool` | `jxlw` + `jxlw.convert` |
| `imgw-debug` / `imgw-release` | 核心 + `jxlw` + `imgw` + `webplite` |
| `imgw-release-with-tool` | `imgw` + `jxlw.convert` |

Debug/Release 下都还有带 `-with-hoard`、`-with-rpmalloc`、`-with-hoard-and-tool`、`-with-rpmalloc-and-tool` 的组合 preset。

```bash
# 仅 JPEG + JPEG XL 封装
cmake --preset jxlw-release-with-tool
cmake --build --preset jxlw-release-with-tool

# 全格式 + 转换工具（推荐）
cmake --preset imgw-release-with-tool
cmake --build --preset imgw-release-with-tool
```

工具输出位置为 `build/wrap/tools/jxlw.convert`（Windows 下为 `jxlw.convert.exe`）。

### 手动配置

```bash
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DJXLL_BUILD_WITH_WRAP=ON \
  -DJXLW_BUILD_WITH_IMGW=ON \
  -DJXLW_BUILD_WITH_TOOLS=ON
cmake --build build --target jxlw.convert
```

| 选项 | 默认值 | 说明 |
|------|--------|------|
| `JXLL_BUILD_WITH_WRAP` | `OFF` | 构建 `wrap/jxlw` |
| `JXLW_BUILD_WITH_IMGW` | `OFF` | 在 `jxlw` 之上构建 `imgw` + `webplite`（需要 `JXLL_BUILD_WITH_WRAP=ON`） |
| `JXLW_BUILD_WITH_HOARD` | `OFF` | 使用 `slim` Hoard 分配器 |
| `JXLW_BUILD_WITH_RPMALLOC` | `OFF` | 使用 `rpmalloc` 分配器 |
| `JXLW_BUILD_WITH_TOOLS` | `OFF` | 构建 `jxlw.convert`（需要 `JXLL_BUILD_WITH_WRAP=ON`） |
| `JXLW_FORCE_STD_CALL` | `ON` | Windows 下封装导出函数使用 `__stdcall` |

顶层 `CMakeLists.txt` 会强制启用 `JPEGXL_ENABLE_SKCMS`、`JPEGXL_ENABLE_JPEGLI`，并强制 `BUILD_SHARED_LIBS=OFF` 以及跳过 install 规则。

### 使用库

以 `add_subdirectory()` 嵌入本项目时，先设置上面的选项，再链接 `jxlw` 或 `imgw`，包含 `jxlw.h` / `imgw.h` 即可：

```c
#include <stdio.h>
#include "jxlw.h"

int main(void) {
    jxlw_reader_t* rd = jxlw_reader_new_from_file("input.jxl");
    if (!rd) {
        fprintf(stderr, "decode failed: %s\n", jxlw_get_status_string(jxlw_get_last_error()));
        return 1;
    }

    jxlw_reader_info_t info;
    jxlw_reader_query_info(rd, &info);

    jxlw_frame_args_t frame = {0};
    uint8_t* pixels = jxlw_reader_read_frame(rd, 0, &frame);
    if (pixels) {
        /* frame.width, frame.height, frame.ch, frame.size */
        jxlw_free(pixels);
    }
    jxlw_reader_unref(rd);
    return 0;
}
```

`imgw` 接口与 `jxlw` 对应：把前缀换成 `imgw_` 并包含 `imgw.h`。编码流程为 `*_writer_add_frame()`，最后调用 `*_writer_unref_to_file()` / `*_writer_unref_to_bytes()` / `*_writer_unref()`。

## 更新上游 libjxl

> **不要**直接 `git merge` 上游 main 或 tag：本 fork 删除或改写了大量路径（例如 `lib/extras/`、上游 cmake 文件和顶层构建文件），merge 会产生大量冲突。  
> 当前做法是：用上游发布包覆盖 `lib/`，恢复 fork 自有的 5 个 `lib/*.cmake` 文件，再删除上游独有文件。

当前已同步版本：**0.12.0**。差异背景和早期详细说明见 [`docs/upstream-sync.zh-CN.md`](docs/upstream-sync.zh-CN.md)。

### 步骤

1. 确保工作区干净并新建分支：

```bash
git switch -c sync-upstream-<version>
git status
```

2. 从 <https://github.com/libjxl/libjxl/releases> 下载对应版本的 **Source code (tar.gz)**（不要 git clone），解压到临时目录。

3. 保存 `lib/` 中 fork 自有的 cmake 文件，用上游 `lib/` 替换，然后恢复这些文件：

```bash
UPSTREAM=/tmp/libjxl-X.Y.Z
mkdir -p /tmp/libjxl-lite-cmake
cp lib/CMakeLists.txt lib/jxl.cmake lib/jxl_cms.cmake \
   lib/jxl_threads.cmake lib/jxl_lists.cmake /tmp/libjxl-lite-cmake/

rm -rf lib
cp -r "$UPSTREAM/lib" lib
cp /tmp/libjxl-lite-cmake/* lib/
```

4. 删除本 fork 不保留的上游独有路径：

```bash
rm -rf lib/extras
rm -f lib/BUILD lib/lib.gni lib/gbench_main.cc lib/jpegli.cmake \
      lib/jxl_benchmark.cmake lib/jxl_extras.cmake lib/jxl_lists.bzl \
      lib/jxl_tests.cmake lib/jxl_vars.bzl
```

5. **手动**把上游的必要改动合并进这 5 个 fork 自有文件（不要整文件盲覆盖）：

- `lib/CMakeLists.txt`：同步上游的 `JPEGXL_MAJOR_VERSION` / `JPEGXL_MINOR_VERSION` / `JPEGXL_PATCH_VERSION` 和 `JPEGXL_SO_MINOR_VERSION`；保留 fork 的 skcms / jpegli 配置（`include(jxl_cms.cmake)`、`include(jxl.cmake)`、`include(jxl_threads.cmake)` 以及 `cmake/jpegli.cmake` 的 include）。
- `lib/jxl_lists.cmake`：合并上游核心源文件的新增/删除，同时保留 `cmake/jpegli.cmake` 需要的 `JPEGXL_INTERNAL_JPEGLI_*` 列表（以及其他 fork 保留的列表）。
- `lib/jxl.cmake`、`lib/jxl_cms.cmake`、`lib/jxl_threads.cmake`：保留 fork 的“静态 / 无 install / 仅 skcms”裁剪，同时手动移植新版本核心所需的构建标志和源文件引用。
- 同步上游的 `lib/jpegli/`；确认 `cmake/jpegli.cmake` 仍与 jpegli 源码匹配，并检查 `third_party/libjpeg-turbo/` 中 vendored 的头文件是否仍兼容，必要时单独更新这些头文件。

6. 不要修改 `lib/` 之外的 fork 自有区域：顶层 `CMakeLists.txt`、`CMakePresets.json`、`cmake/`、`third_party/CMakeLists.txt`、`third_party/libjpeg-turbo/`、`wrap/`、`docs/`、`assets/`、`README.md`、`readme.cn.md`。如果新上游核心需要更新的 `third_party/highway`、`third_party/brotli` 或 `third_party/skcms`，把对应子模块更新到该上游版本所使用的提交；只有必要时才修改 `third_party/CMakeLists.txt`。

7. 检查、编译并提交：

```bash
git add -A lib
git diff --cached --stat

# 分别验证纯核心构建和完整封装 + 工具构建
cmake --preset libjxl-release && cmake --build --preset libjxl-release
cmake --preset imgw-release-with-tool && cmake --build --preset imgw-release-with-tool

git commit -m "bump upstream libjxl to <version>"
```

同步完成后，记得更新 [`docs/upstream-sync.zh-CN.md`](docs/upstream-sync.zh-CN.md) 的版本对应表，以及两份 README 顶部的基线版本说明。

### 注意事项

- 替换 `lib/` 并执行 `git add -A lib` 会自然处理上游新增、删除和重命名的文件；复制后请用 `git status --short -- lib` 确认。
- Windows 开启 CRLF 转换时，`git status` 可能显示大量仅行尾不同的改动，用 `git diff -w` 查看真实内容差异。
- 永远不要覆盖 5 个 fork 自有的 `lib/*.cmake` 文件，也不要删除 `JPEGXL_INTERNAL_JPEGLI_*` 源文件列表。

## 文档

- [`docs/upstream-sync.zh-CN.md`](docs/upstream-sync.zh-CN.md) — 与上游差异及同步流程（背景说明；部分内容早于当前 `jxlw`/`imgw` 结构）。
- [`docs/technical-overview.zh-CN.md`](docs/technical-overview.zh-CN.md) — libjxl 架构、编解码调用栈及 jpegli 的关系。
- [`docs/wrapper-design.zh-CN.md`](docs/wrapper-design.zh-CN.md) — 早期 `wrap` / `jxlimg` 阶段的设计记录。
- [`wrap/jxlw.h`](wrap/jxlw.h) 与 [`wrap/imgw/imgw.h`](wrap/imgw/imgw.h) — 当前公开 API 的权威说明。
- [libjxl 文档](https://libjxl.readthedocs.io/en/latest/) 与 [上游 libjxl](https://github.com/libjxl/libjxl)。

## License

核心 libjxl 代码采用 3-clause BSD 许可，见 [`LICENSE`](LICENSE)。`third_party/` 和 `wrap/comm/` 中内置的第三方组件保留各自的许可（例如 `slim` 为 Apache-2.0），具体请查看对应源码及目录中的许可说明。
