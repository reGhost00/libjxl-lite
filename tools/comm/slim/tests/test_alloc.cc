/* Functional test for the slim Hoard allocator. */
#include "../alloc.h"

#include <atomic>
#include <cstdio>
#include <cstring>
#include <thread>
#include <vector>

static int g_failures = 0;

#define CHECK(cond, msg)                                                      \
  do {                                                                         \
    if (!(cond)) {                                                             \
      std::printf("  FAIL: %s  (%s:%d)\n", (msg), __FILE__, __LINE__);        \
      g_failures++;                                                            \
    }                                                                          \
  } while (0)

static void test_basic() {
  std::printf("[basic]\n");
  CHECK(hoard_init() == 0, "hoard_init failed");

  void *p = hoard_malloc(100);
  CHECK(p != nullptr, "malloc returned null");
  CHECK(hoard_owns(p), "hoard_owns should be true for our pointer");
  CHECK(hoard_usable_size(p) >= 100, "usable size < requested");
  std::memset(p, 0xAB, 100);
  CHECK(((unsigned char *)p)[0] == 0xAB, "memset did not stick");
  hoard_free(p);

  void *z = hoard_malloc(0);
  CHECK(z != nullptr, "malloc(0) should return a unique pointer");
  hoard_free(z);

  void *c = hoard_calloc(16, 8);
  CHECK(c != nullptr, "calloc returned null");
  bool zeroed = true;
  for (int i = 0; i < 128; i++)
    if (((unsigned char *)c)[i] != 0) zeroed = false;
  CHECK(zeroed, "calloc did not zero the memory");
  hoard_free(c);

  // Overflow guard on calloc.
  CHECK(hoard_calloc(SIZE_MAX / 2, 4) == nullptr, "calloc overflow not caught");
}

static void test_realloc() {
  std::printf("[realloc]\n");
  char *p = (char *)hoard_malloc(16);
  CHECK(p != nullptr, "malloc failed");
  std::memset(p, 'x', 16);

  char *q = (char *)hoard_realloc(p, 4096);
  CHECK(q != nullptr, "realloc failed");
  for (int i = 0; i < 16; i++)
    CHECK(q[i] == 'x', "realloc lost data");

  // Shrinking keeps the pointer.
  char *r = (char *)hoard_realloc(q, 8);
  CHECK(r == q, "shrinking realloc should keep the pointer");
  hoard_free(r);

  // realloc(NULL, n) == malloc(n)
  void *s = hoard_realloc(nullptr, 64);
  CHECK(s != nullptr, "realloc(NULL) failed");
  hoard_free(s);

  // realloc(p, 0) == free(p)
  void *t = hoard_malloc(32);
  CHECK(hoard_realloc(t, 0) == nullptr, "realloc(p,0) should return null");
}

static void test_alignment() {
  std::printf("[aligned]\n");
  for (size_t a = 1; a <= 4096; a *= 2) {
    void *p = hoard_aligned_alloc(a, 100);
    CHECK(p != nullptr, "aligned_alloc returned null");
    if (p == nullptr) continue;
    CHECK(reinterpret_cast<uintptr_t>(p) % a == 0, "alignment not honoured");
    CHECK(hoard_owns(p), "aligned pointer not owned");
    CHECK(hoard_usable_size(p) >= 100, "aligned usable size too small");
    std::memset(p, 0x5A, 100);
    hoard_free(p);
  }
  // Non-power-of-two alignment must fail cleanly.
  CHECK(hoard_aligned_alloc(3, 16) == nullptr, "non-pow2 alignment accepted");
  CHECK(hoard_aligned_alloc(0, 16) == nullptr, "zero alignment accepted");
}

static void test_ownership() {
  std::printf("[ownership]\n");
  int stackVar = 0;
  CHECK(!hoard_owns(&stackVar), "stack pointer reported as owned");
  CHECK(!hoard_owns(nullptr), "null reported as owned");
  CHECK(hoard_usable_size(&stackVar) == 0, "foreign pointer has a size");
}

static void test_many_sizes() {
  std::printf("[sizes]\n");
  // Exercise every size class boundary region.
  for (size_t sz = 1; sz <= 70000; sz = sz + (sz < 4096 ? 7 : 971)) {
    void *p = hoard_malloc(sz);
    CHECK(p != nullptr, "malloc failed for a size");
    if (p == nullptr) continue;
    CHECK(((uintptr_t)p) % 16 == 0, "pointer is not 16-byte aligned");
    CHECK(hoard_usable_size(p) >= sz, "usable size < requested");
    std::memset(p, 0x11, sz);
    hoard_free(p);
  }
}

static void test_threads(int nthreads, int nallocs) {
  std::printf("[threads x%d]\n", nthreads);
  std::atomic<int> errors{0};
  std::vector<std::thread> ts;
  for (int t = 0; t < nthreads; t++) {
    ts.emplace_back([&, t]() {
      for (int i = 0; i < nallocs; i++) {
        size_t sz = 8 + ((i * 37 + t * 13) % 4096);
        void *p = hoard_malloc(sz);
        if (p == nullptr) {
          errors++;
          continue;
        }
        std::memset(p, t & 0xFF, sz);
        // Verify the bytes we just wrote.
        unsigned char *b = (unsigned char *)p;
        for (size_t k = 0; k < sz; k += 512) {
          if (b[k] != (unsigned char)(t & 0xFF)) {
            errors++;
            break;
          }
        }
        hoard_free(p);
      }
    });
  }
  for (auto &th : ts) th.join();
  CHECK(errors.load() == 0, "thread errors detected");
}

// Cross-thread free: allocate on one thread, free on another.
static void test_cross_thread_free() {
  std::printf("[cross-thread free]\n");
  const int N = 500;
  std::vector<void *> ptrs(N);
  std::thread producer([&]() {
    for (int i = 0; i < N; i++) ptrs[i] = hoard_malloc(64 + (i % 512));
  });
  producer.join();
  std::thread consumer([&]() {
    for (int i = 0; i < N; i++) hoard_free(ptrs[i]);
  });
  consumer.join();
  CHECK(true, "no crash");
}

// Thread churn: each thread allocates, then exits. The TLAB must be flushed.
static void test_thread_churn() {
  std::printf("[thread churn]\n");
  for (int i = 0; i < 40; i++) {
    std::thread t([]() {
      for (int j = 0; j < 200; j++) {
        void *p = hoard_malloc(128);
        hoard_free(p);
      }
    });
    t.join();
  }
  CHECK(true, "no crash");
}

int main() {
  test_basic();
  test_realloc();
  test_alignment();
  test_ownership();
  test_many_sizes();
  test_threads(4, 20000);
  test_cross_thread_free();
  test_thread_churn();

  if (g_failures == 0) {
    std::printf("\nALL TESTS PASSED\n");
    return 0;
  }
  std::printf("\n%d FAILURE(S)\n", g_failures);
  return 1;
}
