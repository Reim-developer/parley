// Component calibration for the 4 KiB results: prices the
// primitive operations the ping-pong benchmarks compose
// (memcpy, the benchmark checksum, string materialization,
// vector insert of a string range, malloc/free) on the
// measurement machine. Not part of the benchmark suite;
// evidence for interpreting the 4 KiB overhead.

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace {

using clk = std::chrono::steady_clock;

double ns_between(clk::time_point a, clk::time_point b) {
    return std::chrono::duration<double, std::nano>(b - a).count();
}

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

}  // namespace

int main() {
    constexpr std::size_t kN = 4096;
    constexpr int kR = 200000;
    std::vector<std::uint8_t> src(kN, 7), dst(kN);
    std::string s(kN, 'x');
    std::uint64_t sink = 0;

    auto t0 = clk::now();
    for (int i = 0; i < kR; ++i) {
        std::memcpy(dst.data(), src.data(), kN);
        sink += dst[i & 63];
    }
    auto t1 = clk::now();
    std::printf("memcpy 4KiB: %.1f ns/op\n", ns_between(t0, t1) / kR);

    t0 = clk::now();
    for (int i = 0; i < kR; ++i) sink += sum_bytes(src.data(), kN);
    t1 = clk::now();
    std::printf("sum_bytes 4KiB (bench checksum): %.1f ns/op\n",
                ns_between(t0, t1) / kR);

    t0 = clk::now();
    for (int i = 0; i < kR; ++i) {
        std::string d(reinterpret_cast<const char*>(src.data()), kN);
        sink += d.size() + static_cast<std::uint8_t>(d[3]);
    }
    t1 = clk::now();
    std::printf("string ctor 4KiB (alloc+copy+free): %.1f ns/op\n",
                ns_between(t0, t1) / kR);

    std::vector<std::uint8_t> buf;
    buf.reserve(8192);
    t0 = clk::now();
    for (int i = 0; i < kR; ++i) {
        buf.clear();
        buf.resize(4);
        buf.insert(buf.end(), s.begin(), s.end());
        sink += buf[5];
    }
    t1 = clk::now();
    std::printf("vector<uint8_t>::insert(string range) 4KiB: %.1f ns/op\n",
                ns_between(t0, t1) / kR);

    t0 = clk::now();
    for (int i = 0; i < kR; ++i) {
        void* p = std::malloc(4097);
        sink += p != nullptr;
        std::free(p);
    }
    t1 = clk::now();
    std::printf("malloc+free 4097: %.1f ns/op\n", ns_between(t0, t1) / kR);

    std::printf("sink=%llu\n", static_cast<unsigned long long>(sink));
    return 0;
}
