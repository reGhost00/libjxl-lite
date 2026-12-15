/* Throughput sanity check for the slim allocator.
 *
 * This sandbox is a noisy 2-core VM: a single run can be off by 2x in
 * either direction because of scheduler preemption. Each configuration is
 * therefore run several times and the BEST result is reported -- a
 * preempted run can only ever be slower, never faster.
 *
 * The order is also alternated between repetitions so that neither
 * configuration systematically gets the favourable slot.
 */
#include "../alloc.h"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <thread>
#include <vector>

static const int kIters = 2000000;
static const int kReps = 5;

template <typename Alloc, typename Free>
static double run(int nthreads, Alloc alloc, Free freefn) {
  auto t0 = std::chrono::steady_clock::now();
  std::vector<std::thread> ts;
  for (int t = 0; t < nthreads; t++) {
    ts.emplace_back([&]() {
      void *ptrs[64] = {nullptr};
      for (int i = 0; i < kIters; i++) {
        int slot = i % 64;
        void *p = alloc(64);
        std::memset(p, i & 0xFF, 64);
        freefn(ptrs[slot]);
        ptrs[slot] = p;
      }
      for (int i = 0; i < 64; i++) freefn(ptrs[i]);
    });
  }
  for (auto &th : ts) th.join();
  auto t1 = std::chrono::steady_clock::now();
  double sec = std::chrono::duration<double>(t1 - t0).count();
  return (double)nthreads * kIters / sec / 1e6;
}

static void *g_malloc(size_t n) { return malloc(n); }
static void g_free(void *p) { free(p); }
static void *h_malloc(size_t n) { return hoard_malloc(n); }
static void h_free(void *p) { hoard_free(p); }

int main() {
  hoard_init();
  for (int nthreads : {1, 4}) {
    double gBest = 0, hBest = 0;
    for (int r = 0; r < kReps; r++) {
      // Alternate which one goes first.
      if (r % 2 == 0) {
        double g = run(nthreads, g_malloc, g_free);
        double h = run(nthreads, h_malloc, h_free);
        if (g > gBest) gBest = g;
        if (h > hBest) hBest = h;
      } else {
        double h = run(nthreads, h_malloc, h_free);
        double g = run(nthreads, g_malloc, g_free);
        if (g > gBest) gBest = g;
        if (h > hBest) hBest = h;
      }
    }
    std::printf("%d thread(s): glibc %6.1f Mops/s   hoard(slim) %6.1f Mops/s   %5.2fx\n",
                nthreads, gBest, hBest, hBest / gBest);
  }
  return 0;
}
