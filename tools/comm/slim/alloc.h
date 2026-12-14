/* SPDX-License-Identifier: Apache-2.0 */
/*
 * alloc.h -- public API for the slim, embeddable Hoard allocator.
 *
 * Derived from https://github.com/emeryberger/Hoard (Apache-2.0).
 *
 * Design goals for this header:
 *
 *   1. A plain C ABI. The host project may be C, C++, or anything with a C
 *      compiler. No C++ types leak across the boundary.
 *
 *   2. NO interposition. Nothing here replaces the process's malloc. The
 *      host application keeps using its own allocator; these entry points
 *      are an explicit, opt-in second allocator. That is the whole point of
 *      embedding: you get Hoard's scalability for the subsystem you care
 *      about without taking over the whole process.
 *
 *   3. No hidden initialization order requirements. Every entry point
 *      self-initializes lazily and is safe to call from any thread at any
 *      time, including from a static constructor.
 *
 * The allocation functions are drop-in shaped (malloc/calloc/realloc/free
 * semantics) but deliberately NOT named malloc/free, so that a translation
 * unit including this header cannot accidentally bind to them.
 */

#ifndef HOARD_ALLOC_H
#define HOARD_ALLOC_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ── Configuration ───────────────────────────────────────────────────────── */

/* Compile-time knobs. Define before including this header, or in the
 * project's build system. */

/* Largest request the allocator will satisfy, in bytes. Requests above this
 * fail with a null return rather than wrapping an internal size computation.
 * 0 selects the default (PTRDIFF_MAX). */
#ifndef HOARD_MAX_ALLOCATION_SIZE
#define HOARD_MAX_ALLOCATION_SIZE 0
#endif

/* ── Lifecycle ───────────────────────────────────────────────────────────── */

/* Bring the allocator up.
 *
 * Optional: every entry point below initializes the allocator on first use.
 * Call this explicitly if you want the first allocation to be slow rather
 * than the first call to hoard_malloc() from an arbitrary thread.
 *
 * Thread-safe and idempotent. Returns 0 on success, -1 on failure. */
int hoard_init(void);

/* Release process-wide resources held by the allocator.
 *
 * Optional, and only meaningful at process teardown: it flushes this
 * thread's cache and releases the retained (cached) superblocks back to the
 * OS. Allocations that are still live are NOT freed -- freeing them later
 * would be a use-after-free. Do not call this while other threads may still
 * be allocating. */
void hoard_shutdown(void);

/* ── Allocation ──────────────────────────────────────────────────────────── */

/* Allocate `size` bytes. The returned pointer is aligned to at least
 * alignof(max_align_t) (16 bytes on x86-64 and AArch64).
 *
 * Returns null on failure or if `size` exceeds HOARD_MAX_ALLOCATION_SIZE.
 * A `size` of 0 returns a unique, freeable pointer (like malloc(0)). */
void * hoard_malloc(size_t size);

/* Allocate zero-initialized memory for `count` elements of `size` bytes.
 * Fails (returns null) if count * size would overflow. */
void * hoard_calloc(size_t count, size_t size);

/* Resize the allocation at `ptr` to `size` bytes, preserving the old
 * contents up to the smaller of the old and new sizes.
 *
 * `ptr` may be NULL (equivalent to hoard_malloc) and `size` may be 0
 * (equivalent to hoard_free, returning NULL). */
void * hoard_realloc(void *ptr, size_t size);

/* Release an allocation. `ptr` may be NULL (a no-op).
 *
 * Freeing a pointer that did not come from this allocator is undefined
 * behaviour; use hoard_owns() to check first if the provenance is in doubt. */
void hoard_free(void *ptr);

/* Allocate `size` bytes aligned to `alignment` bytes.
 *
 * `alignment` must be a power of two. Alignments up to 16 are satisfied
 * directly by the size classes. Larger alignments are satisfied by
 * over-allocating; the pointer must still be released with hoard_free(). */
void * hoard_aligned_alloc(size_t alignment, size_t size);

/* The number of usable bytes at `ptr` -- the size of the underlying
 * allocation, which may exceed the requested size because objects are
 * carved out of size classes.
 *
 * Returns 0 if `ptr` is not a live allocation of this allocator. */
size_t hoard_usable_size(const void *ptr);

/* Whether `ptr` is (or was) handed out by this allocator.
 *
 * Useful for validating a pointer before freeing it. This is an O(1) check
 * against an address-space ownership bitmap, not a lookup in a table. */
int hoard_owns(const void *ptr);

/* ── Introspection ───────────────────────────────────────────────────────── */

/* A human-readable version string, e.g. "3.2-slim". Never NULL. */
const char * hoard_version(void);

/* ── C++ conveniences ────────────────────────────────────────────────────── */

#ifdef __cplusplus
} /* extern "C" */

/* A minimal RAII wrapper. Move-only; the destructor calls hoard_free(). */
class HoardBuffer {
public:
  HoardBuffer() noexcept : _ptr(nullptr) {}
  explicit HoardBuffer(size_t n) noexcept : _ptr(hoard_malloc(n)) {}
  HoardBuffer(HoardBuffer &&o) noexcept : _ptr(o._ptr) { o._ptr = nullptr; }
  HoardBuffer &operator=(HoardBuffer &&o) noexcept {
    if (this != &o) {
      hoard_free(_ptr);
      _ptr = o._ptr;
      o._ptr = nullptr;
    }
    return *this;
  }
  HoardBuffer(const HoardBuffer &) = delete;
  HoardBuffer &operator=(const HoardBuffer &) = delete;
  ~HoardBuffer() { hoard_free(_ptr); }

  void * get() const noexcept { return _ptr; }
  void * release() noexcept {
    void *p = _ptr;
    _ptr = nullptr;
    return p;
  }
  explicit operator bool() const noexcept { return _ptr != nullptr; }

private:
  void *_ptr;
};
#endif /* __cplusplus */

#ifdef __cplusplus
extern "C" {
#endif

/* ── Error reporting ─────────────────────────────────────────────────────── */

/* A thread-local description of the most recent failure (e.g. "out of
 * memory"). Returns NULL if the last call succeeded. */
const char * hoard_last_error(void);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* HOARD_ALLOC_H */
