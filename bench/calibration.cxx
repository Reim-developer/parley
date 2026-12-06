// Component calibration for the 4 KiB results: prices
// the primitive operations the ping-pong benchmarks
// compose (memcpy, the benchmark checksum, string
// materialization, vector insert of a string range,
// malloc/free) on the measurement machine. Not part of
// the benchmark suite; evidence for interpreting the
// 4 KiB overhead.

#include <benchmark/benchmark.h>

#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

namespace {

constexpr std::size_t kN = 4096;

std::uint64_t sum_bytes(const std::uint8_t* p, std::size_t n) {
    std::uint64_t a0 = 0, a1 = 0, a2 = 0, a3 = 0;
    std::size_t i = 0;
    for (; i + 4 <= n; i += 4) {
        a0 += p[i];
        a1 += p[i + 1];
        a2 += p[i + 2];
        a3 += p[i + 3];
    }
    for (; i < n; ++i) a0 += p[i];
    return a0 + a1 + a2 + a3;
}

void BM_Memcpy4K(benchmark::State& state) {
    std::vector<std::uint8_t> src(kN, 7), dst(kN);
    for (auto _ : state) {
        std::memcpy(dst.data(), src.data(), kN);
        benchmark::DoNotOptimize(dst.data());
        benchmark::ClobberMemory();
    }
    state.SetBytesProcessed(static_cast<std::int64_t>(state.iterations()) *
                            static_cast<std::int64_t>(kN));
}

void BM_SumBytes4K(benchmark::State& state) {
    std::vector<std::uint8_t> src(kN, 7);
    std::uint64_t sink = 0;
    for (auto _ : state) {
        sink += sum_bytes(src.data(), kN);
    }
    benchmark::DoNotOptimize(sink);
    state.SetBytesProcessed(static_cast<std::int64_t>(state.iterations()) *
                            static_cast<std::int64_t>(kN));
}

void BM_StringCtor4K(benchmark::State& state) {
    std::vector<std::uint8_t> src(kN, 7);
    for (auto _ : state) {
        std::string d(reinterpret_cast<const char*>(src.data()), kN);
        benchmark::DoNotOptimize(d.data());
        benchmark::ClobberMemory();
    }
    state.SetBytesProcessed(static_cast<std::int64_t>(state.iterations()) *
                            static_cast<std::int64_t>(kN));
}

void BM_VectorInsert4K(benchmark::State& state) {
    std::string s(kN, 'x');
    std::vector<std::uint8_t> buf;
    buf.reserve(8192);
    for (auto _ : state) {
        buf.clear();
        buf.resize(4);
        buf.insert(buf.end(), s.begin(), s.end());
        benchmark::DoNotOptimize(buf.data());
        benchmark::ClobberMemory();
    }
    state.SetBytesProcessed(static_cast<std::int64_t>(state.iterations()) *
                            static_cast<std::int64_t>(kN));
}

void BM_MallocFree4097(benchmark::State& state) {
    for (auto _ : state) {
        void* p = std::malloc(4097);
        benchmark::DoNotOptimize(p);
        std::free(p);
    }
}

}  // namespace

BENCHMARK(BM_Memcpy4K)->Unit(benchmark::kNanosecond);
BENCHMARK(BM_SumBytes4K)->Unit(benchmark::kNanosecond);
BENCHMARK(BM_StringCtor4K)->Unit(benchmark::kNanosecond);
BENCHMARK(BM_VectorInsert4K)->Unit(benchmark::kNanosecond);
BENCHMARK(BM_MallocFree4097)->Unit(benchmark::kNanosecond);

BENCHMARK_MAIN();
