/* SPDX-License-Identifier: Apache-2.0 */
/*
 * windows.cc -- Windows platform layer for the slim Hoard allocator.
 *
 * Derived from https://github.com/emeryberger/Hoard (Apache-2.0),
 * specifically src/source/wintls.cpp.
 *
 * This file owns everything that is genuinely operating-system specific:
 *
 *   - the thread-local allocation buffer,
 *   - the thread lifecycle: creating a buffer on a thread's first
 *     allocation and flushing it back when the thread exits.
 *
 * Everything else -- the heap hierarchy itself -- is platform independent
 * and lives in hoard_core.cc / hoard_core.h.
 *
 * NOT TESTED ON WINDOWS. This file was written against the upstream
 * wintls.cpp semantics but could not be compiled in the Linux-only
 * environment where this slimming was done. Build and run it on Windows
 * before trusting it. See MIGRATION.md, "Windows: unverified".
 *
 * Deliberate difference from upstream: upstream builds a DLL and does its
 * per-thread setup in DllMain (DLL_THREAD_ATTACH / DLL_THREAD_DETACH).
 * This build is a STATIC library linked into the host program, so there is
 * no DllMain to hook: the equivalent points are the first allocation on a
 * thread (create the buffer) and thread exit (flush it). Upstream's
 * interposition of the CRT and the Windows heap API is also absent, since
 * this build does not replace the process's malloc.
 */
#ifdef SLIM_PLATFORM_WINDOW
#include <new>

#include "hoard_core.h"

namespace Hoard {

// The thread's allocation buffer.
//
// __declspec(thread) is the fastest TLS available on Windows: a fixed
// offset from the thread's TLS block, no function call on the access path.
// It is read on EVERY allocation and every free.
//
// The trade-off versus upstream: __declspec(thread) does not work for a
// DLL that is loaded dynamically after the threads it will serve have
// started. That is irrelevant here (this is a static library linked into
// the executable), and it is why upstream could not use it.
__declspec(thread) TheCustomHeapType *theTLAB = nullptr;

// ── Thread teardown ────────────────────────────────────────────────────────
//
// A thread's TLAB holds up to MAX_MEMORY_PER_TLAB (16MB) of cached objects.
// When the thread exits, that memory must go back to the parent heap, or a
// program that churns through threads accumulates unbounded memory.
//
// A thread_local object with a destructor is used to flush the buffer at
// thread exit. Unlike upstream's DllMain(DLL_THREAD_DETACH) this also
// covers threads created by any means, and it requires no cooperation from
// the thread's creator.
//
// (Upstream's alternative was DllMain + TlsAlloc/TlsSetValue. TlsAlloc
// slots have no destructor callback, which is why upstream had to do the
// flush in DllMain.)

// namespace {

// The TLAB itself lives in a thread-local buffer rather than on the heap:
// it must not go through the allocator it belongs to, and it must stay at
// a fixed address for the life of the thread. 1456 bytes today; the
// buffer is sized from the type so it tracks any future change.
__declspec(thread) double tlabBuffer[(sizeof(TheCustomHeapType) / sizeof(double)) + 1];

// Registered so that the TLAB is flushed when the thread exits. The
// destructor is declared here and defined below, because it needs the
// flush helper.
struct ThreadExitFlush {
  ~ThreadExitFlush() {
    auto *tlab = theTLAB;
    if (tlab == nullptr) {
      return;
    }
    // Detach first: anything the flush itself frees, or any later allocation
    // on this thread, must not see a half-destroyed TLAB.
    theTLAB = nullptr;
    // The destructor returns every cached object to the parent heap.
    tlab->~TheCustomHeapType();
  }
};

thread_local ThreadExitFlush g_threadExitFlush;

// } // namespace

// // Destroy this thread's TLAB, returning its cached objects to the parent
// // heap. Safe to call when there is no TLAB.
// static void flushThisThreadTLAB() {
  
// }

// namespace {

// ThreadExitFlush::~ThreadExitFlush() { flushThisThreadTLAB(); }

// } // namespace

// ── The cold path ──────────────────────────────────────────────────────────
//
// Creating this thread's TLAB. Kept out of line so the fast path stays a
// single TLS load plus a predicted-not-taken branch.

TheCustomHeapType *hoard_initialize_thread_heap() {
  auto *tlab = theTLAB;
  if (tlab != nullptr) {
    return tlab;
  }

  // The main heap is null while it is still under construction (a
  // re-entrant allocation from within its constructor); the caller then
  // falls back to the bootstrap buffer and we retry on the next call.
  auto *mainHeap = hoard_main_heap();
  if (mainHeap == nullptr) {
    return nullptr;
  }

  new (reinterpret_cast<char *>(&tlabBuffer)) TheCustomHeapType(mainHeap);
  tlab = reinterpret_cast<TheCustomHeapType *>(&tlabBuffer);
  theTLAB = tlab;

  // Touch the guard so its destructor is registered for this thread even
  // if this thread never allocates again.
  (void)&g_threadExitFlush;
  return tlab;
}

} // namespace Hoard
#endif // SLIM_PLATFORM_WINDOW