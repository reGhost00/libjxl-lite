# libjxl-lite

<img src="assets/jxl.svg" width="100" align="right" alt="JXL logo">

[简体中文](readme.cn.md)

`libjxl-lite` is a stripped-down fork of [libjxl](https://github.com/libjxl/libjxl) for projects that want to embed the JPEG XL codec as a submodule or a lightweight static library.
It also adds a unified image codec layer and a converter tool under [`wrap/`](wrap/).

- Core baseline: upstream libjxl **0.14.0**
- Fork additions: `jxlw` (JPEG + JPEG XL), `imgw` (adds PNG / QOI / WebP / BMP / TGA), bundled `webplite`, optional memory pools, and `jxlw.convert` (CLI + FLTK GUI)

## Differences from upstream

1. Only the core encode/decode libraries are built; upstream tools, tests, extras, benchmarks and install rules are removed or disabled.
2. Static libraries only (`BUILD_SHARED_LIBS=OFF`), no install rules.
3. Color management is fixed to the in-tree `skcms`; `highway`, `brotli` and `skcms` are built from the bundled submodules.
4. JPEG support in the wrapper comes from the fork-maintained `lib/jpegli/` (upstream no longer ships it), built by the fork-owned `cmake/jpegli.cmake` (no libjpeg-turbo library, only its vendored headers in `third_party/libjpeg-turbo/`).
5. Fork-specific code lives in `wrap/`, fork-owned build files and the separately maintained `lib/jpegli/`; upstream core updates are applied with `scripts/sync-upstream.js`.
6. Target toolchain: recent GCC / Clang with C23 and C++26 support (core libjxl can fall back to C++17), mainly on x86_64 under MSYS2/MinGW (Windows) and Linux. MSVC is not supported.

## Components

| Component | CMake target(s) | Public header | Description |
|-----------|-----------------|---------------|-------------|
| libjxl core | `jxl`, `jxl_dec`, `jxl_cms`, `jxl_threads` | `lib/include/jxl/*.h` | Upstream JPEG XL encoder/decoder, CMS and thread runners |
| jpegli | `jpegli-static` | internal | Fork-maintained JPEG codec used as the JPEG backend of `jxlw` |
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
lib/                 Core libjxl (upstream sync area) + fork-maintained lib/jpegli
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

Current synchronized version: **0.14.0**. Since upstream no longer ships `lib/jpegli/`, this fork keeps and updates `lib/jpegli/` separately. The full guide is in [`docs/upstream-sync.zh-CN.md`](docs/upstream-sync.zh-CN.md).

### One-click sync (Node.js)

Extract the upstream release **Source code (tar.gz)** (not a git clone) from <https://github.com/libjxl/libjxl/releases> into a directory such as `upstream/` (it must contain `upstream/lib/CMakeLists.txt`), then run:

```bash
node scripts/sync-upstream.js --dry-run upstream   # preview
node scripts/sync-upstream.js upstream             # apply
```

The script:

- copies core files from `upstream/lib/` and removes stale/excluded files;
- excludes `lib/extras/`, `BUILD`, `lib.gni`, `jxl_tests.cmake`, `jxl_extras.cmake`, `jxl_benchmark.cmake`, `jxl_lists.bzl`, `jxl_vars.bzl`, `gbench_main.cc`;
- preserves fork-owned `lib/CMakeLists.txt`, `lib/jxl.cmake`, `lib/jxl_cms.cmake`, `lib/jxl_threads.cmake`, `lib/jpegli/` and `lib/jxl/base/include_jpeglib.h`;
- takes `lib/jxl_lists.cmake` directly from upstream (core source lists only);
- updates the version numbers in `lib/CMakeLists.txt` automatically;
- checks that all files in `JPEGLI_INTERNAL_SOURCES` (`cmake/jpegli.cmake`) exist.

It does **not** auto-merge upstream build-logic changes in the 4 fork-owned cmake files and does **not** touch `lib/jpegli/`. After it runs:

1. Manually review/merge upstream changes in `lib/CMakeLists.txt`, `lib/jxl.cmake`, `lib/jxl_cms.cmake`, `lib/jxl_threads.cmake` (compare with `upstream/lib/*.cmake`; keep the fork's trimmed static/no-install/skcms-only setup and jpegli include).
2. Update `lib/jpegli/` separately if needed: replace the source directory, update `JPEGLI_INTERNAL_SOURCES` in `cmake/jpegli.cmake`, keep `lib/jxl/base/include_jpeglib.h`, and check the vendored headers in `third_party/libjpeg-turbo/`.
3. If the new core requires newer `third_party/highway`, `third_party/brotli` or `third_party/skcms`, update those submodules to the revisions used by that upstream release.
4. Build and verify:

```bash
git status --short -- lib
cmake --preset libjxl-release && cmake --build --preset libjxl-release
cmake --preset imgw-release-with-tool && cmake --build --preset imgw-release-with-tool
```

5. Update the version table in [`docs/upstream-sync.zh-CN.md`](docs/upstream-sync.zh-CN.md) and the baseline version at the top of both READMEs, then commit.

### Notes

- Upstream files added, removed or renamed under `lib/` are handled automatically by the script; when copying manually, use `git add -A lib`.
- On Windows with CRLF conversion, `git status` may list many whitespace-only changes; use `git diff -w` to inspect real content changes.
- Never blindly overwrite the 4 fork-owned cmake files; jpegli is maintained separately and must not be removed by upstream sync.

## Documentation

- [`docs/upstream-sync.zh-CN.md`](docs/upstream-sync.zh-CN.md) — upstream differences, the `scripts/sync-upstream.js` workflow and separate jpegli update instructions.
- [`docs/technical-overview.zh-CN.md`](docs/technical-overview.zh-CN.md) — libjxl architecture, decode/encode call stacks and jpegli relationship.
- [`docs/wrapper-design.zh-CN.md`](docs/wrapper-design.zh-CN.md) — design notes from the earlier `wrap` / `jxlimg` iteration.
- [`wrap/jxlw.h`](wrap/jxlw.h) and [`wrap/imgw/imgw.h`](wrap/imgw/imgw.h) — authoritative public API documentation.
- [libjxl documentation](https://libjxl.readthedocs.io/en/latest/) and [upstream libjxl](https://github.com/libjxl/libjxl).

## License

The core libjxl code is available under the 3-clause BSD license; see [`LICENSE`](LICENSE). Bundled third-party components in `third_party/` and `wrap/comm/` retain their own licenses (for example `slim` is Apache-2.0); see the corresponding source files and directories for details.
