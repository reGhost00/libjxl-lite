/* SPDX-License-Identifier: Apache-2.0 */
/*
 * hoard_core.cc -- platform-independent part of the slim Hoard allocator.
 *
 * Derived from https://github.com/emeryberger/Hoard (Apache-2.0),
 * specifically src/source/libhoard.cpp.
 *
 * This file owns:
 *   - the process-wide Hoard heap,
 *   - the public C API declared in alloc.h,
 *   - the bootstrap buffer that serves allocations made before (or during)
 *     the heap's own construction.
 *
 * The platform-specific half -- the thread-local buffer and the thread
 * lifecycle -- lives in linux.cc / windows.cc / darwin.cc.
 */



#include <atomic>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <new>

#include "hoard_core.h"

#include "../alloc.h"

// namespace {

// ── The bootstrap buffer ───────────────────────────────────────────────────
//
// Hoard's heap constructor can itself allocate (the global heap's internal
// bookkeeping goes through the allocator). To break that recursion, the very
// first allocations are served from a static bump buffer, and only once the
// heap exists do the real entry points take over.
//
// This mirrors upstream's `initBuffer` in libhoard.cpp. Unlike upstream we
// do NOT need this to survive the dynamic loader's early allocations (we are
// not interposing malloc), but we still need it for construction-time
// re-entrancy.

constexpr size_t kBootstrapBufferSize = 256 * 131072; // 32 MB

alignas(64) char g_bootstrapBuffer[kBootstrapBufferSize];
char *g_bootstrapPtr = g_bootstrapBuffer;

// } // namespace

namespace Hoard {

// ── The process-wide heap ──────────────────────────────────────────────────
//
// Deliberately NOT a guarded function-local static ("magic static"): the
// heap constructor registers static destructors with the CRT, and a guard
// that waits on a condition variable for its own thread can deadlock during
// process teardown. Instead we use constant-initialized atomics (no guard)
// plus a plain, correctly aligned static buffer, and placement-new into it.
//
// Callers that arrive while the heap is still under construction get null
// and are served from the bootstrap buffer instead.

HoardHeapType * hoard_main_heap() {
  alignas(HoardHeapType) static char heapBuffer[sizeof(HoardHeapType)];
  static std::atomic<HoardHeapType *> heap{nullptr};
  static std::atomic<bool> constructing{false};

  auto *p = heap.load(std::memory_order_acquire);
  if (HL_EXPECT_TRUE(p != nullptr)) {
    return p;
  }
  if (constructing.exchange(true, std::memory_order_acq_rel)) {
    // Re-entered from within the constructor (or raced by another thread
    // mid-init). The caller falls back to the bootstrap buffer.
    return nullptr;
  }
  p = new (heapBuffer) HoardHeapType;
  heap.store(p, std::memory_order_release);
  return p;
}

} // namespace Hoard

// ── Public C API ───────────────────────────────────────────────────────────

namespace {

thread_local char t_lastError[64] = {0};

void setLastError(const char *msg) {
  if (msg == nullptr) {
    t_lastError[0] = '\0';
    return;
  }
  std::strncpy(t_lastError, msg, sizeof(t_lastError) - 1);
  t_lastError[sizeof(t_lastError) - 1] = '\0';
}

constexpr size_t kMaxAllocation =
#if HOARD_MAX_ALLOCATION_SIZE > 0
    HOARD_MAX_ALLOCATION_SIZE;
#else
    PTRDIFF_MAX;
#endif

// Serve a request from the bootstrap buffer.
void *bootstrapAlloc(size_t sz) {
  void *ptr = g_bootstrapPtr;
  // Check the remaining capacity BEFORE advancing the pointer: computing
  // g_bootstrapPtr + sz first is pointer-arithmetic overflow for large sz,
  // and the wrapped result can compare below the end and slip past the
  // bounds check. sz is already capped at kMaxAllocation above, so the
  // subtraction cannot underflow.
  if (sz > static_cast<size_t>((g_bootstrapBuffer + kBootstrapBufferSize) -
                               g_bootstrapPtr)) {
    setLastError("out of memory");
    errno = ENOMEM;
    return nullptr;
  }
  g_bootstrapPtr += sz;
  return ptr;
}

bool isBootstrapPointer(const void *ptr) {
  return ptr >= g_bootstrapBuffer &&
         ptr < g_bootstrapBuffer + kBootstrapBufferSize;
}

// ── Over-aligned allocation recovery ───────────────────────────────────────
//
// A pointer aligned to >= SUPERBLOCK_SIZE is itself superblock-aligned, so
// getSuperblock() (a mask down to the superblock base) maps it to itself --
// an address that holds object data, not a superblock header -- and the
// normalize()-based free cannot recover the allocation from it. For such
// requests hoard_aligned_alloc() stashes the canonical (Hoard-issued)
// pointer in the word immediately before the returned pointer; the free,
// usable-size and realloc paths recover it here.
//
// Detection is cheap and safe. A genuine Hoard object pointer is never
// superblock-aligned -- every object starts sizeof(Header) past a superblock
// base -- so a superblock-aligned pointer that Hoard owns can only be one
// of these relocated allocations. Ownership of the byte just below the
// pointer is confirmed via the O(1) ownership map BEFORE any dereference, so
// a stray superblock-aligned pointer into foreign or unmapped memory is
// never read.

typedef Hoard::HoardHeapType::SuperblockType HoardSB;

__attribute__((noinline, cold))
void *recoverOverAligned(void *ptr) {
  const uintptr_t a = reinterpret_cast<uintptr_t>(ptr);
  if (a == 0 || (a & (SUPERBLOCK_SIZE - 1)) != 0) {
    return nullptr; // not superblock-aligned: an ordinary pointer
  }
  // The stash sits in the word just below `ptr`; confirm that byte is
  // Hoard's before touching it (never dereference foreign/unmapped memory).
  if (!Hoard::OwnershipMap<SUPERBLOCK_SIZE>::contains(
          reinterpret_cast<const void *>(a - 1))) {
    return nullptr;
  }
  void *canonical = *reinterpret_cast<void **>(a - sizeof(void *));
  if (canonical == nullptr ||
      reinterpret_cast<uintptr_t>(canonical) >= a ||
      !Hoard::OwnershipMap<SUPERBLOCK_SIZE>::contains(canonical)) {
    return nullptr;
  }
  HoardSB *s = HoardSB::getSuperblock(canonical);
  if (s == nullptr || !s->isValidSuperblock()) {
    return nullptr;
  }
  const size_t objBytes = s->getSize(canonical);
  if (objBytes == 0 ||
      (a - reinterpret_cast<uintptr_t>(canonical)) >= objBytes) {
    return nullptr;
  }
  return canonical;
}

} // namespace

extern "C" {

const char *hoard_version(void) {
  return HOARD_VERSION_STRING "-slim";
}

const char *hoard_last_error(void) {
  return t_lastError[0] ? t_lastError : nullptr;
}

int hoard_init(void) {
  setLastError(nullptr);
  return Hoard::hoard_main_heap() != nullptr ? 0 : -1;
}

void hoard_shutdown(void) {
  // Flush this thread's cache back to the parent heap, then release the
  // retained superblocks. Live allocations are intentionally left alone.
  auto *heap = Hoard::hoard_thread_heap();
  if (heap != nullptr) {
    heap->clear();
  }
  auto *main = Hoard::hoard_main_heap();
  if (main != nullptr) {
    main->releaseHeap();
  }
}

void *hoard_malloc(size_t size) {
  setLastError(nullptr);

  // Single choke point for the oversized-request guard. Every entry point
  // funnels through here, so one check guards them all. It must live here
  // and not rely on a wrapper's own guard: the hot path deliberately
  // bypasses the wrapper, so the wrapper's overflow check never runs there.
  // Without this, a size within sizeof(Header) of SIZE_MAX wraps when the
  // big-object layer adds its header, mapping a tiny superblock while
  // getSize() reports the astronomical requested size -- a heap buffer
  // overflow (CWE-190 -> CWE-787).
  if (HL_EXPECT_FALSE(size > kMaxAllocation)) {
    setLastError("allocation too large");
    errno = ENOMEM;
    return nullptr;
  }

  auto *heap = Hoard::hoard_thread_heap();
  if (heap == nullptr) {
    // The heap is still being constructed (a re-entrant allocation from
    // inside the constructor). Serve from the bootstrap buffer.
    return bootstrapAlloc(size);
  }
  void *ptr = heap->malloc(size);
  if (HL_EXPECT_FALSE(ptr == nullptr)) {
    setLastError("out of memory");
    errno = ENOMEM;
  }
  return ptr;
}

void *hoard_calloc(size_t count, size_t size) {
  setLastError(nullptr);
  if (size != 0 && count > SIZE_MAX / size) {
    setLastError("allocation too large");
    errno = ENOMEM;
    return nullptr;
  }
  const size_t total = count * size;
  void *ptr = hoard_malloc(total);
  if (ptr != nullptr) {
    std::memset(ptr, 0, total);
  }
  return ptr;
}

void hoard_free(void *ptr) {
  if (ptr == nullptr) {
    return;
  }
  // Bootstrap allocations are simply forgotten: the buffer is reclaimed
  // wholesale when the process exits.
  if (HL_EXPECT_FALSE(isBootstrapPointer(ptr))) {
    return;
  }

  // Over-aligned allocations carry a stashed canonical pointer; recover it.
  // One superblock-alignment test on the hot path (predicted-not-taken:
  // ordinary pointers are never aligned here).
  if (HL_EXPECT_FALSE(
          (reinterpret_cast<uintptr_t>(ptr) & (SUPERBLOCK_SIZE - 1)) == 0)) {
    void *canonical = recoverOverAligned(ptr);
    if (canonical != nullptr) {
      ptr = canonical;
    }
  }

  auto *heap = Hoard::hoard_thread_heap();
  if (HL_EXPECT_TRUE(heap != nullptr)) {
    heap->free(ptr);
  }
}

void *hoard_realloc(void *ptr, size_t size) {
  setLastError(nullptr);

  if (ptr == nullptr) {
    return hoard_malloc(size);
  }
  if (size == 0) {
    hoard_free(ptr);
    return nullptr;
  }
  if (HL_EXPECT_FALSE(size > kMaxAllocation)) {
    setLastError("allocation too large");
    errno = ENOMEM;
    return nullptr;
  }
  if (HL_EXPECT_FALSE(isBootstrapPointer(ptr))) {
    // Grow into the real heap and copy what is there.
    void *newPtr = hoard_malloc(size);
    if (newPtr != nullptr) {
      const size_t oldSize =
          static_cast<size_t>((g_bootstrapBuffer + kBootstrapBufferSize) -
                              static_cast<char *>(ptr));
      std::memcpy(newPtr, ptr, oldSize < size ? oldSize : size);
    }
    return newPtr;
  }

  // Get the old size once.
  const size_t oldSize = hoard_usable_size(ptr);

  // Every live Hoard object has a nonzero usable size, so 0 means the
  // pointer could not be mapped back to its allocation. Proceeding would
  // "move" the object by copying zero bytes and then freeing the original
  // -- silently discarding the caller's data. Fail instead: the original
  // block is left untouched, exactly as for any other realloc failure.
  if (HL_EXPECT_FALSE(oldSize == 0)) {
    setLastError("not a live Hoard allocation");
    errno = ENOMEM;
    return nullptr;
  }

  if (size <= oldSize) {
    return ptr;
  }

  void *newPtr = hoard_malloc(size);
  if (newPtr == nullptr) {
    return nullptr;
  }
  std::memcpy(newPtr, ptr, oldSize);
  hoard_free(ptr);
  return newPtr;
}

void *hoard_aligned_alloc(size_t alignment, size_t size) {
  setLastError(nullptr);

  if (alignment == 0 || (alignment & (alignment - 1)) != 0) {
    setLastError("alignment must be a power of two");
    errno = EINVAL;
    return nullptr;
  }
  if (HL_EXPECT_FALSE(size > kMaxAllocation)) {
    setLastError("allocation too large");
    errno = ENOMEM;
    return nullptr;
  }

  // Alignment <= 16: every size class provides it (classes are multiples of
  // 16 and the superblock data area is 16-aligned), so rounding the request
  // up to a multiple of 16 suffices.
  if (alignment <= 16) {
    if (size > kMaxAllocation - 15) {
      setLastError("allocation too large");
      errno = ENOMEM;
      return nullptr;
    }
    size = (size + 15) & ~(size_t)15;
    if (size == 0) {
      size = 16;
    }
    return hoard_malloc(size);
  }

  // Over-allocate so an aligned address can be carved out. Requesting
  // size + alignment guarantees the containing object is strictly larger
  // than `alignment`, which is what makes the two cases below correct.
  if (size > kMaxAllocation - alignment) {
    setLastError("allocation too large");
    errno = ENOMEM;
    return nullptr;
  }
  const size_t totalSize = size + alignment;
  void *ptr = hoard_malloc(totalSize);
  if (ptr == nullptr) {
    return nullptr;
  }

  const uintptr_t addr = reinterpret_cast<uintptr_t>(ptr);
  const uintptr_t alignedAddr = (addr + alignment - 1) & ~(uintptr_t)(alignment - 1);
  void *aligned = reinterpret_cast<void *>(alignedAddr);

  if (alignment < SUPERBLOCK_SIZE) {
    // The aligned pointer stays inside the containing object -- the object is
    // larger than `alignment` (we asked for size + alignment), so alignedAddr
    // < addr + alignment <= addr + objectSize -- and therefore inside that
    // object's FIRST superblock. The normalize()-based free recovers the
    // object base from it directly.
    return aligned;
  }

  // alignment >= SUPERBLOCK_SIZE: `aligned` is itself superblock-aligned, so
  // getSuperblock() cannot locate the header. Stash the canonical Hoard
  // pointer in the word just below `aligned`; hoard_free /
  // hoard_usable_size / hoard_realloc recover it via recoverOverAligned().
  // There is always room and the stash never touches the header: `ptr` is
  // never superblock-aligned, so alignedAddr - addr >= SUPERBLOCK_SIZE -
  // sizeof(Header), which is far larger than sizeof(void*).
  *reinterpret_cast<void **>(alignedAddr - sizeof(void *)) = ptr;
  return aligned;
}

size_t hoard_usable_size(const void *ptr) {
  if (ptr == nullptr) {
    return 0;
  }
  if (isBootstrapPointer(ptr)) {
    return static_cast<size_t>((g_bootstrapBuffer + kBootstrapBufferSize) -
                               static_cast<char *>(const_cast<void *>(ptr)));
  }

  auto *heap = Hoard::hoard_thread_heap();
  if (heap == nullptr) {
    return 0;
  }

  // Over-aligned allocation: report the bytes remaining from `ptr` to the
  // end of the underlying object.
  if (HL_EXPECT_FALSE(
          (reinterpret_cast<uintptr_t>(ptr) & (SUPERBLOCK_SIZE - 1)) == 0)) {
    void *canonical = recoverOverAligned(const_cast<void *>(ptr));
    if (canonical != nullptr) {
      const size_t full = heap->getSize(canonical);
      const size_t off = reinterpret_cast<uintptr_t>(ptr) -
                         reinterpret_cast<uintptr_t>(canonical);
      return (full > off) ? (full - off) : 0;
    }
  }
  return heap->getSize(const_cast<void *>(ptr));
}

int hoard_owns(const void *ptr) {
  if (ptr == nullptr) {
    return 0;
  }
  if (isBootstrapPointer(ptr)) {
    return 1;
  }
  return Hoard::OwnershipMap<SUPERBLOCK_SIZE>::contains(ptr) ? 1 : 0;
}

} // extern "C"
