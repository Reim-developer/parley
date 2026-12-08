// The single operator new/delete replacement shared
// by the test binaries; see alloc_hook.hxx.

#include "alloc_hook.hxx"

#include <cstdlib>
#include <limits>
#include <new>

namespace parley_test {

std::atomic<std::size_t> alloc_count{0};
std::atomic<std::size_t> fail_threshold{
    std::numeric_limits<std::size_t>::max()};

}  // namespace parley_test

#if PARLEY_TEST_ALLOC_HOOK
void* operator new(std::size_t n) {
    parley_test::alloc_count.fetch_add(1,
                                       std::memory_order_relaxed);
    if (n >= parley_test::fail_threshold.load(
                 std::memory_order_relaxed)) {
        throw std::bad_alloc();
    }
    void* p = std::malloc(n);
    if (!p) throw std::bad_alloc();
    return p;
}

#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wmismatched-new-delete"
#endif
void operator delete(void* p) noexcept { std::free(p); }
void operator delete(void* p, std::size_t) noexcept { std::free(p); }
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC diagnostic pop
#endif
#endif
