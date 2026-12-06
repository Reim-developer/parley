// Steady-state allocation counts, reported as
// allocs/op and bytes/op counters. The global operator
// new/delete are replaced with counting versions (the
// approach of tests/test_alloc.cxx, extended to array
// and aligned forms). Sessions warm up first (buffer
// growth settles), the counters reset, and the measured
// rounds run with every payload verified. Counts cover
// the whole process during the measured region.

#include "bench_common.hxx"

#include <cstdlib>
#include <new>

namespace bench {

std::atomic<std::size_t>& alloc_count() {
    static std::atomic<std::size_t> c{0};
    return c;
}

std::atomic<std::size_t>& alloc_bytes() {
    static std::atomic<std::size_t> b{0};
    return b;
}

void verify_alloc() {
    ParleyLockstepSession parley(256);
    BaselineLockstepSession baseline(256);
    require(parley.warmup(100) && baseline.warmup(100), "alloc warmup");
    std::uint64_t sink = 0;
    alloc_reset();
    for (int i = 0; i < 200; ++i)
        require(parley.round(sink, true), "alloc parley round");
    for (int i = 0; i < 200; ++i)
        require(baseline.round(sink, true), "alloc baseline round");
    benchmark::DoNotOptimize(sink);
    MpLockstepSession mp;
    require(mp.warmup(50), "alloc MP warmup");
    for (int i = 0; i < 100; ++i)
        require(mp.cycle(sink, true), "alloc MP cycle");
    require(mp.finish(), "alloc MP finish");
}

}  // namespace bench

namespace {

// Read the counters into locals before assigning into
// state.counters: the assignment itself allocates, and
// that allocation must not enter the measured count.
void report_alloc_counters(benchmark::State& state) {
    const std::size_t count =
        bench::alloc_count().load(std::memory_order_relaxed);
    const std::size_t bytes =
        bench::alloc_bytes().load(std::memory_order_relaxed);
    const double iters = static_cast<double>(state.iterations());
    state.counters["allocs/op"] = static_cast<double>(count) / iters;
    state.counters["bytes/op"] = static_cast<double>(bytes) / iters;
}

void BM_AllocParleyFixed(benchmark::State& state) {
    bench::FixedLockstepSession session;
    bench::require(session.warmup(1000), "parley fixed warmup");
    std::uint64_t sink = 0;
    bench::alloc_reset();
    for (auto _ : state) {
        bench::require(session.round(sink, true), "parley fixed round");
    }
    benchmark::DoNotOptimize(sink);
    report_alloc_counters(state);
    state.SetItemsProcessed(static_cast<std::int64_t>(state.iterations()) *
                            2);
}

void BM_AllocParleyString(benchmark::State& state) {
    const auto size = static_cast<std::size_t>(state.range(0));
    bench::ParleyLockstepSession session(size);
    bench::require(session.warmup(1000), "parley string warmup");
    std::uint64_t sink = 0;
    bench::alloc_reset();
    for (auto _ : state) {
        bench::require(session.round(sink, true), "parley string round");
    }
    benchmark::DoNotOptimize(sink);
    report_alloc_counters(state);
    state.SetItemsProcessed(static_cast<std::int64_t>(state.iterations()) *
                            2);
}

void BM_AllocBaselineString(benchmark::State& state) {
    const auto size = static_cast<std::size_t>(state.range(0));
    bench::BaselineLockstepSession session(size);
    bench::require(session.warmup(1000), "baseline string warmup");
    std::uint64_t sink = 0;
    bench::alloc_reset();
    for (auto _ : state) {
        bench::require(session.round(sink, true), "baseline string round");
    }
    benchmark::DoNotOptimize(sink);
    report_alloc_counters(state);
    state.SetItemsProcessed(static_cast<std::int64_t>(state.iterations()) *
                            2);
}

void BM_AllocMpCycle(benchmark::State& state) {
    bench::MpLockstepSession session;
    bench::require(session.warmup(1000), "MP alloc warmup");
    std::uint64_t sink = 0;
    bench::alloc_reset();
    for (auto _ : state) {
        bench::require(session.cycle(sink, true), "MP alloc cycle");
    }
    benchmark::DoNotOptimize(sink);
    report_alloc_counters(state);
    bench::require(session.finish(), "MP alloc finish");
    state.SetItemsProcessed(static_cast<std::int64_t>(state.iterations()) *
                            3);
}

}  // namespace

BENCHMARK(BM_AllocParleyFixed)->Unit(benchmark::kNanosecond);
BENCHMARK(BM_AllocParleyString)
    ->Arg(8)
    ->Arg(256)
    ->Arg(4096)
    ->Unit(benchmark::kNanosecond);
BENCHMARK(BM_AllocBaselineString)
    ->Arg(8)
    ->Arg(256)
    ->Arg(4096)
    ->Unit(benchmark::kNanosecond);
BENCHMARK(BM_AllocMpCycle)->Unit(benchmark::kNanosecond);

// Counting replacements for the global allocation
// functions. Everything in the process (library,
// standard library, benchmark framework) allocates
// through these.

void* operator new(std::size_t n) {
    bench::alloc_count().fetch_add(1, std::memory_order_relaxed);
    bench::alloc_bytes().fetch_add(n, std::memory_order_relaxed);
    void* p = std::malloc(n == 0 ? 1 : n);
    if (!p) throw std::bad_alloc();
    return p;
}

void* operator new[](std::size_t n) {
    bench::alloc_count().fetch_add(1, std::memory_order_relaxed);
    bench::alloc_bytes().fetch_add(n, std::memory_order_relaxed);
    void* p = std::malloc(n == 0 ? 1 : n);
    if (!p) throw std::bad_alloc();
    return p;
}

void* operator new(std::size_t n, const std::nothrow_t&) noexcept {
    bench::alloc_count().fetch_add(1, std::memory_order_relaxed);
    bench::alloc_bytes().fetch_add(n, std::memory_order_relaxed);
    return std::malloc(n == 0 ? 1 : n);
}

void* operator new[](std::size_t n, const std::nothrow_t&) noexcept {
    bench::alloc_count().fetch_add(1, std::memory_order_relaxed);
    bench::alloc_bytes().fetch_add(n, std::memory_order_relaxed);
    return std::malloc(n == 0 ? 1 : n);
}

void* operator new(std::size_t n, std::align_val_t a) {
    bench::alloc_count().fetch_add(1, std::memory_order_relaxed);
    bench::alloc_bytes().fetch_add(n, std::memory_order_relaxed);
#ifdef _WIN32
    void* p = _aligned_malloc(n == 0 ? 1 : n, static_cast<std::size_t>(a));
    if (p == nullptr) throw std::bad_alloc();
    return p;
#else
    void* p = nullptr;
    if (posix_memalign(&p, static_cast<std::size_t>(a), n == 0 ? 1 : n) != 0)
        throw std::bad_alloc();
    return p;
#endif
}

void* operator new[](std::size_t n, std::align_val_t a) {
    bench::alloc_count().fetch_add(1, std::memory_order_relaxed);
    bench::alloc_bytes().fetch_add(n, std::memory_order_relaxed);
#ifdef _WIN32
    void* p = _aligned_malloc(n == 0 ? 1 : n, static_cast<std::size_t>(a));
    if (p == nullptr) throw std::bad_alloc();
    return p;
#else
    void* p = nullptr;
    if (posix_memalign(&p, static_cast<std::size_t>(a), n == 0 ? 1 : n) != 0)
        throw std::bad_alloc();
    return p;
#endif
}

#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wmismatched-new-delete"
#endif
void operator delete(void* p) noexcept { std::free(p); }
void operator delete(void* p, std::size_t) noexcept { std::free(p); }
void operator delete[](void* p) noexcept { std::free(p); }
void operator delete[](void* p, std::size_t) noexcept { std::free(p); }
#ifdef _WIN32
void operator delete(void* p, std::align_val_t) noexcept {
    _aligned_free(p);
}
void operator delete(void* p, std::size_t, std::align_val_t) noexcept {
    _aligned_free(p);
}
void operator delete[](void* p, std::align_val_t) noexcept {
    _aligned_free(p);
}
void operator delete[](void* p, std::size_t, std::align_val_t) noexcept {
    _aligned_free(p);
}
#else
void operator delete(void* p, std::align_val_t) noexcept { std::free(p); }
void operator delete(void* p, std::size_t, std::align_val_t) noexcept {
    std::free(p);
}
void operator delete[](void* p, std::align_val_t) noexcept { std::free(p); }
void operator delete[](void* p, std::size_t, std::align_val_t) noexcept {
    std::free(p);
}
#endif
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC diagnostic pop
#endif
