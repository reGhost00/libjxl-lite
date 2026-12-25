# 上游同步指南（与 upstream libjxl 的差异 + 同步流程）

> 面向本仓库 `libjxl-lite`（libjxl 的精简版 fork）。
> 配套阅读：`README.md`、`docs/technical-overview.zh-CN.md`。
>
> 当前同步基线：upstream libjxl **0.14.0**。

---

## 1. 为什么不能直接 `git merge`

本 fork 在文件路径和构建方式上都与 upstream **不一致**：

- 删掉了 `lib/extras/` 整目录
- 删掉了 `lib/BUILD`、`lib/lib.gni`、`lib/gbench_main.cc`、`lib/jxl_benchmark.cmake`、`lib/jxl_extras.cmake`、`lib/jxl_lists.bzl`、`lib/jxl_tests.cmake`、`lib/jxl_vars.bzl` 等文件
- `lib/CMakeLists.txt`、`lib/jxl.cmake`、`lib/jxl_cms.cmake`、`lib/jxl_threads.cmake` 被 fork 改写（移除 install、TCMalloc、extras/tests、lcms2 分支等）
- upstream 的 `lib/` 现在已不再包含 `lib/jpegli/`；本 fork 单独维护 `lib/jpegli/`、`lib/jxl/base/include_jpeglib.h` 和 `cmake/jpegli.cmake`

单纯 `git merge upstream/main` 会产生大量冲突，无法靠 3-way merge 解决。

正确策略是：**同步 upstream 的核心 codec 文件 + 保留 fork 自有构建层和 jpegli**。

---

## 2. Fork 与 upstream 的差异清单

### 2.1 随 upstream 同步（核心 codec）

| 路径 | 说明 |
|------|------|
| `lib/jxl/` | 核心 JXL 编解码器 |
| `lib/include/jxl/` | 公开 C/C++ 头 |
| `lib/threads/` | 线程运行器 |
| `lib/jxl_lists.cmake` | upstream 生成的核心源文件列表，**直接使用 upstream 版本** |
| `lib/nothing.cc` | OBJECT 编译占位 |
| `lib/jxl/jxl.syms`、`lib/jxl/jxl.version`、`lib/jxl/jxl_osx.syms` | 链接脚本 |
| `lib/jxl/libjxl.pc.in`、`lib/jxl/libjxl_cms.pc.in`、`lib/threads/libjxl_threads.pc.in` | pkg-config 模板 |

### 2.2 Fork 自有文件（**不要**被 upstream 覆盖）

| 路径 | 关键改动 / 说明 |
|------|-----------------|
| `lib/CMakeLists.txt` | 移除 install、extras、tests、benchmark；保留 skcms 固定配置；include `cmake/jpegli.cmake`；**版本号由同步脚本自动更新** |
| `lib/jxl.cmake` | 无 install 规则、无 TCMalloc；保留静态库/精简构建，需手动合并 upstream 新改动 |
| `lib/jxl_cms.cmake` | 固定走 skcms（无 lcms2 分支）；无 install/pkg-config 输出 |
| `lib/jxl_threads.cmake` | 无 install 规则、pkg-config 输出被禁用 |
| `lib/jpegli/` | fork 单独维护的 JPEG 编解码器源码（upstream 已移除） |
| `lib/jxl/base/include_jpeglib.h` | jpegli 使用的头文件 shim；upstream 已将其移到 `extras/include_jpeglib.h`，而本 fork 删除 `extras/`，所以保留在原路径 |
| `cmake/jpegli.cmake` | fork 自有构建脚本，包含 `JPEGLI_INTERNAL_SOURCES` 源文件列表 |
| `third_party/libjpeg-turbo/` | vendored 的 3 个 libjpeg-turbo 头文件，供 jpegli 使用 |
| `third_party/CMakeLists.txt`、顶层 `CMakeLists.txt`、`CMakePresets.json`、`wrap/`、`docs/` | fork 构建层和新增功能 |

### 2.3 Fork 不保留的 upstream 路径（同步时忽略/删除）

- 整目录：`lib/extras/`
- 单文件：`lib/BUILD`、`lib/lib.gni`、`lib/gbench_main.cc`、`lib/jpegli.cmake`、`lib/jxl_benchmark.cmake`、`lib/jxl_extras.cmake`、`lib/jxl_lists.bzl`、`lib/jxl_tests.cmake`、`lib/jxl_vars.bzl`

### 2.4 关于 `lib/jxl_lists.cmake` 和 jpegli

- `lib/jxl_lists.cmake` 是 upstream 自动生成的文件（`tools/scripts/build_cleaner.py --update`）。
- upstream 已将 `JPEGXL_INTERNAL_JPEGLI_*` 列表从该文件移除，因此 fork 不再在 `jxl_lists.cmake` 中保留这些“死引用”。
- jpegli 的源文件列表现在只维护在 `cmake/jpegli.cmake` 的 `JPEGLI_INTERNAL_SOURCES` 中。
- 这样以后同步 upstream 时可以直接采用 upstream 的 `lib/jxl_lists.cmake`，不需要手工合并列表。

---

## 3. 一键同步脚本

仓库提供了 Node.js 脚本 `scripts/sync-upstream.js`（只使用 Node 内置模块，无需安装依赖）。

### 3.1 准备 upstream 源码

到 <https://github.com/libjxl/libjxl/releases> 下载对应版本的 **Source code (tar.gz)**，解压后确保存在 `<解压目录>/lib/CMakeLists.txt`。例如：

```text
<repo>/
├── lib/
├── upstream/
│   └── lib/
│       ├── CMakeLists.txt
│       ├── jxl/
│       ├── include/
│       └── threads/
```

### 3.2 使用脚本

```bash
# 先预览将要复制和删除的文件（不改文件）
node scripts/sync-upstream.js --dry-run upstream

# 执行同步（默认读取 ./upstream）
node scripts/sync-upstream.js upstream

# 也可以指定任意解压目录
node scripts/sync-upstream.js /path/to/libjxl-0.15.0
```

可选参数：`--allow-dirty`（默认要求 `lib/` 在 git 中没有未提交改动）、`--dry-run`。

脚本会做：

1. 读取 upstream `lib/CMakeLists.txt` 的版本号（`JPEGXL_MAJOR_VERSION` / `MINOR` / `PATCH` / `SO_MINOR`）
2. 复制 upstream `lib/` 中需要同步的文件
3. 删除 `lib/` 中 upstream 已不存在或被排除的文件（包括旧的 `lib/jpegli.cmake`）
4. 保留 fork 自有文件：`lib/CMakeLists.txt`、`lib/jxl.cmake`、`lib/jxl_cms.cmake`、`lib/jxl_threads.cmake`、`lib/jpegli/`、`lib/jxl/base/include_jpeglib.h`
5. 自动修改 `lib/CMakeLists.txt` 中的版本号
6. 检查 `cmake/jpegli.cmake` 中列出的 jpegli 源文件是否都存在

脚本**不会**自动做：

- 合并 upstream 对 4 个 fork 自有 cmake 文件（`lib/CMakeLists.txt`、`lib/jxl.cmake`、`lib/jxl_cms.cmake`、`lib/jxl_threads.cmake`）的构建逻辑改动
- 更新 `lib/jpegli/`（需单独更新，见第 5 节）

### 3.3 脚本执行后的手工步骤

1. 对比并手动合并 4 个 fork 自有 cmake 文件的 upstream 新改动（新增编译选项、新依赖、新源文件列表等）：

   ```bash
   git diff --no-index -- lib/CMakeLists.txt upstream/lib/CMakeLists.txt
   git diff --no-index -- lib/jxl.cmake       upstream/lib/jxl.cmake
   git diff --no-index -- lib/jxl_cms.cmake   upstream/lib/jxl_cms.cmake
   git diff --no-index -- lib/jxl_threads.cmake upstream/lib/jxl_threads.cmake
   ```

   注意保留 fork 的裁剪：无 install、无 TCMalloc、无 extras/tests/benchmark、固定 skcms、保留 jpegli include。

2. 检查代码/列表改动：

   ```bash
   git status --short -- lib
   git diff --stat -- lib
   ```

3. 编译验证：

   ```bash
   cmake --preset libjxl-release
   cmake --build --preset libjxl-release

   cmake --preset imgw-release-with-tool
   cmake --build --preset imgw-release-with-tool
   ```

   > 所有 preset 共用 `build/` 目录，切换配置前最好清空 `build/`，或手动用不同的 `-B` 目录构建。

4. 运行基本转换测试（例如）：

   ```bash
   ./build/wrap/tools/jxlw.convert -q 3 -o out.jxl input.jpg
   ./build/wrap/tools/jxlw.convert -q 3 -o out.jpg out.jxl
   ```

5. 更新本文件末尾的版本对应表，以及 `README.md` / `readme.cn.md` 顶部的基线版本。

6. 提交：

   ```bash
   git add -A lib scripts docs README.md readme.cn.md
   git commit -m "bump upstream libjxl to <version>"
   ```

---

## 4. 手动同步流程（不使用脚本时）

1. 确认工作区干净并新建分支：

   ```bash
   git switch -c sync-upstream-<version>
   git status
   ```

2. 解压 upstream 源码包（不要 git clone），假设解压目录为 `/tmp/libjxl-X.Y.Z`。

3. 用 upstream `lib/` 覆盖当前 `lib/`，但保留 fork 自有文件：

   ```bash
   mkdir -p /tmp/libjxl-lite-cmake
   cp lib/CMakeLists.txt lib/jxl.cmake lib/jxl_cms.cmake \
      lib/jxl_threads.cmake /tmp/libjxl-lite-cmake/
   cp -r lib/jpegli /tmp/libjxl-lite-cmake/jpegli
   cp lib/jxl/base/include_jpeglib.h /tmp/libjxl-lite-cmake/include_jpeglib.h

   rm -rf lib
   cp -r /tmp/libjxl-X.Y.Z/lib lib
   cp /tmp/libjxl-lite-cmake/CMakeLists.txt lib/CMakeLists.txt
   cp /tmp/libjxl-lite-cmake/jxl.cmake lib/jxl.cmake
   cp /tmp/libjxl-lite-cmake/jxl_cms.cmake lib/jxl_cms.cmake
   cp /tmp/libjxl-lite-cmake/jxl_threads.cmake lib/jxl_threads.cmake
   cp -r /tmp/libjxl-lite-cmake/jpegli lib/jpegli
   mkdir -p lib/jxl/base
   cp /tmp/libjxl-lite-cmake/include_jpeglib.h lib/jxl/base/include_jpeglib.h
   ```

4. 删除 fork 不保留的 upstream 路径：

   ```bash
   rm -rf lib/extras
   rm -f lib/BUILD lib/lib.gni lib/gbench_main.cc lib/jpegli.cmake \
         lib/jxl_benchmark.cmake lib/jxl_extras.cmake lib/jxl_lists.bzl \
         lib/jxl_tests.cmake lib/jxl_vars.bzl
   ```

5. 更新 `lib/CMakeLists.txt` 的版本号，并手动合并 4 个 fork 自有 cmake 文件的 upstream 新改动；`lib/jxl_lists.cmake` 直接使用 upstream 版本（jpegli 列表在 `cmake/jpegli.cmake`）。

6. 编译验证并提交（同第 3.3 节）。

---

## 5. 单独更新 jpegli

upstream libjxl 已不再包含 `lib/jpegli/`。本 fork 的 jpegli 独立维护：

- 源码：`lib/jpegli/`
- 编译脚本：`cmake/jpegli.cmake`
- 源文件列表：`cmake/jpegli.cmake` 中的 `JPEGLI_INTERNAL_SOURCES`
- jpegli 头文件依赖：`lib/jxl/base/include_jpeglib.h`、`third_party/libjpeg-turbo/`（vendored 头文件）

更新步骤：

1. 获取新版 jpegli 源码（独立 jpegli 项目或手动维护的副本）。
2. 替换 `lib/jpegli/` 中的源码（保留/重新应用 fork 需要的补丁；当前 fork 不修改 jpegli 源码，只依赖 `lib/jxl/base/include_jpeglib.h` 这个 shim）。
3. 检查新 jpegli 是否新增/删除了源文件，更新 `cmake/jpegli.cmake` 的 `JPEGLI_INTERNAL_SOURCES`（只列库源码和头文件，不列测试和 `libjpeg_wrapper.cc`）。
4. 检查 `lib/jxl/base/include_jpeglib.h` 的 include 顺序/路径是否仍然适用。
5. 如果新版 jpegli 需要新版 libjpeg-turbo 头文件，更新 `third_party/libjpeg-turbo/` 中的 `jpeglib.h`、`jmorecfg.h`、`jconfig.h.in`，并同步修改 `cmake/jpegli.cmake` 中的版本宏。
6. 重新编译 `jxlw`/`imgw` 并测试（见第 3.3 节）。同步 upstream 的脚本不会修改 `lib/jpegli/`，因此 upstream 同步和 jpegli 更新互不影响。

---

## 6. 常见坑

### 6.1 不要 `git merge`

```bash
# 错误
git merge upstream/v0.14.0
```

merge 会让冲突淹没你。请使用同步脚本或手动替换流程。

### 6.2 不要覆盖 4 个 fork 自有 cmake 文件

`lib/CMakeLists.txt`、`lib/jxl.cmake`、`lib/jxl_cms.cmake`、`lib/jxl_threads.cmake` 是 fork 的裁剪层，不能直接复制 upstream 版本；但必须手动合并上游新增的构建逻辑/源文件引用。

### 6.3 不要删除 jpegli 支持文件

- `lib/jpegli/` 是 fork 单独维护的，不要被 upstream 同步删除。
- `lib/jxl/base/include_jpeglib.h` 虽然 upstream 已移除，但旧 jpegli 源码仍 `#include "lib/jxl/base/include_jpeglib.h"`，必须保留（或同步修改 jpegli 源码）。
- `lib/jxl_lists.cmake` 不再包含 `JPEGXL_INTERNAL_JPEGLI_*`；jpegli 源文件列表看 `cmake/jpegli.cmake`。

### 6.4 行尾符号噪音

Windows + `core.autocrlf=true` 下，`git status` 可能显示大量仅行尾不同的修改。用下面的命令看真实内容变化：

```bash
git diff -w -- lib/
```

### 6.5 上游新增/删除/重命名核心文件

脚本按 upstream 文件列表全量同步并删除过期文件；如果手动操作，注意用 `git add -A lib` 一次性记录新增和删除。

### 6.6 子模块

如果新 upstream 核心需要更新的 `third_party/highway`、`third_party/brotli` 或 `third_party/skcms`，把对应子模块更新到该上游版本使用的提交。不要覆盖 `third_party/CMakeLists.txt` 和 vendored 的 `third_party/libjpeg-turbo/`。

---

## 7. 版本对应表

| Upstream 版本 | 同步日期       | 同步 commit | 备注 |
|---------------|----------------|-------------|------|
| 0.12.0        | 2026-07-30     | 见 git log  | 首次按旧流程同步 |
| 0.14.0        | 2026-12-25     | 见 git log  | 引入 `scripts/sync-upstream.js`；jpegli 改为 fork 单独维护；jpegli 源文件列表移至 `cmake/jpegli.cmake` |
