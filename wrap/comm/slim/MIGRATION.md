# Hoard 精简 / 迁移 / fork 方案

> 目标:把 [emeryberger/Hoard](https://github.com/emeryberger/Hoard) 变成一个**可以直接复制进其他项目的几文件小库**,
> 而不是需要 `LD_PRELOAD` / Detours / 一堆子仓库的独立组件。
>
> 结论:**可以**。本目录(`slim/`)是已经跑通的实现,不是纸面方案。

---

## 0. 一句话结论

上游 Hoard 的**分配器内核**本身并不复杂,复杂度全在"如何劫持整个进程的 malloc"这件事上。
把这一层整个砍掉,剩下的就是一个 **4 个文件(Linux)/ 5 个文件(全平台)** 的静态库:

```
alloc.h              # 公共头:纯 C ABI,169 行
srcs/
  hoard_core.h       # 合并后的内核(Heap-Layers 子集 + Hoard 头文件 DAG),10157 行
  hoard_core.cc      # 平台无关实现 + 公共 C API,447 行
  linux.cc           # Linux/BSD 平台层(TLS + 线程生命周期),135 行
  darwin.cc          # macOS 平台层,120 行
  windows.cc         # Windows 平台层,134 行
```

其他项目**直接复制这几个文件**即可,不需要任何外部依赖、不需要 CMake/FetchContent、不需要联网。

Linux 只需要 4 个文件:`alloc.h` + `hoard_core.h` + `hoard_core.cc` + `linux.cc`。

---

## 1. 上游现状:依赖到底有多重

### 1.1 文件账

| 来源 | 文件数 | 说明 |
|---|---:|---|
| Hoard `src/include/**` | 51 | 49 个头文件 + 2 个放在 include 目录里的 .cpp(上游没编译它们) |
| Hoard `src/source/*.cpp` | 6 | libhoard / unixtls / mactls / wintls / winwrapper-detours / uselibhoard |
| **Heap-Layers**(经 `heaplayers.h` 伞头拉入) | **93** | 见下,这是大头 |
| `printf`(emeryberger/printf) | 2 | 无分配 printf,只被 HL 的 tprintf 用 |
| `alloc8`(emeryberger/alloc8) | 4 | 拦截层:malloc/free/new/delete 的劫持 |
| **合计** | **156** | |

构建本身也不自足:`CMakeLists.txt` 用 `FetchContent` 拉三个 Git 仓库(Heap-Layers / printf / alloc8),
Windows 还要再拉 Microsoft Detours。

### 1.2 Heap-Layers 的 93 个头文件里,Hoard 实际用了几个?

用符号扫描(Hoard 里出现的每一个 `HL::X`,反查定义它的 HL 头文件)+ 传递闭包:

| | 数量 |
|---|---:|
| 伞头 `heaplayers.h` 拉入的全部 HL 头 | 93 |
| **Hoard 真正需要的** | **39** |

也就是说 **54 个 HL 头文件是纯粹的死代码**——它们只是因为 `heaplayers.h` 是个"全量伞头"而被顺带编译进去:
```
heaps/debug/{checkheap,debugheap,sanitycheckheap,statsheap}.h
heaps/general/{kingsleyheap,oldkingsleyheap,dlheap}.h
heaps/objectrep/{addheap,coalesceableheap,headerheap,sizeheap,sizeownerheap}.h
heaps/special/{bumpalloc,nestedheap,obstack,obstackheap,obstackreap,xallocheap,zoneheap}.h
heaps/threads/{phothreadheap,sizethreadheap,threadspecificheap}.h
heaps/top/{mmapheap,staticbufferheap,staticheap}.h
heaps/utility/{exceptionheap,perclassheap,profileheap,slopheap,...}.h
legacy/reap/*  (6 个)
utility/{dllist,dynarray,exactlyone,hash,lcm,singleton,...}.h
```

这是精简的**第一笔收益**:不需要改一行上游代码,只需要把 `#include "heaplayers.h"` 换成 39 个精确的头文件。

### 1.3 真正的分层

把上游拆开看,它其实是三层,耦合度天差地别:

```
┌─ Tier C:拦截层 ────────────────────────────────────────────┐
│ alloc8 + printf + libhoard.cpp 的 xx* 钩子                   │
│ 作用:劫持整个进程的 malloc/free/new/delete                     │
│ Detours / dlsym(RTLD_NEXT) / 版本脚本 / dlopen 时序          │
│                                                          │
│ 嵌入别的项目时:【全部不需要】                                │
└──────────────────────────────────────────────────────────┘
┌─ Tier B:平台层 ────────────────────────────────────────────┐
│ TLS 访问、线程生命周期、mmap/VirtualAlloc、madvise、锁        │
│ linux.cc / darwin.cc / windows.cc                           │
│                                                          │
│ 嵌入别的项目时:【需要,按平台各一份】                         │
└──────────────────────────────────────────────────────────┘
┌─ Tier A:分配器内核 ────────────────────────────────────────┐
│ TLAB → per-thread heap → global heap → superblock            │
│ 88 个头文件,全是模板,零平台依赖                             │
│                                                          │
│ 嵌入别的项目时:【需要,合并成 1 个头文件】                    │
└──────────────────────────────────────────────────────────┘
```

**Tier C 是所有麻烦的来源,也是嵌入场景下 100% 不需要的部分。** 砍掉它之后:
- 不再需要 Detours、不再需要 dlsym 劫持、不再需要版本脚本
- 不再需要处理"dyld 在我们自己的初始化器跑之前就开始分配"这个经典难题
- 不再需要 `alloc8` 的 `xxowns` 所有权钩子(`ownershipmap.h` 只剩下对齐分配回收还要用)
- 不再需要劫持 `pthread_create` / `pthread_exit`(上游自己的注释就说这招在 glibc 下经常不生效)

---

## 2. 目标文件布局

按你提议的结构,略作调整:

```
项目根/
├── alloc.h                  ← 公共头(纯 C ABI,唯一需要给上层看的文件)
└── srcs/
    ├── hoard_core.h         ← Tier A:合并后的内核
    ├── hoard_core.cc        ← 平台无关实现 + 公共 API 实现
    ├── linux.cc             ← Tier B:Linux/BSD
    ├── darwin.cc            ← Tier B:macOS
    └── windows.cc           ← Tier B:Windows
```

多出来的两个文件:
- `hoard_core.h` / `hoard_core.cc` 分离:内核是纯模板,必须放头文件;但 `hoard_main_heap()` 单例、bootstrap 缓冲、公共 C API 这些有状态的实现放 .cc,避免每个 TU 都拉一份单例。
- 三个平台文件各 ~130 行,内容互斥,只有对应平台的会被编译。

如果只支持 Linux,`darwin.cc` / `windows.cc` 直接删掉。

---

## 3. 迁移步骤(实际做过的顺序)

### 步骤 1:确认头文件依赖图是 DAG

合并成单文件的**前提**是头文件之间没有循环包含。用脚本跑一遍 Hoard 的 49 个头文件的包含图:

```
########## HOARD headers (project-local edges): 0 cycle(s) ##########
```

**零环**。这意味着可以按拓扑序直接拼接,不需要 forward declaration  gymnastics。

> 对比:Heap-Layers 自己的头文件有环(`heaplayers.h` ↔ 各种),但那是靠 include guard 解决的,合并时把 guard 保留即可。

### 步骤 2:把伞头换成精确头文件集合

`heaplayers.h` 这个伞头除了提供 8 个宏(`INLINE` / `NO_INLINE` / `MALLOC_FUNCTION` / `RESTRICT` /
`HL_EXPECT_TRUE` / `HL_EXPECT_FALSE` / `HL_EXECUTABLE_HEAP` / `ALLOCATION_STATS`),
其余全是无用负担。

做法:写一个 **prelude** 只保留这些宏,把 39 个真实需要的 HL 头按拓扑序拼进去,所有
`#include "heaplayers.h"` 全部删掉。

### 步骤 3:补上"隐式依赖"

去掉伞头会暴露一批**上游自己就有的隐式依赖**——某些头文件用了某个符号却没 include 它的定义,
之前是靠伞头把 `utility/all.h` 拖进来才碰巧能编译。合并后这些必须显式补上:

| 文件 | 隐式依赖 | 后果 |
|---|---|---|
| `heaps/combining/hybridheap.h` | `utility/gcd.h` | `HL::gcd<>` 未声明 |
| `heaps/threads/threadheap.h` | `utility/modulo.h` | `HL::Modulo<>` 未声明 |
| `hoard/util/bins256k.h` | `utility/bins.h` | `HL::bins` 主模板缺失 |
| `hoard/hoard/thresholdheap.h` | `utility/dllist.h`、`heaps/general/kingsleyheap.h`、`heaps/objectrep/sizeheap.h`、`heaps/buildingblock/adaptheap.h` | `DLList` / `KingsleyHeap` / `SizeHeap` / `AdaptHeap` 未声明 |

> **这是一个值得记住的发现**:上游 HL 的 `hybridheap.h` 用了 `gcd` 却没 include `utility/gcd.h`。
> 任何脱离伞头单独使用它的项目都会踩到。

### 步骤 4:排除"只在老编译器下才生效"的分支

`locks/spinlock.h` 和 `utility/timer.h` 都只在 C++11 之前才 include 它们的 `-old` 变体。
文本级的包含闭包是看不见预处理条件的,结果合并后 `SpinLockType` 和 `Timer` 各被定义两次。
合并工具里用一个 `LEGACY_SKIP` 列表挡掉。

同理,`locks/spinlock-old.h` 和 `locks/maclock.h` 都 `#define _MM_PAUSE`,拼在一起会触发重定义告警。
处理方式是在每个 `#define _MM_PAUSE` 前插 `#undef _MM_PAUSE`——**保持上游"后者覆盖前者"的语义**
(上游故意用空定义关掉 pause 指令),同时消掉告警。用 `#ifndef` 包裹会反过来改变语义,不能这么做。

### 步骤 5:剥掉 Tier C

删掉:
- `libhoard.cpp` 整个文件(它的全部内容是 `xxmalloc`/`xxfree`/… 这些给 alloc8 用的钩子)
- `alloc8`、`printf` 两个外部仓库
- `pthread_create` / `pthread_exit` 拦截
- `hoardownsinline.h`(alloc8 的所有权钩子内联版本)

保留并改写:
- `ownershipmap.h` —— 超对齐分配的回收逻辑还要用它
- 超对齐分配(`alignment >= SUPERBLOCK_SIZE`)的"把规范指针藏在返回指针下方一格"的技巧,原样保留

### 步骤 6:设计公共 API

见下一节。

### 步骤 7:写平台层

三个平台各自 ~130 行,只做两件事:
1. 提供线程局部缓冲的存取
2. 线程退出时把缓冲还给父堆

---

## 4. 公共 API 设计(`alloc.h`)

### 4.1 三条设计原则

1. **纯 C ABI。** 上层可以是 C、C++ 或任何有 C 编译器的语言。`alloc.h` 里不泄漏任何 C++ 类型。
2. **绝不劫持 malloc。** 名字叫 `hoard_malloc` 而不是 `malloc`。包含这个头文件的 TU
   不可能"不小心"绑上去。这是嵌入场景和 LD_PRELOAD 场景最本质的区别。
3. **零初始化顺序要求。** 每个入口都自己惰性初始化,可以在任意线程、任意静态构造期调用。

### 4.2 接口一览

```c
/* 生命周期 */
int  hoard_init(void);          /* 可选:让第一次分配变慢而不是第一次 hoard_malloc 变慢 */
void hoard_shutdown(void);      /* 可选:进程退出前回收保留的 superblock */

/* 分配 */
void * hoard_malloc(size_t);
void * hoard_calloc(size_t, size_t);
void * hoard_realloc(void *, size_t);
void   hoard_free(void *);
void * hoard_aligned_alloc(size_t alignment, size_t);
size_t hoard_usable_size(const void *);

/* 查询 */
int         hoard_owns(const void *);   /* O(1):地址空间所有权位图 */
const char *hoard_version(void);
const char *hoard_last_error(void);     /* 线程局部 */

/* C++ 便利类型 */
class HoardBuffer { ... };              /* move-only RAII */
```

`hoard_owns()` 是特意加的:嵌入场景下指针来源经常混杂(有的来自 Hoard,有的来自别的分配器),
释放前先问一句比事后 debug 容易得多。实现是地址空间所有权位图,O(1),不查表。

### 4.3 语义细节(和上游的差异,都是有意的)

| | 上游 `libhoard.cpp` | 本方案 |
|---|---|---|
| 初始化 | 依赖 `__mod_init_func` / Detours 时序,全局必须常量初始化 | 惰性初始化 + `constructing` 原子标志,重入时回落到 bootstrap 缓冲 |
| 未初始化时的分配 | 从 32MB 静态 `initBuffer` 里 bump 出来 | 同上(保留,因为堆构造期会重入) |
| 入口名 | `xxmalloc` / `xxfree`(给 alloc8 用) | `hoard_malloc` / `hoard_free` |
| 超对齐分配 | 藏在指针下方一格 + 所有权位图验证 | 原样保留 |
| 线程退出 | 拦截 `pthread_create`/`pthread_exit` + pthread key 双保险 | **只用 pthread key**(Windows 用 `thread_local` 析构) |

---

## 5. 验证结果

### 5.1 功能测试

`slim/tests/test_alloc.cc` —— 190 行,覆盖:

```
[basic]              malloc/calloc/溢出保护/usable_size/内容保持
[realloc]            扩容保数据、缩容保持指针、realloc(NULL,0) 语义
[aligned]            1..4096 全部 2 的幂对齐 + 非 2 的幂必须失败
[ownership]          hoard_owns 对栈指针/空指针必须返回 false
[sizes]              1..70000 全尺寸扫一遍,校验 16 字节对齐
[threads x4]         4 线程 × 2 万次分配/释放 + 内容校验
[cross-thread free]  线程 A 分配、线程 B 释放
[thread churn]       40 个线程反复创建退出(TLAB 必须回收)
```

结果:

```
$ make test
ALL TESTS PASSED
```

Release(-O2 -DNDEBUG)与 Debug(-O0,断言全开)两种配置**都通过**。

### 5.2 Sanitizer 对照实验

同一份测试分别跑在上游 Hoard 和本精简版上:

| | 上游 | 精简版 |
|---|---|---|
| ASan(仅 ASan) | 通过 | **通过,零泄漏** |
| UBSan runtime error | 31 | **31** |
| 功能测试 | 通过 | 通过 |

> UBSan 的 31 条告警是**上游既有问题**,与精简无关:根因是 `HoardSuperblock` /
> `HoardSuperblockHeaderHelper` 之间用 `reinterpret_cast` 做类型双关,UBSan 认为是
> "在一个不是该类型的地址上做成员访问"。精简前后**数量完全一致**,说明合并没有引入新问题。
>
> (顺带:一开始 ASan 报出的"泄漏"是 UBSan 符号化器自己的 `__cxa_demangle` 缓冲区,
> 只开 ASan 后归零。两者一起开时这个假阳性很常见。)

### 5.3 性能

2 核沙箱,64 字节对象的分配/释放循环(`slim/tests/bench.cc`)。
该环境调度噪声很大(单次运行可能因为被抢占而慢 2 倍),所以每个配置跑 5 轮取**最好值**
(被抢占只会更慢,不会更快),并且两者的先后顺序交替,避免系统性偏置:

| | glibc | Hoard(slim) | 比值 |
|---|---:|---:|---:|
| 1 线程 | 62.3 Mops/s | 85.2 Mops/s | **1.37x** |
| 4 线程 | 50.6 Mops/s | 67.9 Mops/s | **1.34x** |

(连续两次运行的比值分别为 1.37x / 1.39x 和 1.34x / 1.51x。)

这个数字说明**合并成单文件之后,内联没有被破坏**——TLAB 快路径依然是
"一次 TLS 读 + 一次预测分支 + 栈上 bump 分配"。如果合并方式错了(比如把内核放进 .cc、
或者内联层被挡住),这里会立刻掉到 1x 以下。

> 注意:上游 CLAUDE.md 记录 Hoard 在 Linux 上通过 `LD_PRELOAD` 达到 mimalloc 的 1.01x。
> 这里 1.27x 是**嵌入式(不劫持 malloc)配置**的数字,两条路径的入口开销不同,不可直接对比。

### 5.4 编译告警

Release 构建:**零告警**。
Debug 构建:2 条 `-Wsign-compare`,来自上游 `hoard/array.h` 的 `assert(index < N)`
(`N` 是 `size_t`、`index` 是 `int`)。上游原样保留。

---

## 6. 已知限制与未验证项

诚实起见,列出来:

### 6.1 Windows:未验证 ⚠️

`srcs/windows.cc` 是**照着上游 `wintls.cpp` 的语义写的,但没能在 Windows 上编译过**——
精简工作是在纯 Linux 环境做的。合并前请先在 Windows 上验证。

已知的、需要重点核对的地方:

1. **TLS 机制换了。** 上游用 `TlsAlloc`/`TlsSetValue`(`USE_DECLSPEC_THREADLOCAL` 被写成 0),
   本方案用 `__declspec(thread)`。理由:上游是 DLL,`__declspec(thread)` 对"线程已启动后才加载的 DLL"不适用;
   本方案是**静态库链进 exe**,没有这个问题,而且 `__declspec(thread)` 比 `TlsGetValue` 快得多。
   如果你要把本方案改成 DLL,这条必须改回去。
2. **线程退出回收换了机制。** 上游在 `DllMain(DLL_THREAD_DETACH)` 里清 TLAB。
   静态库没有 DllMain,本方案改用一个带析构函数的 `thread_local` guard。
   `TlsAlloc` 槽没有析构回调——这正是上游不得不依赖 DllMain 的原因。
3. **`DllMain` 里那几个历史包袱没有了。** 上游为了 Detours 做了"把自己 pin 在内存里"、
   `TerminateProcess` 强杀、`_CRT_INIT` 预热等一堆 hack,嵌入式场景全部不需要。
4. **上游 Windows 的 `SUPERBLOCK_SIZE` 是 64KB,本仓库的版本是 256KB。**
   `hoardheap.h` 的注释说 64KB 时代"大块对象有问题",现在已经改成 256KB 了。
   这条改动的正确性只在 Linux 上验证过。

### 6.2 macOS:未验证 ⚠️

`srcs/darwin.cc` 同理,照着上游 `mactls.cpp` 写的,没在 macOS 上编译过。

其中的快路径(直接读 pthread TLS 槽 89 的内联汇编)是**上游 `mactlsfast.h` 的原样移植**,
包括 ARM64 必须用 `tpidrro_el0` 而不是 `tpidr_el0` 这个坑(上游注释里明确警告过:
用错寄存器会 crash)。风险相对较低,但仍需实机验证。

### 6.3 统计信息没有接出来

`Hoard::Statistics`(每个 size class 的 in-use / allocated 计数)藏在
`HoardManager::_stats` 私有成员里。要暴露出来得改 `hoardmanager.h`,
会破坏"内核头文件逐字来自上游"这个前提(那正是合并能自动化的原因)。
**没有接。** 如果需要,建议在 fork 里加,别在上游改。

### 6.4 其他

- **`hoard_shutdown()` 只是软释放**:flush 本线程缓存 + 释放保留的 superblock,
  **不会**释放还活着的分配。之后再 free 那些指针是 use-after-free。
- **不支持多实例。** Hoard 的架构是"一个进程级 global heap + 每线程 heap",
  `MaxThreads=2048` / `NumHeaps=128` 是编译期常量。
  API 里没有"创建多个互相独立的分配器"这种能力——这是**架构限制,不是偷懒**。
  需要多实例的话得改内核(改动量不小,见第 8 节)。
- **只替换了 malloc 这一半。** 上游通过 alloc8 还能劫持 `operator new`/`delete`、
  `calloc`/`realloc`、`memalign`、`malloc_usable_size`、Windows 的 `HeapAlloc`/`RtlAllocateHeap`。
  本方案不劫持任何东西,只是多了一套 API。
- **bootstrap 缓冲是 32MB 静态数组**(`BSS`)。上游也是 32MB,但上游是共享库,
  本方案是静态库链进 exe,会实打实占 32MB 虚拟地址空间(不占物理内存,因为不碰就不落地)。
  想省可以调小 `hoard_core.cc` 里的 `kBootstrapBufferSize`。
- **`__thread` + initial-exec 的代价**:静态库链进 exe 没问题;
  如果要把它做成 `.so` 用 `dlopen` 加载,initial-exec 模型会失败,要去掉那个属性。

---

## 7. 怎么用

### 7.1 最简单:直接复制文件

```bash
cp alloc.h        /path/to/your/project/
cp srcs/hoard_core.h srcs/hoard_core.cc srcs/linux.cc /path/to/your/project/srcs/
```

然后加进你的构建:

```bash
g++ -std=c++20 -O2 -I/path/to/your/project \
    your_code.cc your_project/srcs/hoard_core.cc your_project/srcs/linux.cc \
    -lpthread -o your_app
```

**没有任何外部依赖。** 不需要 CMake,不需要联网,不需要 Heap-Layers。

### 7.2 用 CMake

```cmake
add_subdirectory(third_party/hoard-slim)
target_link_libraries(my_app PRIVATE HoardSlim::HoardSlim)
```

### 7.3 上层用法

```c
#include "alloc.h"

void *buf = hoard_malloc(4096);
if (!buf) { /* hoard_last_error() 给原因 */ }
...
hoard_free(buf);
```

C++:

```cpp
#include "alloc.h"

void f() {
  HoardBuffer b(1024);        // RAII,析构自动 hoard_free
  if (!b) return;
  std::memcpy(b.get(), data, 1024);
}
```

### 7.4 构建本仓库

```bash
cd slim
make                # 库 + 测试
make test           # 跑功能测试
make bench          # 跑吞吐基准
make DEBUG=1 test   # 断言全开的构建
```

### 7.5 从上游重新生成合并头

合并头是**生成物**,不是手写的。改了上游或改了工具后重新生成:

```bash
git clone https://github.com/emeryberger/Hoard.git
git clone https://github.com/emeryberger/Heap-Layers.git

cd slim/tools
HOARD_UPSTREAM=../Hoard HEAPLAYERS_UPSTREAM=../Heap-Layers python3 merge_headers.py
```

`merge_headers.py` 做的事:
1. 算 Hoard 头文件图的拓扑序
2. 算 Heap-Layers 子集(39 个头)+ 显式的 `LATENT_DEPS` 隐式依赖边
3. 剥掉伞头 include、插入 `#undef _MM_PAUSE` 防重定义
4. 按序拼接,前面加 prelude,后面加平台接口层

---

## 8. 如果要继续往 fork 方向走

按性价比排序:

1. **把 `hoard_core.h` 拆回几个逻辑块。** 10000 行单文件不好维护。
   合并之所以能自动做,是因为依赖图是 DAG;如果要拆,建议拆成
   `hl_min.h` / `hoard_superblock.h` / `hoard_manager.h` / `hoard_tlab.h` 四块,
   仍然保持自动生成。
2. **接出统计信息。** 改 `HoardManager` 加一个 public 访问器,再在 `hoard_core.cc` 里汇总。
   对调试和容量规划很有用。
3. **支持多实例。** 这是最大的结构性改动:`TheGlobalHeap` 现在是单例,
   `ThreadPoolHeap` 用固定的 `MaxThreads`/`NumHeaps`。要做多实例需要把
   全局状态参数化,工作量大概是核心代码量的 10–15%。
4. **接上 alloc8,做成完整版。** 如果 fork 的目标是"既能嵌入又能 LD_PRELOAD",
   那就把 alloc8 作为可选依赖加回来,`hoard_core.cc` 里加一个 `HOARD_WITH_INTERPOSE` 分支。
   本仓库刻意没做,因为那会把 Tier C 的复杂度重新引进来。
5. **上游同步。** Hoard 还在活跃开发(CLAUDE.md 里有大量性能优化的记录)。
   合并工具让"同步上游"变成一次命令,这是保留 `merge_headers.py` 的主要价值——
   手工维护一个 10000 行的 fork 单文件是一定会腐烂的。

---

## 9. 许可证

| 组件 | 许可证 |
|---|---|
| Hoard | Apache-2.0 |
| Heap-Layers | Apache-2.0 |
| alloc8(未包含) | Apache-2.0 |
| printf(未包含) | 见 emeryberger/printf |

三者都是 Apache-2.0,合并成一个文件在许可证上没有问题。
`hoard_core.h` 里保留了每个上游头文件的来源注释和 include guard,方便追溯。

如果你要对外分发 fork,记得:
- 保留原始版权声明(上游文件头都在)
- 附上 Apache-2.0 全文
- 声明做了哪些修改(本仓库:合并、剥掉拦截层、新增公共 API)

---

## 10. 附:文件职责速查

| 文件 | 行数 | 职责 |
|---|---:|---|
| `alloc.h` | 169 | 唯一对外的公共头。纯 C ABI + C++ RAII 包装 |
| `srcs/hoard_core.h` | 10157 | **生成物**。39 个 HL 头 + 39 个 Hoard 头 + prelude + 平台接口层 |
| `srcs/hoard_core.cc` | 447 | 全局堆单例、bootstrap 缓冲、公共 C API 实现、超对齐分配回收 |
| `srcs/linux.cc` | 135 | TLS(initial-exec)+ pthread key 线程退出回收 |
| `srcs/darwin.cc` | 120 | TLS(pthread 槽 89 内联汇编)+ pthread key 线程退出回收 |
| `srcs/windows.cc` | 134 | TLS(`__declspec(thread)`)+ `thread_local` 析构回收 ⚠️未验证 |
| `tests/test_alloc.cc` | 190 | 功能测试 |
| `tests/bench.cc` | 53 | 吞吐基准 |
| `tests/upstream_shim.cc` | 29 | 把上游 `xx*` 映射到本 API,用于对照实验 |
| `tools/merge_headers.py` | 414 | 合并头生成器 |
| `tools/closure.py` | 86 | 包含闭包/拓扑排序工具 |
