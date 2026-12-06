// Steady-state allocation counting. The global operator
// new/delete are replaced with counting versions (the
// approach of tests/test_alloc.cxx, extended to array and
// aligned forms). Each measurement warms up first, resets
// the counter, then runs a fixed number of operations and
// reports allocations per operation. Counts cover the
// whole process during the measured region.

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

RunOutcome run_mp_cycles(std::size_t warmup, std::size_t iters,
                         const std::function<void()>& after_warmup);

namespace {

bool parley_str_rounds(std::size_t size, std::size_t rounds,
                       std::uint64_t& sink) {
    auto pair = parley::make_pair<str_proto>();
    auto& a = pair.first;
    auto& b = pair.second;
    std::string payload = make_payload(size);
    auto run = [&](std::uint64_t seq0, std::size_t n, bool accumulate) {
        for (std::size_t i = 0; i < n; ++i) {
            const std::uint64_t seq = seq0 + i;
            set_seq(payload, seq);
            auto a1 = std::move(a).send(payload);
            if (!a1) return false;
            auto b1 = std::move(b).recv();
            if (!b1) return false;
            auto got_b = std::move(b1).value();
            if (get_seq(got_b.msg) != seq) return false;
            if (accumulate) sink += sum_bytes(got_b.msg);
            auto b_next = std::move(got_b.next);
            auto b2 = std::move(b_next).send(got_b.msg);
            if (!b2) return false;
            auto a2 = std::move(a1).value().recv();
            if (!a2) return false;
            auto got_a = std::move(a2).value();
            if (get_seq(got_a.msg) != seq) return false;
            if (accumulate) sink += sum_bytes(got_a.msg);
            a = std::move(got_a.next);
            b = std::move(b2).value();
        }
        return true;
    };
    if (!run(0, 1000, false)) return false;
    alloc_reset();
    return run(1000, rounds, true);
}

bool parley_fixed_rounds(std::size_t rounds, std::uint64_t& sink) {
    auto pair = parley::make_pair<fixed_proto>();
    auto& a = pair.first;
    auto& b = pair.second;
    auto run = [&](std::uint32_t seq0, std::size_t n, bool accumulate) {
        for (std::size_t i = 0; i < n; ++i) {
            const std::uint32_t seq = seq0 + static_cast<std::uint32_t>(i);
            auto a1 = std::move(a).send(M{seq});
            if (!a1) return false;
            auto b1 = std::move(b).recv();
            if (!b1) return false;
            auto got_b = std::move(b1).value();
            if (got_b.msg.n != seq) return false;
            if (accumulate) sink += got_b.msg.n;
            auto b2 = std::move(got_b.next).send(M{seq});
            if (!b2) return false;
            auto a2 = std::move(a1).value().recv();
            if (!a2) return false;
            auto got_a = std::move(a2).value();
            if (got_a.msg.n != seq) return false;
            if (accumulate) sink += got_a.msg.n;
            a = std::move(got_a.next);
            b = std::move(b2).value();
        }
        return true;
    };
    if (!run(0, 1000, false)) return false;
    alloc_reset();
    return run(1000, rounds, true);
}

bool baseline_rounds(std::size_t size, std::size_t rounds,
                     std::uint64_t& sink) {
    auto pipes = make_pipe_pair();
    auto& client = pipes.first;
    auto& server = pipes.second;
    std::vector<std::uint8_t> payload(size);
    for (std::size_t j = 8; j < size; ++j)
        payload[j] = static_cast<std::uint8_t>((j * 31 + 7) & 0xff);
    std::vector<std::uint8_t> frame, recv_s, recv_c;
    auto run = [&](std::uint64_t seq0, std::size_t n, bool accumulate) {
        for (std::size_t i = 0; i < n; ++i) {
            const std::uint64_t seq = seq0 + i;
            set_seq(payload.data(), seq);
            if (!write_frame(client, frame, payload.data(), payload.size()))
                return false;
            if (!read_frame(server, recv_s)) return false;
            if (get_seq(recv_s.data()) != seq) return false;
            if (accumulate) sink += sum_bytes(recv_s.data(), recv_s.size());
            if (!write_frame(server, frame, recv_s.data(), recv_s.size()))
                return false;
            if (!read_frame(client, recv_c)) return false;
            if (get_seq(recv_c.data()) != seq) return false;
            if (accumulate) sink += sum_bytes(recv_c.data(), recv_c.size());
        }
        return true;
    };
    if (!run(0, 1000, false)) return false;
    alloc_reset();
    return run(1000, rounds, true);
}

void report_alloc(const char* name, std::size_t ops, double msgs_per_op,
                  const char* op_name, bool ok) {
    if (!ok) {
        std::printf("%-46s FAILED\n", name);
        g_failed = true;
        return;
    }
    const std::size_t count = alloc_count().load(std::memory_order_relaxed);
    const std::size_t bytes = alloc_bytes().load(std::memory_order_relaxed);
    const double per_op = static_cast<double>(count) / static_cast<double>(ops);
    const double per_msg = msgs_per_op > 0.0 ? per_op / msgs_per_op : 0.0;
    const double bytes_op =
        static_cast<double>(bytes) / static_cast<double>(ops);
    std::printf(
        "%-46s ops=%-8zu allocs=%-8zu %.4f alloc/%s  %.4f alloc/msg  "
        "%.1f bytes/%s\n",
        name, ops, count, per_op, op_name, per_msg, bytes_op, op_name);
    std::printf("CSVALLOC,%s,%zu,%zu,%.4f,%.4f,%.1f\n", name, ops, count,
                per_op, per_msg, bytes_op);
    std::fflush(stdout);
}

}  // namespace

void bench_alloc() {
    std::printf("\n== Steady-state allocations (after warmup) ==\n");
    constexpr std::size_t kRounds = 10000;
    std::uint64_t sink = 0;

    bool ok = parley_fixed_rounds(kRounds, sink);
    report_alloc("alloc parley fixed-M roundtrip", kRounds, 2.0, "roundtrip",
                 ok);

    for (std::size_t size : {8, 256, 4096}) {
        char name[128];
        std::snprintf(name, sizeof(name), "alloc parley string %zuB roundtrip",
                      size);
        ok = parley_str_rounds(size, kRounds, sink);
        report_alloc(name, kRounds, 2.0, "roundtrip", ok);
    }
    for (std::size_t size : {8, 256, 4096}) {
        char name[128];
        std::snprintf(name, sizeof(name),
                      "alloc baseline string %zuB roundtrip", size);
        ok = baseline_rounds(size, kRounds, sink);
        report_alloc(name, kRounds, 2.0, "roundtrip", ok);
    }

    // MP cycle allocations across all three role threads.
    // The counter resets on the client thread after warmup;
    // the other roles are blocked waiting for cycle input
    // at that point.
    auto mp = run_mp_cycles(2000, kRounds, [] { alloc_reset(); });
    report_alloc("alloc parley MP cycle", kRounds, 3.0, "cycle", mp.ok);
    sink += mp.checksum;

    g_sink += sink;
    std::printf("alloc-section checksum=%llu\n",
                static_cast<unsigned long long>(sink));
}

}  // namespace bench

// Counting replacements for the global allocation
// functions. Everything in the process (library, standard
// library, benchmark) allocates through these.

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
    void* p = _aligned_malloc(n == 0 ? 1 : n,
                              static_cast<std::size_t>(a));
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
    void* p = _aligned_malloc(n == 0 ? 1 : n,
                              static_cast<std::size_t>(a));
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
void operator delete(void* p, std::align_val_t) noexcept { _aligned_free(p); }
void operator delete(void* p, std::size_t, std::align_val_t) noexcept {
    _aligned_free(p);
}
void operator delete[](void* p, std::align_val_t) noexcept { _aligned_free(p); }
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
