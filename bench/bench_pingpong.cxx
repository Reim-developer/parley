// Binary ping-pong benchmarks: parley vs hand-rolled
// length-prefixed framing, over the in-memory pipe
// (single-thread lockstep and two-thread) and over
// loopback TCP. One operation is one round trip
// (client send + server echo + client receive = 2
// payload messages).

#include "bench_common.hxx"

namespace bench {
namespace {

constexpr std::size_t kSizes[] = {8, 256, 4096};

// --- two-thread echo sessions -------------------------------------------

struct ParleyThreadedSession {
    std::optional<str_a> client;
    std::thread server_thread;
    std::uint64_t server_sink = 0;
    bool server_ok = true;
    std::size_t size;
    std::string payload;
    std::uint64_t seq = 0;

    explicit ParleyThreadedSession(std::size_t sz)
        : size(sz), payload(make_payload(sz)) {
        auto pair = parley::make_pair<str_proto>();
        client.emplace(std::move(pair.first));
        server_thread =
            std::thread([this, ep = std::move(pair.second)]() mutable {
                echo(std::move(ep));
            });
    }

    ~ParleyThreadedSession() { finish(); }

    void echo(str_b ep) {
        std::uint64_t expect = 0;
        for (;;) {
            auto got_r = std::move(ep).recv();
            if (!got_r) return;  // peer closed: clean end
            auto got = std::move(got_r).value();
            if (got.msg.size() != size || get_seq(got.msg) != expect) {
                server_ok = false;
                return;
            }
            ++expect;
            server_sink += sum_bytes(got.msg);
            auto next = std::move(got.next);
            auto sent = std::move(next).send(got.msg);
            if (!sent) {
                server_ok = false;
                return;
            }
            ep = std::move(sent).value();
        }
    }

    bool round(std::uint64_t& sink, bool accumulate) {
        const std::uint64_t s = seq++;
        set_seq(payload, s);
        auto sent = std::move(*client).send(payload);
        if (!sent) return false;
        auto got_r = std::move(sent).value().recv();
        if (!got_r) return false;
        auto got = std::move(got_r).value();
        if (got.msg.size() != payload.size() || get_seq(got.msg) != s)
            return false;
        if (accumulate) sink += sum_bytes(got.msg);
        client.emplace(std::move(got.next));
        return true;
    }

    bool warmup(std::size_t rounds) {
        std::uint64_t sink = 0;
        for (std::size_t i = 0; i < rounds; ++i)
            if (!round(sink, false)) return false;
        return true;
    }

    bool finish() {
        client.reset();
        if (server_thread.joinable()) server_thread.join();
        return server_ok;
    }
};

struct BaselineThreadedSession {
    std::optional<PipeEnd> client;
    std::thread server_thread;
    std::uint64_t server_sink = 0;
    bool server_ok = true;
    std::size_t size;
    std::vector<std::uint8_t> payload;
    std::vector<std::uint8_t> frame, recv;
    std::uint64_t seq = 0;

    explicit BaselineThreadedSession(std::size_t sz)
        : size(sz), payload(sz) {
        auto pair = make_pipe_pair();
        client.emplace(std::move(pair.first));
        for (std::size_t j = 8; j < size; ++j)
            payload[j] = static_cast<std::uint8_t>((j * 31 + 7) & 0xff);
        server_thread =
            std::thread([this, server = std::move(pair.second)]() mutable {
                echo(server);
            });
    }

    ~BaselineThreadedSession() { finish(); }

    void echo(PipeEnd& server) {
        std::vector<std::uint8_t> sframe, srecv;
        std::uint64_t expect = 0;
        for (;;) {
            if (!read_frame(server, srecv)) return;  // closed
            if (srecv.size() != size || get_seq(srecv.data()) != expect) {
                server_ok = false;
                return;
            }
            ++expect;
            server_sink += sum_bytes(srecv.data(), srecv.size());
            if (!write_frame(server, sframe, srecv.data(), srecv.size())) {
                server_ok = false;
                return;
            }
        }
    }

    bool round(std::uint64_t& sink, bool accumulate) {
        const std::uint64_t s = seq++;
        set_seq(payload.data(), s);
        if (!write_frame(*client, frame, payload.data(), payload.size()))
            return false;
        if (!read_frame(*client, recv)) return false;
        if (recv.size() != payload.size() || get_seq(recv.data()) != s)
            return false;
        if (accumulate) sink += sum_bytes(recv.data(), recv.size());
        return true;
    }

    bool warmup(std::size_t rounds) {
        std::uint64_t sink = 0;
        for (std::size_t i = 0; i < rounds; ++i)
            if (!round(sink, false)) return false;
        return true;
    }

    bool finish() {
        client.reset();
        if (server_thread.joinable()) server_thread.join();
        return server_ok;
    }
};

#ifndef _WIN32

// --- TCP sessions ---------------------------------------------------------

using tcp_a = parley::endpoint<str_proto, tcp_transport>;
using tcp_b = parley::endpoint<parley::dual_t<str_proto>, tcp_transport>;

struct ParleyTcpSession {
    std::optional<tcp_a> client;
    std::thread server_thread;
    std::uint64_t server_sink = 0;
    bool server_ok = true;
    bool setup_ok = false;
    int listen_fd = -1;
    std::size_t size;
    std::string payload;
    std::uint64_t seq = 0;

    explicit ParleyTcpSession(std::size_t sz)
        : size(sz), payload(make_payload(sz)) {
        std::uint16_t port = 0;
        listen_fd = listen_socket(port);
        if (listen_fd < 0) return;
        server_thread = std::thread([this] {
            const int conn = ::accept(listen_fd, nullptr, nullptr);
            if (conn < 0) {
                server_ok = false;
                return;
            }
            auto ep = parley::handshake<parley::dual_t<str_proto>>(
                tcp_transport{conn});
            if (!ep) {
                server_ok = false;
                return;
            }
            echo(std::move(ep).value());
        });
        const int conn = connect_socket(port);
        if (conn < 0) return;
        auto ep_r = parley::handshake<str_proto>(tcp_transport{conn});
        if (!ep_r) return;
        client.emplace(std::move(ep_r).value());
        setup_ok = true;
    }

    ~ParleyTcpSession() { finish(); }

    void echo(tcp_b ep) {
        std::uint64_t expect = 0;
        for (;;) {
            auto got_r = std::move(ep).recv();
            if (!got_r) return;  // peer closed: clean end
            auto got = std::move(got_r).value();
            if (got.msg.size() != size || get_seq(got.msg) != expect) {
                server_ok = false;
                return;
            }
            ++expect;
            server_sink += sum_bytes(got.msg);
            auto next = std::move(got.next);
            auto sent = std::move(next).send(got.msg);
            if (!sent) {
                server_ok = false;
                return;
            }
            ep = std::move(sent).value();
        }
    }

    bool round(std::uint64_t& sink, bool accumulate) {
        const std::uint64_t s = seq++;
        set_seq(payload, s);
        auto sent = std::move(*client).send(payload);
        if (!sent) return false;
        auto got_r = std::move(sent).value().recv();
        if (!got_r) return false;
        auto got = std::move(got_r).value();
        if (got.msg.size() != payload.size() || get_seq(got.msg) != s)
            return false;
        if (accumulate) sink += sum_bytes(got.msg);
        client.emplace(std::move(got.next));
        return true;
    }

    bool warmup(std::size_t rounds) {
        std::uint64_t sink = 0;
        for (std::size_t i = 0; i < rounds; ++i)
            if (!round(sink, false)) return false;
        return true;
    }

    bool finish() {
        client.reset();
        if (server_thread.joinable()) server_thread.join();
        if (listen_fd >= 0) {
            ::close(listen_fd);
            listen_fd = -1;
        }
        return setup_ok && server_ok;
    }
};

struct BaselineTcpSession {
    SocketStream client{-1};
    std::thread server_thread;
    std::uint64_t server_sink = 0;
    bool server_ok = true;
    bool setup_ok = false;
    int listen_fd = -1;
    std::size_t size;
    std::vector<std::uint8_t> payload;
    std::vector<std::uint8_t> frame, recv;
    std::uint64_t seq = 0;

    explicit BaselineTcpSession(std::size_t sz) : size(sz), payload(sz) {
        for (std::size_t j = 8; j < size; ++j)
            payload[j] = static_cast<std::uint8_t>((j * 31 + 7) & 0xff);
        std::uint16_t port = 0;
        listen_fd = listen_socket(port);
        if (listen_fd < 0) return;
        server_thread = std::thread([this] {
            const int conn = ::accept(listen_fd, nullptr, nullptr);
            if (conn < 0) {
                server_ok = false;
                return;
            }
            set_tcp_nodelay(conn);
            SocketStream stream{conn};
            std::vector<std::uint8_t> sframe, srecv;
            std::uint64_t expect = 0;
            for (;;) {
                if (!read_frame(stream, srecv)) break;  // closed
                if (srecv.size() != size ||
                    get_seq(srecv.data()) != expect) {
                    server_ok = false;
                    break;
                }
                ++expect;
                server_sink += sum_bytes(srecv.data(), srecv.size());
                if (!write_frame(stream, sframe, srecv.data(),
                                 srecv.size())) {
                    server_ok = false;
                    break;
                }
            }
            ::close(conn);
        });
        const int conn = connect_socket(port);
        if (conn < 0) return;
        client = SocketStream{conn};
        setup_ok = true;
    }

    ~BaselineTcpSession() { finish(); }

    bool round(std::uint64_t& sink, bool accumulate) {
        const std::uint64_t s = seq++;
        set_seq(payload.data(), s);
        if (!write_frame(client, frame, payload.data(), payload.size()))
            return false;
        if (!read_frame(client, recv)) return false;
        if (recv.size() != payload.size() || get_seq(recv.data()) != s)
            return false;
        if (accumulate) sink += sum_bytes(recv.data(), recv.size());
        return true;
    }

    bool warmup(std::size_t rounds) {
        std::uint64_t sink = 0;
        for (std::size_t i = 0; i < rounds; ++i)
            if (!round(sink, false)) return false;
        return true;
    }

    bool finish() {
        if (client.fd >= 0) {
            ::close(client.fd);
            client.fd = -1;
        }
        if (server_thread.joinable()) server_thread.join();
        if (listen_fd >= 0) {
            ::close(listen_fd);
            listen_fd = -1;
        }
        return setup_ok && server_ok;
    }
};

#endif  // _WIN32

void set_throughput(benchmark::State& state, std::size_t size) {
    state.SetItemsProcessed(static_cast<std::int64_t>(state.iterations()) *
                            2);
    state.SetBytesProcessed(static_cast<std::int64_t>(state.iterations()) *
                            2 * static_cast<std::int64_t>(size));
}

}  // namespace

void verify_pingpong() {
    for (std::size_t size : kSizes) {
        {
            ParleyLockstepSession parley(size);
            BaselineLockstepSession baseline(size);
            require(parley.warmup(100) && baseline.warmup(100),
                    "lockstep warmup");
            std::uint64_t sink_p = 0, sink_b = 0;
            for (int i = 0; i < 2000; ++i) {
                require(parley.round(sink_p, true), "parley lockstep");
                require(baseline.round(sink_b, true), "baseline lockstep");
            }
            require(sink_p == sink_b,
                    "lockstep parley/baseline checksum agreement");
        }
        {
            ParleyThreadedSession parley(size);
            BaselineThreadedSession baseline(size);
            require(parley.warmup(100) && baseline.warmup(100),
                    "threaded warmup");
            std::uint64_t sink_p = 0, sink_b = 0;
            for (int i = 0; i < 500; ++i) {
                require(parley.round(sink_p, true), "parley threaded");
                require(baseline.round(sink_b, true), "baseline threaded");
            }
            require(parley.finish() && baseline.finish(),
                    "threaded server verification");
            require(sink_p + parley.server_sink ==
                        sink_b + baseline.server_sink,
                    "threaded parley/baseline checksum agreement");
        }
#ifndef _WIN32
        {
            ParleyTcpSession parley(size);
            BaselineTcpSession baseline(size);
            require(parley.setup_ok && baseline.setup_ok, "tcp setup");
            require(parley.warmup(50) && baseline.warmup(50), "tcp warmup");
            std::uint64_t sink_p = 0, sink_b = 0;
            for (int i = 0; i < 200; ++i) {
                require(parley.round(sink_p, true), "parley tcp");
                require(baseline.round(sink_b, true), "baseline tcp");
            }
            require(parley.finish() && baseline.finish(),
                    "tcp server verification");
            require(sink_p + parley.server_sink ==
                        sink_b + baseline.server_sink,
                    "tcp parley/baseline checksum agreement");
        }
#endif
    }
}

}  // namespace bench

namespace {

void BM_MemLockstepParley(benchmark::State& state) {
    const auto size = static_cast<std::size_t>(state.range(0));
    bench::ParleyLockstepSession session(size);
    bench::require(session.warmup(2000), "parley lockstep warmup");
    std::uint64_t sink = 0;
    for (auto _ : state) {
        bench::require(session.round(sink, true), "parley lockstep round");
    }
    benchmark::DoNotOptimize(sink);
    bench::set_throughput(state, size);
}

void BM_MemLockstepBaseline(benchmark::State& state) {
    const auto size = static_cast<std::size_t>(state.range(0));
    bench::BaselineLockstepSession session(size);
    bench::require(session.warmup(2000), "baseline lockstep warmup");
    std::uint64_t sink = 0;
    for (auto _ : state) {
        bench::require(session.round(sink, true), "baseline lockstep round");
    }
    benchmark::DoNotOptimize(sink);
    bench::set_throughput(state, size);
}

void BM_MemThreadedParley(benchmark::State& state) {
    const auto size = static_cast<std::size_t>(state.range(0));
    bench::ParleyThreadedSession session(size);
    bench::require(session.warmup(500), "parley threaded warmup");
    std::uint64_t sink = 0;
    for (auto _ : state) {
        bench::require(session.round(sink, true), "parley threaded round");
    }
    benchmark::DoNotOptimize(sink);
    bench::require(session.finish(), "parley threaded server");
    bench::set_throughput(state, size);
}

void BM_MemThreadedBaseline(benchmark::State& state) {
    const auto size = static_cast<std::size_t>(state.range(0));
    bench::BaselineThreadedSession session(size);
    bench::require(session.warmup(500), "baseline threaded warmup");
    std::uint64_t sink = 0;
    for (auto _ : state) {
        bench::require(session.round(sink, true), "baseline threaded round");
    }
    benchmark::DoNotOptimize(sink);
    bench::require(session.finish(), "baseline threaded server");
    bench::set_throughput(state, size);
}

#ifndef _WIN32

void BM_TcpParley(benchmark::State& state) {
    const auto size = static_cast<std::size_t>(state.range(0));
    bench::ParleyTcpSession session(size);
    bench::require(session.setup_ok, "parley tcp setup");
    bench::require(session.warmup(200), "parley tcp warmup");
    std::uint64_t sink = 0;
    for (auto _ : state) {
        bench::require(session.round(sink, true), "parley tcp round");
    }
    benchmark::DoNotOptimize(sink);
    bench::require(session.finish(), "parley tcp server");
    bench::set_throughput(state, size);
}

void BM_TcpBaseline(benchmark::State& state) {
    const auto size = static_cast<std::size_t>(state.range(0));
    bench::BaselineTcpSession session(size);
    bench::require(session.setup_ok, "baseline tcp setup");
    bench::require(session.warmup(200), "baseline tcp warmup");
    std::uint64_t sink = 0;
    for (auto _ : state) {
        bench::require(session.round(sink, true), "baseline tcp round");
    }
    benchmark::DoNotOptimize(sink);
    bench::require(session.finish(), "baseline tcp server");
    bench::set_throughput(state, size);
}

#endif  // _WIN32

}  // namespace

BENCHMARK(BM_MemLockstepParley)
    ->Arg(8)
    ->Arg(256)
    ->Arg(4096)
    ->Unit(benchmark::kNanosecond);
BENCHMARK(BM_MemLockstepBaseline)
    ->Arg(8)
    ->Arg(256)
    ->Arg(4096)
    ->Unit(benchmark::kNanosecond);
BENCHMARK(BM_MemThreadedParley)
    ->Arg(8)
    ->Arg(256)
    ->Arg(4096)
    ->Unit(benchmark::kNanosecond);
BENCHMARK(BM_MemThreadedBaseline)
    ->Arg(8)
    ->Arg(256)
    ->Arg(4096)
    ->Unit(benchmark::kNanosecond);
#ifndef _WIN32
BENCHMARK(BM_TcpParley)
    ->Arg(8)
    ->Arg(256)
    ->Arg(4096)
    ->Unit(benchmark::kNanosecond);
BENCHMARK(BM_TcpBaseline)
    ->Arg(8)
    ->Arg(256)
    ->Arg(4096)
    ->Unit(benchmark::kNanosecond);
#endif
