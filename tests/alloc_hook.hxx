// Shared allocation hook for the test binaries.
//
// alloc_hook.cxx replaces the global operator new and
// delete exactly once per binary: it counts allocations
// (tests/test_alloc.cxx asserts steady-state paths do
// not allocate) and can fail allocations at or above a
// threshold (regression 026 injects receive-path
// allocation failure). The replacement lives in one
// translation unit because several build systems link
// the tests and the regressions into a single binary,
// where two replacements would collide at link time.
//
// Under AddressSanitizer or ThreadSanitizer the
// sanitizer owns the allocator, so the replacement is
// disabled (PARLEY_TEST_ALLOC_HOOK 0) and the tests
// that depend on it skip or run without the assertion.

#ifndef PARLEY_TEST_ALLOC_HOOK_HXX
#define PARLEY_TEST_ALLOC_HOOK_HXX

#include <atomic>
#include <cstddef>

#if defined(__SANITIZE_ADDRESS__) || defined(__SANITIZE_THREAD__)
#define PARLEY_TEST_ALLOC_HOOK 0
#elif defined(__has_feature)
#if __has_feature(address_sanitizer) || __has_feature(thread_sanitizer)
#define PARLEY_TEST_ALLOC_HOOK 0
#else
#define PARLEY_TEST_ALLOC_HOOK 1
#endif
#else
#define PARLEY_TEST_ALLOC_HOOK 1
#endif

namespace parley_test {

// Allocations through the replaced operator new.
extern std::atomic<std::size_t> alloc_count;

// Allocations of at least this many bytes fail with
// std::bad_alloc while the threshold is armed. The
// disarmed value is SIZE_MAX (no allocation fails).
extern std::atomic<std::size_t> fail_threshold;

}  // namespace parley_test

#endif
