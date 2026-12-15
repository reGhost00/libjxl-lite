/* SPDX-License-Identifier: Apache-2.0 */
/*
 * linux.cc -- Linux / BSD platform layer for the slim Hoard allocator.
 *
 * Derived from https://github.com/emeryberger/Hoard (Apache-2.0),
 * specifically src/source/unixtls.cpp.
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
 * Deliberate difference from upstream: upstream also interposes
 * pthread_create() and pthread_exit(). That exists only to flush TLABs
 * early for the LD_PRELOAD use case, and upstream's own comments note it
 * does not work reliably anyway (glibc's symbol versioning means the
 * interposed pthread_create is often not the one that gets bound). The
 * pthread-key destructor below is the reliable path and covers every
 * thread, no matter how it was created. Since this build does not
 * interpose malloc, there is no reason to interpose pthread either.
 */
#ifdef SLIM_PLATFORM_LINUX
#include "hoard_core.h"

#include <pthread.h>
#include <new>

namespace Hoard {

// The thread's allocation buffer.
//
// The TLS model matters: on ELF this is read on EVERY malloc and free, so
// it uses initial-exec to get a direct %fs-relative access (~3 cycles)
// instead of a call to __tls_get_addr (~20 cycles). The cost of
// initial-exec is that the library cannot be dlopen()ed; for a statically
// linked or normally loaded library that is the right trade.
#if !defined(__APPLE__)
#define HOARD_TLS_MODEL __attribute__((tls_model("initial-exec")))
#else
#define HOARD_TLS_MODEL
#endif

__thread TheCustomHeapType *theTLAB HOARD_TLS_MODEL = nullptr;

// ── Thread teardown ────────────────────────────────────────────────────────
//
// A thread's TLAB holds up to MAX_MEMORY_PER_TLAB (16MB) of cached objects.
// When the thread exits, that memory must go back to the parent heap, or a
// program that churns through threads accumulates unbounded memory.
//
// A pthread key with a destructor is used rather than interposing
// pthread_exit, because the destructor runs on EVERY normal thread exit
// regardless of how the thread was created -- including threads created by
// a static binary, a dlopen'd library, or a raw clone() wrapper.
//
// Neither pthread_key_create nor pthread_setspecific allocates for a key
// created this early (glibc keeps the first 32 keys' values in the thread
// descriptor), so this cannot recurse into the allocator.

namespace {

pthread_key_t g_tlabExitKey;
pthread_once_t g_tlabExitKeyOnce = PTHREAD_ONCE_INIT;
bool g_tlabExitKeyValid = false;

void destroyThreadTLAB(TheCustomHeapType *tlab) {
  if (tlab == nullptr || tlab != theTLAB) {
    return; // Already torn down (an explicit exit path ran first).
  }
  // Detach first: anything the flush itself frees, or any later allocation
  // on this thread, must not see a half-destroyed TLAB.
  theTLAB = nullptr;
  if (g_tlabExitKeyValid) {
    pthread_setspecific(g_tlabExitKey, nullptr);
  }
  // The destructor returns every cached object to the parent heap.
  tlab->~TheCustomHeapType();
}

void tlabExitKeyDestructor(void *p) {
  destroyThreadTLAB(reinterpret_cast<TheCustomHeapType *>(p));
}

void makeTLABExitKey() {
  g_tlabExitKeyValid =
      (pthread_key_create(&g_tlabExitKey, tlabExitKeyDestructor) == 0);
}

} // namespace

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

  // The TLAB is placement-new'd into a thread-local buffer rather than
  // allocated: it must not go through the allocator it belongs to, and it
  // must be at a fixed address for the duration of the thread's life.
  static __thread double tlabBuffer[(sizeof(TheCustomHeapType) /
                                      sizeof(double)) +
                                     1] HOARD_TLS_MODEL;
  new (reinterpret_cast<char *>(&tlabBuffer))
      TheCustomHeapType(mainHeap);
  tlab = reinterpret_cast<TheCustomHeapType *>(&tlabBuffer);
  theTLAB = tlab;

  // Register for teardown at thread exit. Done after theTLAB is published
  // so that, should anything here allocate, it hits the TLAB rather than
  // recursing into initialization.
  pthread_once(&g_tlabExitKeyOnce, makeTLABExitKey);
  if (g_tlabExitKeyValid) {
    pthread_setspecific(g_tlabExitKey, tlab);
  }
  return tlab;
}

} // namespace Hoard
#endif // SLIM_PLATFORM_LINUX