#!/usr/bin/env python3
"""
Produce the slimmed single-header core for Hoard.

  slim/srcs/hoard_core.h   =  minimal Heap-Layers subset + Hoard core,
                              inlined in topological order into ONE file.
"""
import os, re, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import closure as C

HOARD_UPSTREAM = os.environ.get("HOARD_UPSTREAM", "/workspace/hoard")
HEAPLAYERS_UPSTREAM = os.environ.get("HEAPLAYERS_UPSTREAM", "/workspace/Heap-Layers")
HOARD_INC = os.path.join(HOARD_UPSTREAM, "src/include")
HL        = HEAPLAYERS_UPSTREAM
OUT       = os.path.abspath(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "srcs"))

HL_SEED = [
    # -- utilities -----------------------------------------------------------
    "utility/cpp23compat.h",       # HL_EXPECT_TRUE/FALSE, C++23 shims
    "utility/checkpoweroftwo.h",
    "utility/align.h",             # HL::align<>  (used by alignedmmap.h)
    "utility/sllist.h",
    "utility/freesllist.h",
    "utility/dllist.h",            # HL::DLList  (used by hoardheap.h)
    "utility/modulo.h",            # HL::Modulo  (used by threadheap.h)
    "utility/gcd.h",               # HL::gcd     (used by hybridheap.h)
    "utility/ilog2.h",
    "utility/exactlyone.h",        # required by ExactlyOneHeap
    "utility/singleton.h",         # required by UniqueHeap
    "utility/bins.h",              # HL::bins primary template
    "utility/binspow2.h",
    "utility/arch.h",
    "utility/tprintf.h",
    # -- threads -------------------------------------------------------------
    "threads/cpuinfo.h",
    "threads/fred.h",
    # -- locks ---------------------------------------------------------------
    "locks/spinlock.h",
    "locks/posixlock.h",
    "locks/maclock.h",
    "locks/winlock.h",
    # -- heaps ---------------------------------------------------------------
    "heaps/top/mallocheap.h",
    "heaps/special/bumpalloc.h",   # HL::BumpAlloc (used by alignedmmap.h)
    "heaps/buildingblock/freelistheap.h",
    "heaps/buildingblock/adaptheap.h",   # HL::AdaptHeap (used by hoardheap.h)
    "heaps/combining/hybridheap.h",
    "heaps/threads/lockedheap.h",
    "heaps/threads/threadheap.h",
    "heaps/utility/exactlyoneheap.h",    # HL::ExactlyOneHeap
    "heaps/utility/uniqueheap.h",
    "heaps/objectrep/sizeheap.h",        # HL::SizeHeap  (used by thresholdheap.h)
    "heaps/general/kingsleyheap.h",      # HL::KingsleyHeap (used by thresholdheap.h)
    # -- wrappers ------------------------------------------------------------
    "wrappers/ansiwrapper.h",
    "wrappers/mallocinfo.h",
    "wrappers/mmapwrapper.h",
    "wrappers/stlallocator.h",
]

# Legacy headers that upstream includes only for pre-C++11 compilers. The
# closure is textual, so it sees them; a modern compiler never takes those
# branches, and including both variants redefines SpinLockType and Timer.
LEGACY_SKIP = {"locks/spinlock-old.h", "utility/timer-old.h"}

def hl_closure(seed):
    """Expand the HL seed, stopping at the `heaplayers.h` umbrella (which the
    prelude replaces). Every other HL header reachable from the seed must be
    present, or the merged header will not compile."""
    keep, stack = set(), [os.path.join(HL, h) for h in seed]
    while stack:
        f = stack.pop()
        if f in keep or not os.path.isfile(f):
            continue
        keep.add(f)
        for inc in C.inc_re.findall(open(f, encoding="utf-8", errors="replace").read()):
            if os.path.basename(inc) == "heaplayers.h":
                continue          # replaced by the prelude
            r = C.resolve(inc, f)
            if (r and os.path.isfile(r) and r.startswith(HL + os.sep)
                    and r not in keep
                    and os.path.relpath(r, HL) not in LEGACY_SKIP):
                stack.append(r)
    return keep

# Hoard headers that are NOT part of the embeddable core:
#   hoardownsinline.h  - alloc8 interposition hook only (Tier C)
#   inlinetls.h        - Linux TLS accessor; moves into linux.cc
#   mactlsfast.h       - macOS TLS accessor; moves into darwin.cc
#   debugprint.h       - debug printing; not referenced by the core
#   dynamichashtable.h - unused (its .cpp is not compiled upstream either)
#   bumpalloc.h futexlock.h macspinlock.h releaseheap.h remotefreequeue.h
#   percputlab.h       - unused by the core
DROP = {
    "hoard/hoardownsinline.h", "hoard/inlinetls.h", "hoard/mactlsfast.h",
    "util/dynamichashtable.h", "util/bumpalloc.h",
    "util/futexlock.h", "util/macspinlock.h", "util/releaseheap.h",
    "util/remotefreequeue.h", "superblocks/percputlab.h",
}

PREAMBLE = r"""
// ── Heap-Layers prelude ────────────────────────────────────────────────────
#ifndef HL_HEAPLAYERS_H
#define HL_HEAPLAYERS_H
#include <assert.h>
namespace HL {}
#ifndef HL_EXECUTABLE_HEAP
#define HL_EXECUTABLE_HEAP 0
#endif
#ifndef HL_HEAP_NAME
#define HL_HEAP_NAME "Heap Layers"
#endif
#if defined(_MSC_VER)
#pragma inline_depth(255)
#define INLINE __forceinline
#define NO_INLINE __declspec(noinline)
#pragma warning(disable: 4530)
#define MALLOC_FUNCTION
#define RESTRICT
#elif defined(__GNUC__)
#define NO_INLINE       __attribute__ ((noinline))
#define INLINE          inline
#define MALLOC_FUNCTION __attribute__((malloc))
#define RESTRICT        __restrict__
#else
#define NO_INLINE
#define INLINE inline
#define MALLOC_FUNCTION
#define RESTRICT
#endif
#ifndef ALLOCATION_STATS
#define ALLOCATION_STATS 0
#endif
#ifndef HL_USE_XXREALLOC
#define HL_USE_XXREALLOC 0
#endif
#endif // HL_HEAPLAYERS_H
"""

PLATFORM_TAIL = r"""
// ══ Platform interface ═══════════════════════════════════════════════════
// The pieces that genuinely differ per operating system. Everything above
// this line is platform independent.
//
// The per-thread buffer pointer is read on EVERY allocation and EVERY free,
// so how it is reached matters more than anything else in this file:
//   - Linux/BSD: a __thread variable with the initial-exec TLS model, i.e.
//     a direct %fs-relative load (~3 cycles).
//   - Windows:   __declspec(thread), a fixed offset in the thread's TLS
//     block.
//   - macOS:     __thread variables always go through _tlv_get_addr(),
//     which costs 50+ cycles per access, so an unused pthread TLS slot is
//     read directly instead (slot 89 -- the same slot mimalloc uses).

namespace Hoard {

  /// Cold path: create the calling thread's TLAB and publish it.
  /// Implemented by the platform layer (it owns the thread-lifecycle
  /// bookkeeping -- see linux.cc for the pthread-key teardown).
  TheCustomHeapType * hoard_initialize_thread_heap();

  /// The process-wide Hoard heap. Implemented in hoard_core.cc.
  ///
  /// Returns null while the heap is still being constructed, so that a
  /// re-entrant allocation from inside the constructor can be detected and
  /// served from a bootstrap buffer instead.
  HoardHeapType * hoard_main_heap();

#if defined(_WIN32)

  extern __declspec(thread) TheCustomHeapType * theTLAB;

  inline TheCustomHeapType * hoard_thread_heap() {
    TheCustomHeapType * t = theTLAB;
    if (HL_EXPECT_TRUE(t != nullptr)) {
      return t;
    }
    return hoard_initialize_thread_heap();
  }

#elif defined(__APPLE__)

  #define HOARD_TLS_SLOT 89

  #if defined(__x86_64__)

  inline TheCustomHeapType * hoard_tls_heap() {
    void *res;
    const size_t ofs = HOARD_TLS_SLOT * sizeof(void *);
    __asm__ volatile("movq %%gs:%1, %0" : "=r"(res) : "m"(*((void **)ofs)));
    return reinterpret_cast<TheCustomHeapType *>(res);
  }

  inline void hoard_tls_set_heap(TheCustomHeapType *value) {
    const size_t ofs = HOARD_TLS_SLOT * sizeof(void *);
    __asm__ volatile("movq %1, %%gs:%0"
                     : "=m"(*((void **)ofs))
                     : "r"(reinterpret_cast<void *>(value)));
  }

  #elif defined(__aarch64__)

  // NOTE: must read tpidrro_el0 (the READ-ONLY thread pointer), not
  // tpidr_el0. __builtin_thread_pointer() reads the wrong register on
  // macOS and crashes.
  inline TheCustomHeapType * hoard_tls_heap() {
    void **tcb;
    __asm__ volatile("mrs %0, tpidrro_el0\n\tbic %0, %0, #7" : "=r"(tcb));
    return reinterpret_cast<TheCustomHeapType *>(tcb[HOARD_TLS_SLOT]);
  }

  inline void hoard_tls_set_heap(TheCustomHeapType *value) {
    void **tcb;
    __asm__ volatile("mrs %0, tpidrro_el0\n\tbic %0, %0, #7" : "=r"(tcb));
    tcb[HOARD_TLS_SLOT] = value;
  }

  #else
  #error "Unsupported macOS architecture (expected x86_64 or arm64)."
  #endif

  inline TheCustomHeapType * hoard_thread_heap() {
    TheCustomHeapType * t = hoard_tls_heap();
    if (HL_EXPECT_TRUE(t != nullptr)) {
      return t;
    }
    return hoard_initialize_thread_heap();
  }

#else

  #if !defined(INITIAL_EXEC_ATTR)
  #define INITIAL_EXEC_ATTR __attribute__((tls_model("initial-exec")))
  #endif

  extern __thread TheCustomHeapType * theTLAB INITIAL_EXEC_ATTR;

  inline TheCustomHeapType * hoard_thread_heap() {
    TheCustomHeapType * t = theTLAB;
    if (HL_EXPECT_TRUE(t != nullptr)) {
      return t;
    }
    return hoard_initialize_thread_heap();
  }

#endif

}
"""

# Headers that reference a symbol without including the header that defines
# it. Upstream they compile only because `heaplayers.h` (the umbrella) is
# included first and drags in utility/all.h. Removing the umbrella exposes
# them; each needs an explicit edge in the topological order.
LATENT_DEPS = {
    "heaps/combining/hybridheap.h": ["utility/gcd.h"],
    "heaps/threads/threadheap.h": ["utility/modulo.h"],
}

def local_of(f, roots):
    return any(f.startswith(r + os.sep) for r in roots)

def edges_of(f, roots):
    txt = open(f, encoding="utf-8", errors="replace").read()
    out = []
    for inc in C.inc_re.findall(txt):
        r = C.resolve(inc, f)
        if r and os.path.isfile(r) and local_of(r, roots) and r != f:
            out.append(r)
    return out

def reachable(entry, roots):
    seen, stack = set(), list(entry)
    while stack:
        u = stack.pop()
        if u in seen: continue
        seen.add(u)
        for v in edges_of(u, roots):
            if v not in seen: stack.append(v)
    return seen

def topo_order(files, roots):
    deps = {f: set(edges_of(f, roots)) for f in files}
    # Latent dependencies: headers that use a symbol without including the
    # header that defines it, relying on the umbrella to make it visible.
    # The topological sort only respects *declared* edges, so these have to
    # be added explicitly or the definition lands after its use.
    for dependent, providers in LATENT_DEPS.items():
        d = os.path.join(HL, dependent)
        for p in providers:
            deps.setdefault(d, set()).add(os.path.join(HL, p))
    order, state = [], {}
    def visit(u):
        if state.get(u) == 2: return
        if state.get(u) == 1: raise RuntimeError(f"cycle at {u}")
        state[u] = 1
        for v in sorted(deps.get(u, ())):
            if v in deps: visit(v)
        state[u] = 2
        order.append(u)
    for f in sorted(files):
        visit(f)
    return order

def strip(txt, self_path, roots):
    out = []
    for line in txt.splitlines():
        m = C.inc_re.match(line)
        if m:
            inc = m.group(1)
            # The umbrella is never inlined: the prelude above replaces it.
            if os.path.basename(inc) == "heaplayers.h":
                continue
            r = C.resolve(inc, self_path)
            if r and os.path.isfile(r) and (
                local_of(r, roots) or local_of(r, [HL])):
                continue
        out.append(line)
    return "\n".join(out)

def fix_macro_redefs(txt):
    """Upstream defines _MM_PAUSE in two headers with different bodies; the
    second one (empty) deliberately disables the pause instruction. Emitting
    both in one file triggers a redefinition warning, and guarding with
    #ifndef would flip which definition wins. An explicit #undef keeps the
    upstream 'last one wins' semantics and silences the warning."""
    out = []
    for line in txt.splitlines():
        if line.lstrip().startswith("#define _MM_PAUSE"):
            out.append("#undef _MM_PAUSE")
        out.append(line)
    return "\n".join(out)

def emit(files, roots, banner, label):
    parts = [banner]
    for f in files:
        txt = strip(open(f, encoding="utf-8", errors="replace").read(), f, roots)
        rel = f.replace(HOARD_INC + "/", "hoard/").replace(HL + "/", "")
        parts.append(f"\n// ── {rel} " + "─" * max(0, 62 - len(rel)) + "\n")
        parts.append(txt)
    return "\n".join(parts)

def main():
    os.makedirs(OUT, exist_ok=True)

    hl_files = sorted(hl_closure(HL_SEED))
    hl_order = topo_order(hl_files, [HL])

    # Hoard keep-set: reachable from hoardtlab.h (the core entry point),
    # minus the headers dropped above, minus the HL subset (inlined separately).
    hoard_all = []
    for sub in ("hoard", "util", "superblocks"):
        d = os.path.join(HOARD_INC, sub)
        for f in sorted(os.listdir(d)):
            if f.endswith(".h"):
                hoard_all.append(os.path.join(d, f))
    hoard_all.append(os.path.join(HOARD_INC, "VERSION.h"))

    dropped = {os.path.join(HOARD_INC, d) for d in DROP}
    entry = os.path.join(HOARD_INC, "hoard/hoardtlab.h")
    keep = reachable([entry], [HOARD_INC]) - dropped - set(hl_files)
    keep = {f for f in keep if f.endswith(".h")}

    # Anything in `keep` that nothing else reaches is still needed if it is
    # reached *from* the entry point transitively -- reachable() already
    # guarantees that. But headers reachable only through dropped files are
    # removed as well; re-run reachable() restricted to non-dropped edges.
    keep = set()
    stack = [entry]
    seen = set()
    while stack:
        u = stack.pop()
        if u in seen or u in dropped: continue
        seen.add(u)
        if u in hl_files: continue
        keep.add(u)
        for v in edges_of(u, [HOARD_INC]):
            if v not in seen and v not in dropped:
                stack.append(v)

    keep.add(os.path.join(HOARD_INC, "VERSION.h"))
    hoard_order = topo_order(sorted(keep), [HOARD_INC])

    hl_txt  = emit(hl_order, [HL],
        "// ══ Heap-Layers subset (Apache-2.0, github.com/emeryberger/Heap-Layers) ══\n"
        "// Only the ~27 headers Hoard actually references, in topological order.\n",
        "HL")
    hoard_txt = emit(hoard_order, [HOARD_INC],
        "\n// ══ Hoard core (Apache-2.0, github.com/emeryberger/Hoard) ══\n"
        "// Merged from the upstream header DAG; include guards retained.\n",
        "Hoard")

    with open(os.path.join(OUT, "hoard_core.h"), "w") as fh:
        fh.write("// SPDX-License-Identifier: Apache-2.0\n")
        fh.write("// Hoard slim core -- generated by merge_headers.py from\n")
        fh.write("//   https://github.com/emeryberger/Hoard        (Apache-2.0)\n")
        fh.write("//   https://github.com/emeryberger/Heap-Layers  (Apache-2.0)\n")
        fh.write("// Do not edit by hand; regenerate from upstream instead.\n")
        fh.write("#ifndef HOARD_CORE_H\n#define HOARD_CORE_H\n")
        fh.write(PREAMBLE)
        fh.write(fix_macro_redefs(hl_txt))
        fh.write(fix_macro_redefs(hoard_txt))
        fh.write(PLATFORM_TAIL)
        fh.write("\n#endif // HOARD_CORE_H\n")

    n = sum(1 for _ in open(os.path.join(OUT, "hoard_core.h")))
    print(f"hoard_core.h: {n} lines")
    print(f"  HL headers    : {len(hl_order)}")
    print(f"  Hoard headers : {len(hoard_order)}")
    for f in hoard_order: print("     ", f.replace(HOARD_INC + "/", ""))

if __name__ == "__main__":
    main()
