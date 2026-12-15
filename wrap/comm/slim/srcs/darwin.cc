/* SPDX-License-Identifier: Apache-2.0 */
/*
 * darwin.cc -- macOS platform layer for the slim Hoard allocator.
 *
 * Derived from https://github.com/emeryberger/Hoard (Apache-2.0),
 * specifically src/source/mactls.cpp.
 *
 * This file owns everything that is genuinely operating-system specific:
 *
 *   - the thread-local allocation buffer,
 *   - the thread lifecycle: creating a buffer on a thread's first
 *     allocation and flushing it back when the thread exits.
 *
 * The FAST PATH does not live here. On macOS a __thread variable always
 * goes through _tlv_get_addr(), which costs 50+ cycles per access, so the
 * fast path reads an unused pthread TLS slot directly (slot 89, the same
 * slot mimalloc uses). That inline accessor lives in hoard_core.h; see the
 * "Platform interface" section there.
 *
 * NOT TESTED ON macOS. This file was written against the upstream
 * mactls.cpp semantics but could not be compiled in the Linux-only
 * environment where this slimming was done. Build and run it on macOS
 * before trusting it. See MIGRATION.md, "macOS: unverified".
 */
#ifdef SLIM_PLATFORM_DARWIN
#include "hoard_core.h"

#include <pthread.h>
#include <new>

namespace Hoard {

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
// created this early (the first keys' values live in the thread descriptor),
// so this cannot recurse into the allocator.

namespace {

pthread_key_t g_tlabExitKey;
pthread_once_t g_tlabExitKeyOnce = PTHREAD_ONCE_INIT;
bool g_tlabExitKeyValid = false;

void flushThisThreadTLAB() {
  auto *tlab = hoard_tls_heap();
  if (tlab == nullptr) {
    return;
  }
  // Detach first: anything the flush itself frees, or any later allocation
  // on this thread, must not see a half-destroyed TLAB.
  hoard_tls_set_heap(nullptr);
  if (g_tlabExitKeyValid) {
    pthread_setspecific(g_tlabExitKey, nullptr);
  }
  // The destructor returns every cached object to the parent heap.
  tlab->~TheCustomHeapType();
}

void tlabExitKeyDestructor(void *p) {
  if (p == hoard_tls_heap()) {
    flushThisThreadTLAB();
  }
}

void makeTLABExitKey() {
  g_tlabExitKeyValid =
      (pthread_key_create(&g_tlabExitKey, tlabExitKeyDestructor) == 0);
}

// The TLAB itself lives in a thread-local buffer rather than on the heap:
// it must not go through the allocator it belongs to, and it must stay at
// a fixed address for the life of the thread.
__thread double tlabBuffer[(sizeof(TheCustomHeapType) / sizeof(double)) + 1];

} // namespace

// ── The cold path ──────────────────────────────────────────────────────────
//
// Creating this thread's TLAB. Kept out of line so the fast path stays a
// single TLS load plus a predicted-not-taken branch.

TheCustomHeapType *hoard_initialize_thread_heap() {
  auto *tlab = hoard_tls_heap();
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
  hoard_tls_set_heap(tlab);

  // Register for teardown at thread exit. Done after the pointer is
  // published so that, should anything here allocate, it hits the TLAB
  // rather than recursing into initialization.
  pthread_once(&g_tlabExitKeyOnce, makeTLABExitKey);
  if (g_tlabExitKeyValid) {
    pthread_setspecific(g_tlabExitKey, tlab);
  }
  return tlab;
}

} // namespace Hoard
#endif // SLIM_PLATFORM_DARWIN