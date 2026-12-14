/* Upstream Hoard, adapted to the slim API, for an apples-to-apples
 * comparison of the sanitizer findings. */
#include "../alloc.h"

#include <cstddef>
#include <cstdint>

extern "C" {
void *xxmalloc(size_t);
void xxfree(void *);
void *xxrealloc(void *, size_t);
void *xxcalloc(size_t, size_t);
void *xxmemalign(size_t, size_t);
size_t xxmalloc_usable_size(void *);
}

extern "C" {
int hoard_init(void) { return 0; }
void hoard_shutdown(void) {}
void *hoard_malloc(size_t n) { return xxmalloc(n); }
void *hoard_calloc(size_t c, size_t s) { return xxcalloc(c, s); }
void *hoard_realloc(void *p, size_t n) { return xxrealloc(p, n); }
void hoard_free(void *p) { xxfree(p); }
void *hoard_aligned_alloc(size_t a, size_t n) { return xxmemalign(a, n); }
size_t hoard_usable_size(const void *p) { return xxmalloc_usable_size(const_cast<void *>(p)); }
int hoard_owns(const void *) { return 1; }
const char *hoard_version(void) { return "upstream"; }
const char *hoard_last_error(void) { return nullptr; }
}
