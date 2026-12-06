// Binary ping-pong benchmarks: parley vs hand-rolled
// length-prefixed framing, over the in-memory pipe
// (single-thread lockstep and two-thread) and over
// loopback TCP. One operation is one round trip
// (client send + server echo + client receive = 2
// payload messages).

#include "bench_common.hxx"

namespace bench {
namespace {

constexpr int kRuns = 7;
constexpr std::size_t kSizes[] = {8, 256, 4096};

using str_a = parley::endpoint<str_proto, parley::memory_transport>;
using str_b =
    parley::endpoint<parley::dual_t<str_proto>, parley::memory_transport>;

// One lockstep round: a sends, b receives and echoes,
// a receives. Both endpoints live on this thread; the
// in-memory queues always hold the bytes before the
// matching receive, so nothing blocks.
bool parley_lockstep_rounds(str_a& a, str_b& b, std::string& payload,
                            std::uint64_t seq0, std::size_t rounds,
                            std::uint64_t& sink, bool accumulate) {
    for (std::size_t i = 0; i < rounds; ++i) {
        const std::uint64_t seq = seq0 + i;
        set_seq(payload, seq);
        auto a1 = std::move(a).send(payload);
        if (!a1) return false;
        auto b1 = std::move(b).recv();
        if (!b1) return false;
        auto got_b = std::move(b1).value();
        if (got_b.msg.size() != payload.size() || get_seq(got_b.msg) != seq)
            return false;
        if (accumulate) sink += sum_bytes(got_b.msg);
        auto b_next = std::move(got_b.next);
        auto b2 = std::move(b_next).send(got_b.msg);
        if (!b2) return false;
        auto a2 = std::move(a1).value().recv();
        if (!a2) return false;
        auto got_a = std::move(a2).value();
        if (got_a.msg.size() != payload.size() || get_seq(got_a.msg) != seq)
            return false;
        if (accumulate) sink += sum_bytes(got_a.msg);
        a = std::move(got_a.next);
        b = std::move(b2).value();
    }
    return true;
}

RunOutcome run_parley_lockstep(std::size_t size, std::size_t iters) {
    constexpr std::size_t kWarmup = 20000;
    auto [a, b] = parley::make_pair<str_proto>();
    std::string payload = make_payload(size);
    std::uint64_t sink = 0;
    if (!parley_lockstep_rounds(a, b, payload, 0, kWarmup, sink, false))
        return {};
    const double t0 = now_ns();
    const bool ok =
        parley_lockstep_rounds(a, b, payload, kWarmup, iters, sink, true);
    const double t1 = now_ns();
    return {t1 - t0, sink, ok};
}

bool baseline_lockstep_rounds(PipeEnd& client, PipeEnd& server,
                              std::vector<std::uint8_t>& payload,
                              std::vector<std::uint8_t>& frame,
                              std::vector<std::uint8_t>& recv_s,
                              std::vector<std::uint8_t>& recv_c,
                              std::uint64_t seq0, std::size_t rounds,
                              std::uint64_t& sink, bool accumulate) {
    for (std::size_t i = 0; i < rounds; ++i) {
        const std::uint64_t seq = seq0 + i;
        set_seq(payload.data(), seq);
        if (!write_frame(client, frame, payload.data(), payload.size()))
            return false;
        if (!read_frame(server, recv_s)) return false;
        if (recv_s.size() != payload.size() || get_seq(recv_s.data()) != seq)
            return false;
        if (accumulate) sink += sum_bytes(recv_s.data(), recv_s.size());
        if (!write_frame(server, frame, recv_s.data(), recv_s.size()))
            return false;
        if (!read_frame(client, recv_c)) return false;
        if (recv_c.size() != payload.size() || get_seq(recv_c.data()) != seq)
            return false;
        if (accumulate) sink += sum_bytes(recv_c.data(), recv_c.size());
    }
    return true;
}

RunOutcome run_baseline_lockstep(std::size_t size, std::size_t iters) {
    constexpr std::size_t kWarmup = 20000;
    auto [client, server] = make_pipe_pair();
    std::vector<std::uint8_t> payload(size);
    for (std::size_t j = 8; j < size; ++j)
        payload[j] = static_cast<std::uint8_t>((j * 31 + 7) & 0xff);
    std::vector<std::uint8_t> frame, recv_s, recv_c;
    std::uint64_t sink = 0;
    if (!baseline_lockstep_rounds(client, server, payload, frame, recv_s,
                                  recv_c, 0, kWarmup, sink, false))
        return {};
    const double t0 = now_ns();
    const bool ok = baseline_lockstep_rounds(client, server, payload, frame,
                                             recv_s, recv_c, kWarmup, iters,
                                             sink, true);
    const double t1 = now_ns();
    return {t1 - t0, sink, ok};
}

// --- two-thread echo servers -------------------------------------------

template <class Ep>
bool parley_echo_server(Ep ep, std::size_t total, std::size_t warmup,
                        std::size_t size, std::uint64_t& sink) {
    for (std::size_t i = 0; i < total; ++i) {
        auto got_r = std::move(ep).recv();
        if (!got_r) return false;
        auto got = std::move(got_r).value();
        if (got.msg.size() != size ||
            get_seq(got.msg) != static_cast<std::uint64_t>(i))
            return false;
        if (i >= warmup) sink += sum_bytes(got.msg);
        auto next = std::move(got.next);
        auto sent = std::move(next).send(got.msg);
        if (!sent) return false;
        ep = std::move(sent).value();
    }
    return true;
}

template <class Ep>
bool parley_client_rounds(Ep& ep, std::string& payload, std::uint64_t seq0,
                          std::size_t rounds, std::uint64_t& sink,
                          bool accumulate) {
    for (std::size_t i = 0; i < rounds; ++i) {
        const std::uint64_t seq = seq0 + i;
        set_seq(payload, seq);
        auto sent = std::move(ep).send(payload);
        if (!sent) return false;
        auto got_r = std::move(sent).value().recv();
        if (!got_r) return false;
        auto got = std::move(got_r).value();
        if (got.msg.size() != payload.size() || get_seq(got.msg) != seq)
            return false;
        if (accumulate) sink += sum_bytes(got.msg);
        ep = std::move(got.next);
    }
    return true;
}

RunOutcome run_parley_threaded(std::size_t size, std::size_t iters) {
    constexpr std::size_t kWarmup = 5000;
    auto pair = parley::make_pair<str_proto>();
    auto& a = pair.first;
    auto& b = pair.second;
    std::uint64_t server_sink = 0;
    bool server_ok = false;
    std::thread server([&] {
        server_ok = parley_echo_server(std::move(b), kWarmup + iters, kWarmup,
                                       size, server_sink);
    });
    std::string payload = make_payload(size);
    std::uint64_t sink = 0;
    bool ok = parley_client_rounds(a, payload, 0, kWarmup, sink, false);
    const double t0 = now_ns();
    ok = ok && parley_client_rounds(a, payload, kWarmup, iters, sink, true);
    const double t1 = now_ns();
    server.join();
    return {t1 - t0, sink + server_sink, ok && server_ok};
}

bool baseline_echo_server(PipeEnd& server, std::size_t total,
                          std::size_t warmup, std::size_t size,
                          std::uint64_t& sink) {
    std::vector<std::uint8_t> frame, recv;
    for (std::size_t i = 0; i < total; ++i) {
        if (!read_frame(server, recv)) return false;
        if (recv.size() != size ||
            get_seq(recv.data()) != static_cast<std::uint64_t>(i))
            return false;
        if (i >= warmup) sink += sum_bytes(recv.data(), recv.size());
        if (!write_frame(server, frame, recv.data(), recv.size())) return false;
    }
    return true;
}

bool baseline_client_rounds(PipeEnd& client,
                            std::vector<std::uint8_t>& payload,
                            std::vector<std::uint8_t>& frame,
                            std::vector<std::uint8_t>& recv,
                            std::uint64_t seq0, std::size_t rounds,
                            std::uint64_t& sink, bool accumulate) {
    for (std::size_t i = 0; i < rounds; ++i) {
        const std::uint64_t seq = seq0 + i;
        set_seq(payload.data(), seq);
        if (!write_frame(client, frame, payload.data(), payload.size()))
            return false;
        if (!read_frame(client, recv)) return false;
        if (recv.size() != payload.size() || get_seq(recv.data()) != seq)
            return false;
        if (accumulate) sink += sum_bytes(recv.data(), recv.size());
    }
    return true;
}

RunOutcome run_baseline_threaded(std::size_t size, std::size_t iters) {
    constexpr std::size_t kWarmup = 5000;
    auto pipes = make_pipe_pair();
    auto& client = pipes.first;
    auto& server = pipes.second;
    std::uint64_t server_sink = 0;
    bool server_ok = false;
    std::thread srv([&] {
        server_ok =
            baseline_echo_server(server, kWarmup + iters, kWarmup, size,
                                 server_sink);
    });
    std::vector<std::uint8_t> payload(size);
    for (std::size_t j = 8; j < size; ++j)
        payload[j] = static_cast<std::uint8_t>((j * 31 + 7) & 0xff);
    std::vector<std::uint8_t> frame, recv;
    std::uint64_t sink = 0;
    bool ok = baseline_client_rounds(client, payload, frame, recv, 0, kWarmup,
                                     sink, false);
    const double t0 = now_ns();
    ok = ok && baseline_client_rounds(client, payload, frame, recv, kWarmup,
                                      iters, sink, true);
    const double t1 = now_ns();
    srv.join();
    return {t1 - t0, sink + server_sink, ok && server_ok};
}

#ifndef _WIN32

// --- TCP -----------------------------------------------------------------

RunOutcome run_parley_tcp(std::size_t size, std::size_t iters) {
    constexpr std::size_t kWarmup = 1000;
    std::uint16_t port = 0;
    const int listen_fd = listen_socket(port);
    if (listen_fd < 0) return {};
    std::uint64_t server_sink = 0;
    bool server_ok = false;
    std::thread server([&] {
        const int conn = ::accept(listen_fd, nullptr, nullptr);
        if (conn < 0) return;
        auto ep = parley::handshake<parley::dual_t<str_proto>>(
            tcp_transport{conn});
        if (!ep) return;
        server_ok = parley_echo_server(std::move(ep).value(),
                                       kWarmup + iters, kWarmup, size,
                                       server_sink);
    });
    const int conn = connect_socket(port);
    if (conn < 0) {
        server.join();
        ::close(listen_fd);
        return {};
    }
    auto ep_r = parley::handshake<str_proto>(tcp_transport{conn});
    if (!ep_r) {
        server.join();
        ::close(listen_fd);
        return {};
    }
    auto ep = std::move(ep_r).value();
    std::string payload = make_payload(size);
    std::uint64_t sink = 0;
    bool ok = parley_client_rounds(ep, payload, 0, kWarmup, sink, false);
    const double t0 = now_ns();
    ok = ok && parley_client_rounds(ep, payload, kWarmup, iters, sink, true);
    const double t1 = now_ns();
    server.join();
    ::close(listen_fd);
    return {t1 - t0, sink + server_sink, ok && server_ok};
}

RunOutcome run_baseline_tcp(std::size_t size, std::size_t iters) {
    constexpr std::size_t kWarmup = 1000;
    std::uint16_t port = 0;
    const int listen_fd = listen_socket(port);
    if (listen_fd < 0) return {};
    std::uint64_t server_sink = 0;
    bool server_ok = false;
    std::thread server([&] {
        const int conn = ::accept(listen_fd, nullptr, nullptr);
        if (conn < 0) return;
        set_tcp_nodelay(conn);
        SocketStream stream{conn};
        std::vector<std::uint8_t> frame, recv;
        bool ok = true;
        for (std::size_t i = 0; i < kWarmup + iters && ok; ++i) {
            ok = read_frame(stream, recv) && recv.size() == size &&
                 get_seq(recv.data()) == static_cast<std::uint64_t>(i);
            if (!ok) break;
            if (i >= kWarmup) server_sink += sum_bytes(recv.data(), recv.size());
            ok = write_frame(stream, frame, recv.data(), recv.size());
        }
        server_ok = ok;
        ::close(conn);
    });
    const int conn = connect_socket(port);
    if (conn < 0) {
        server.join();
        ::close(listen_fd);
        return {};
    }
    SocketStream client{conn};
    std::vector<std::uint8_t> payload(size);
    for (std::size_t j = 8; j < size; ++j)
        payload[j] = static_cast<std::uint8_t>((j * 31 + 7) & 0xff);
    std::vector<std::uint8_t> frame, recv;
    std::uint64_t sink = 0;
    auto rounds = [&](std::uint64_t seq0, std::size_t n, bool accumulate) {
        for (std::size_t i = 0; i < n; ++i) {
            const std::uint64_t seq = seq0 + i;
            set_seq(payload.data(), seq);
            if (!write_frame(client, frame, payload.data(), payload.size()))
                return false;
            if (!read_frame(client, recv)) return false;
            if (recv.size() != payload.size() || get_seq(recv.data()) != seq)
                return false;
            if (accumulate) sink += sum_bytes(recv.data(), recv.size());
        }
        return true;
    };
    bool ok = rounds(0, kWarmup, false);
    const double t0 = now_ns();
    ok = ok && rounds(kWarmup, iters, true);
    const double t1 = now_ns();
    server.join();
    ::close(conn);
    ::close(listen_fd);
    return {t1 - t0, sink + server_sink, ok && server_ok};
}

std::string bench_name(const char* kind, const char* impl, std::size_t size) {
    char buf[128];
    std::snprintf(buf, sizeof(buf), "%s %s %zuB", kind, impl, size);
    return buf;
}

}  // namespace

void print_pair(const BenchResult& rp, const BenchResult& rb,
                std::size_t size) {
    print_result(rp, 2.0, "roundtrip");
    print_result(rb, 2.0, "roundtrip");
    g_sink += rp.checksum + rb.checksum;
    if (rp.checksum != rb.checksum)
        std::printf("WARNING: checksum mismatch parley/baseline at %zuB "
                    "(%llu vs %llu)\n",
                    size, (unsigned long long)rp.checksum,
                    (unsigned long long)rb.checksum);
    if (rb.median_ns > 0.0)
        std::printf("  parley/baseline median ratio: %.3f "
                    "(parley overhead %+.1f ns/roundtrip)\n",
                    rp.median_ns / rb.median_ns,
                    rp.median_ns - rb.median_ns);
}

void bench_memory() {
    std::printf("\n== Binary ping-pong, in-memory ==\n");
    for (std::size_t size : kSizes) {
        const std::string np = bench_name("mem-lockstep", "parley", size);
        const std::string nb = bench_name("mem-lockstep", "baseline", size);
        auto [rp, rb] = run_bench_pair(
            np.c_str(), nb.c_str(), 500000, kRuns,
            [size](std::size_t it) { return run_parley_lockstep(size, it); },
            [size](std::size_t it) { return run_baseline_lockstep(size, it); });
        print_pair(rp, rb, size);
    }
    for (std::size_t size : kSizes) {
        const std::string np = bench_name("mem-threaded", "parley", size);
        const std::string nb = bench_name("mem-threaded", "baseline", size);
        auto [rp, rb] = run_bench_pair(
            np.c_str(), nb.c_str(), 100000, kRuns,
            [size](std::size_t it) { return run_parley_threaded(size, it); },
            [size](std::size_t it) { return run_baseline_threaded(size, it); });
        print_pair(rp, rb, size);
    }
}

#endif  // _WIN32

void bench_tcp() {
#ifdef _WIN32
    std::printf("\n== Binary ping-pong, loopback TCP: skipped (POSIX only) ==\n");
#else
    std::printf("\n== Binary ping-pong, loopback TCP (TCP_NODELAY) ==\n");
    for (std::size_t size : kSizes) {
        const std::string np = bench_name("tcp", "parley", size);
        const std::string nb = bench_name("tcp", "baseline", size);
        auto [rp, rb] = run_bench_pair(
            np.c_str(), nb.c_str(), 20000, kRuns,
            [size](std::size_t it) { return run_parley_tcp(size, it); },
            [size](std::size_t it) { return run_baseline_tcp(size, it); });
        print_pair(rp, rb, size);
    }
#endif  // _WIN32
}

}  // namespace bench
