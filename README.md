# libjxl-lite

<img src="assets/jxl.svg" width="100" align="right" alt="JXL logo">

[简体中文](readme.cn.md)

`libjxl-lite` is a stripped-down fork of [libjxl](https://github.com/libjxl/libjxl) for projects that want to embed the JPEG XL codec as a submodule or a lightweight static library.
It also adds a unified image codec layer and a converter tool under [`wrap/`](wrap/).

- Core baseline: upstream libjxl **0.12.0**
- Fork additions: `jxlw` (JPEG + JPEG XL), `imgw` (adds PNG / QOI / WebP / BMP / TGA), bundled `webplite`, optional memory pools, and `jxlw.convert` (CLI + FLTK GUI)

## Differences from upstream

1. Only the core encode/decode libraries are built; upstream tools, tests, extras, benchmarks and install rules are removed or disabled.
2. Static libraries only (`BUILD_SHARED_LIBS=OFF`), no install rules.
3. Color management is fixed to the in-tree `skcms`; `highway`, `brotli` and `skcms` are built from the bundled submodules.
4. JPEG support in the wrapper comes from the in-tree `lib/jpegli/`, built by the fork-owned `cmake/jpegli.cmake` (no libjpeg-turbo library, only its vendored headers in `third_party/libjpeg-turbo/`).
5. All fork-specific functionality lives in `wrap/` and in fork-owned build files outside `lib/`, so upstream core code can be updated with minimal interference.
6. Target toolchain: recent GCC / Clang with C23 and C++26 support (core libjxl can fall back to C++17), mainly on x86_64 under MSYS2/MinGW (Windows) and Linux. MSVC is not supported.

## Components

| Component | CMake target(s) | Public header | Description |
|-----------|-----------------|---------------|-------------|
| libjxl core | `jxl`, `jxl_dec`, `jxl_cms`, `jxl_threads` | `lib/include/jxl/*.h` | Upstream JPEG XL encoder/decoder, CMS and thread runners |
| jpegli | `jpegli-static` | internal | In-tree JPEG codec used as the JPEG backend of `jxlw` |
| `jxlw` | `jxlw` | `wrap/jxlw.h` | Pure C, stb-style unified API for JPEG and JPEG XL |
| `imgw` | `imgw`, `webplite` | `wrap/imgw/imgw.h` | Extends `jxlw` with PNG, QOI, WebP, BMP and TGA |
| Memory pools | `slim` or `rpmalloc` | - | Optional allocator shared by `jxlw` / `imgw` / `webplite` |
| `jxlw.convert` | `jxlw.convert` | `wrap/tools/main.cc` | Command-line and FLTK GUI image converter |

### `wrap/jxlw`

- Wraps libjxl (JPEG XL) and lib/jpegli (JPEG) behind one C API.
- Eager reader (`jxlw_reader_new*`) decodes the whole stream on creation; frames are kept in memory and returned as copies.
- Eager writer (`jxlw_writer_new` + `jxlw_writer_add_frame` + `jxlw_writer_unref*`) encodes when released. JPEG supports gray/RGB; JPEG XL supports alpha and multi-frame animation.
- Supports file, memory blob and custom VFS sources, custom allocator hook, log handler, status codes and optional C++ RAII helpers (`namespace jxlw`).
- `wrap/srcs/jxlimg_jpeg.cc` installs a `setjmp`/`longjmp` error manager around jpegli so corrupted input can never call `exit()`.

### `wrap/imgw`

- Same reader/writer model and API shape as `jxlw`, with `imgw_` prefix.
- Formats:

| Format | Decode | Encode | Multi-frame |
|--------|--------|--------|-------------|
| JPEG | yes | yes | no |
| JPEG XL | yes | yes | yes |
| PNG | yes | yes | no |
| QOI | yes | yes | no |
| WebP | yes | yes | yes |
| BMP / TGA | yes | yes | no |

- Backends: `jxlw` (JPEG/JPEG XL), `spng` + bundled `miniz` (PNG), `qoi.h`, `webplite` (WebP), `stb_image` / `stb_image_write` (BMP/TGA and fallback decoding).
- Bundled `webplite` (`wrap/comm/wpl`) is a single-file WebP codec with SSE2 / SSE4.1 / AVX2 / NEON detection and a C fallback.
- Images are 8-bit interleaved pixels in GRAY / GRAYA / RGB / RGBA. Metadata such as ICC/EXIF is not exposed.

### Memory pools

- `JXLW_BUILD_WITH_HOARD=ON` uses the embedded `slim` Hoard allocator (`wrap/comm/slim`).
- `JXLW_BUILD_WITH_RPMALLOC=ON` uses `rpmalloc` (`wrap/comm/alloc`, intended to support Android).
- The two options are mutually exclusive. Debug builds enable allocation tracking / leak reports in `jxlw` and `jxlw.convert`.

### `jxlw.convert`

CLI mode:

```text
jxlw.convert [options] <input>
  -o, --output <path>   output path; default: input basename with the other extension
  -q, --quality <0-5>   quality: 0 = lossless (default), 1 = lowest .. 5 = highest
  -d, --duration <ms>   frame duration for animations (10..320, default 10)
  -h, --help            print help
```

- CLI mode only saves the first frame of an animation (a warning is printed); use GUI mode to save all frames.
- If no output path is given, non-JXL input becomes `.jxl` and JXL input becomes `.jpg`.
- With no arguments, an FLTK GUI opens: multi-file preview, drag & drop, zoom/alignment context menu, animation playback, background loading/saving, and saving all frames for JXL/WebP.
- A `jxlw`-only build supports JPEG/JXL; an `imgw` build supports JPEG/JXL/PNG/QOI/WebP/BMP/TGA (multi-frame only for JXL/WebP).

## Repository layout

```text
lib/                 Core libjxl + lib/jpegli (upstream sync area)
lib/include/jxl/     Public JPEG XL headers
third_party/         brotli / highway / skcms submodules, vendored libjpeg-turbo headers
cmake/               Fork-owned build modules, including cmake/jpegli.cmake
wrap/                Fork additions:
  jxlw.h, srcs/        jxlw: JPEG + JPEG XL unified C API
  imgw/                imgw: extended image codec (PNG/QOI/WebP/BMP/TGA)
  comm/                Vendored utilities and codecs (cter, cargs, spng, miniz, qoi,
                       stb, wpl/webplite, glad, tinyfiledialogs, slim, rpmalloc)
  tools/main.cc        jxlw.convert
docs/                Design and upstream-sync notes (Chinese)
CMakePresets.json    Debug/release presets for libjxl / jxlw / imgw
```

## Build

### Requirements

- CMake >= 4.0, Ninja, a recent GCC or Clang (MSYS2 UCRT64 / MinGW on Windows, GCC / Clang on Linux).
- Initialize the submodules first:

```bash
git submodule update --init --recursive
```

- Building `jxlw.convert` requires FLTK (`find_package(FLTK REQUIRED)`). On Linux, pkg-config modules `cairo`, `egl`, `gl` and `x11` are also required. The GUI preview uses OpenGL 4.6.
- No system zlib / libpng / libwebp / libjpeg is required: PNG uses bundled `spng` + `miniz`, WebP uses `webplite`, and JPEG uses `jpegli`.

### Presets

All configure presets share the `build/` directory. Common ones:

| Preset | Builds |
|--------|--------|
| `libjxl-debug` / `libjxl-release` | Core libjxl + jpegli only |
| `jxlw-debug` / `jxlw-release` | Core + `jxlw` |
| `jxlw-release-with-tool` | `jxlw` + `jxlw.convert` |
| `imgw-debug` / `imgw-release` | Core + `jxlw` + `imgw` + `webplite` |
| `imgw-release-with-tool` | `imgw` + `jxlw.convert` |

Presets with `-with-hoard`, `-with-rpmalloc`, `-with-hoard-and-tool` and `-with-rpmalloc-and-tool` also exist for both debug and release.

```bash
# JPEG + JPEG XL wrapper only
cmake --preset jxlw-release-with-tool
cmake --build --preset jxlw-release-with-tool

# All formats + converter (recommended for the tool)
cmake --preset imgw-release-with-tool
cmake --build --preset imgw-release-with-tool
```

The tool is written to `build/wrap/tools/jxlw.convert` (`jxlw.convert.exe` on Windows).

### Manual configuration

```bash
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DJXLL_BUILD_WITH_WRAP=ON \
  -DJXLW_BUILD_WITH_IMGW=ON \
  -DJXLW_BUILD_WITH_TOOLS=ON
cmake --build build --target jxlw.convert
```

| Option | Default | Description |
|--------|---------|-------------|
| `JXLL_BUILD_WITH_WRAP` | `OFF` | Build `wrap/jxlw` |
| `JXLW_BUILD_WITH_IMGW` | `OFF` | Build `imgw` + `webplite` on top of `jxlw` (requires `JXLL_BUILD_WITH_WRAP=ON`) |
| `JXLW_BUILD_WITH_HOARD` | `OFF` | Use `slim` Hoard allocator |
| `JXLW_BUILD_WITH_RPMALLOC` | `OFF` | Use `rpmalloc` allocator |
| `JXLW_BUILD_WITH_TOOLS` | `OFF` | Build `jxlw.convert` (requires `JXLL_BUILD_WITH_WRAP=ON`) |
| `JXLW_FORCE_STD_CALL` | `ON` | Use `__stdcall` for wrapper exports on Windows |

`JPEGXL_ENABLE_SKCMS`, `JPEGXL_ENABLE_JPEGLI`, `BUILD_SHARED_LIBS=OFF` and skipping install rules are forced by the top-level `CMakeLists.txt`.

### Using the libraries

When embedding this repository with `add_subdirectory()`, set the options above before adding it, then link `jxlw` or `imgw` and include `jxlw.h` / `imgw.h`:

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

The `imgw` API mirrors `jxlw`: replace the prefix with `imgw_` and include `imgw.h`. Writes go through `*_writer_add_frame()` followed by `*_writer_unref_to_file()` / `*_writer_unref_to_bytes()` / `*_writer_unref()`.

## Updating from upstream libjxl

> Do **not** `git merge` upstream/main or an upstream tag: this fork deletes and rewrites paths (for example `lib/extras/`, upstream cmake files and top-level build files), so a merge produces hundreds of conflicts.  
> The current procedure is to copy upstream's `lib/` into the fork, restore the fork-owned cmake files from `lib/`, and delete upstream-only files.

Current synchronized version: **0.12.0**. Background and the older detailed notes are in [`docs/upstream-sync.zh-CN.md`](docs/upstream-sync.zh-CN.md).

### Steps

1. Start from a clean tree and create a branch:

```bash
git switch -c sync-upstream-<version>
git status
```

2. Download the upstream release **Source code (tar.gz)** (not a git clone) from <https://github.com/libjxl/libjxl/releases> and extract it to a temporary directory.

3. Save the fork-owned cmake files inside `lib/`, replace `lib/` with upstream's `lib/`, then restore the fork-owned files:

```bash
UPSTREAM=/tmp/libjxl-X.Y.Z
mkdir -p /tmp/libjxl-lite-cmake
cp lib/CMakeLists.txt lib/jxl.cmake lib/jxl_cms.cmake \
   lib/jxl_threads.cmake lib/jxl_lists.cmake /tmp/libjxl-lite-cmake/

rm -rf lib
cp -r "$UPSTREAM/lib" lib
cp /tmp/libjxl-lite-cmake/* lib/
```

4. Delete upstream-only paths that this fork does not keep:

```bash
rm -rf lib/extras
rm -f lib/BUILD lib/lib.gni lib/gbench_main.cc lib/jpegli.cmake \
      lib/jxl_benchmark.cmake lib/jxl_extras.cmake lib/jxl_lists.bzl \
      lib/jxl_tests.cmake lib/jxl_vars.bzl
```

5. Manually merge upstream changes into the 5 fork-owned files in `lib/` (do not blindly replace them):

- `lib/CMakeLists.txt`: update `JPEGXL_MAJOR_VERSION` / `JPEGXL_MINOR_VERSION` / `JPEGXL_PATCH_VERSION` and `JPEGXL_SO_MINOR_VERSION`; keep the fork's skcms/jpegli setup (`include(jxl_cms.cmake)`, `include(jxl.cmake)`, `include(jxl_threads.cmake)`, and the `cmake/jpegli.cmake` include).
- `lib/jxl_lists.cmake`: merge upstream additions/removals of core source files, while keeping the `JPEGXL_INTERNAL_JPEGLI_*` lists (and other fork-retained lists) required by `cmake/jpegli.cmake`.
- `lib/jxl.cmake`, `lib/jxl_cms.cmake`, `lib/jxl_threads.cmake`: keep the fork's trimmed static/no-install/skcms-only configuration, and manually port any new upstream build flags or source references needed by the new core.
- Keep `lib/jpegli/` synced from upstream; verify `cmake/jpegli.cmake` still matches the jpegli sources and the vendored headers in `third_party/libjpeg-turbo/`. If jpegli now requires newer libjpeg-turbo headers, update those vendored headers separately.

6. Do not touch the fork-owned areas outside `lib/`: top-level `CMakeLists.txt`, `CMakePresets.json`, `cmake/`, `third_party/CMakeLists.txt`, `third_party/libjpeg-turbo/`, `wrap/`, `docs/`, `assets/`, `README.md`, `readme.cn.md`. If the new upstream core needs newer `third_party/highway`, `third_party/brotli` or `third_party/skcms`, update those submodules to the revisions used by that upstream release; update `third_party/CMakeLists.txt` only if necessary.

7. Review, build and commit:

```bash
git add -A lib
git diff --cached --stat

# Verify both the core-only and the full wrapper + tool builds
cmake --preset libjxl-release && cmake --build --preset libjxl-release
cmake --preset imgw-release-with-tool && cmake --build --preset imgw-release-with-tool

git commit -m "bump upstream libjxl to <version>"
```

Also record the new version in the version table of [`docs/upstream-sync.zh-CN.md`](docs/upstream-sync.zh-CN.md), and update the baseline version at the top of both READMEs.

### Notes

- Upstream files added, removed or renamed under `lib/` are picked up by replacing `lib/` and running `git add -A lib`; check `git status --short -- lib` after the copy.
- On Windows with CRLF conversion, `git status` may list many whitespace-only changes; use `git diff -w` to inspect real content changes.
- Never overwrite the 5 fork-owned `lib/*.cmake` files blindly, and never drop the `JPEGXL_INTERNAL_JPEGLI_*` source lists.

## Documentation

- [`docs/upstream-sync.zh-CN.md`](docs/upstream-sync.zh-CN.md) — upstream differences and sync workflow (background; some sections predate the current `jxlw`/`imgw` layout).
- [`docs/technical-overview.zh-CN.md`](docs/technical-overview.zh-CN.md) — libjxl architecture, decode/encode call stacks and jpegli relationship.
- [`docs/wrapper-design.zh-CN.md`](docs/wrapper-design.zh-CN.md) — design notes from the earlier `wrap` / `jxlimg` iteration.
- [`wrap/jxlw.h`](wrap/jxlw.h) and [`wrap/imgw/imgw.h`](wrap/imgw/imgw.h) — authoritative public API documentation.
- [libjxl documentation](https://libjxl.readthedocs.io/en/latest/) and [upstream libjxl](https://github.com/libjxl/libjxl).

## License

The core libjxl code is available under the 3-clause BSD license; see [`LICENSE`](LICENSE). Bundled third-party components in `third_party/` and `wrap/comm/` retain their own licenses (for example `slim` is Apache-2.0); see the corresponding source files and directories for details.
