// Handshake setup cost over the in-memory transports.
//
// Two measurements per handshake kind:
//
// 1. Library-side cost (single thread). The peer hello
//    bytes are captured from a real threaded handshake
//    through a recording transport, then pre-queued on a
//    fresh transport pair. The timed handshake call sends
//    its own hello, reads the pre-queued peer hello
//    (never blocks), validates it, and constructs the
//    endpoint. No scheduling is involved, so this is the
//    synchronous library work for one side. Setup runs
//    under PauseTiming.
//
// 2. Threaded setup (persistent peer threads). The
//    synchronous handshake blocks reading the peer hello,
//    so a peer thread is required. Peers are persistent
//    (no thread-spawn cost): each session hands a fresh
//    transport to the waiting peer. Reported: the
//    main-side handshake duration (peer handoff and
//    completion wait paused) and the full pair wall time.
//    A condition-variable handoff loop measures the
//    scheduling component on its own for scale.

#include "bench_common.hxx"

#include <array>

namespace bench {
namespace {

// --- hello capture -----------------------------------------------------

struct RecTransport {
    parley::memory_transport inner;
    std::shared_ptr<std::vector<std::uint8_t>> log;

    bool send_bytes(const std::uint8_t* data, std::size_t size) {
        log->insert(log->end(), data, data + size);
        return inner.send_bytes(data, size);
    }
    parley::recv_outcome recv_bytes(std::uint8_t* data, std::size_t size) {
        return inner.recv_bytes(data, size);
    }
};

struct RecChannel {
    parley::mp_channel inner;
    std::shared_ptr<std::vector<std::uint8_t>> log;

    bool send_to(std::size_t role, const std::uint8_t* data,
                 std::size_t size) {
        log->insert(log->end(), data, data + size);
        return inner.send_to(role, data, size);
    }
    parley::recv_outcome recv_from(std::size_t role, std::uint8_t* data,
                                   std::size_t size) {
        return inner.recv_from(role, data, size);
    }
};

// The 22-byte hello a dual_t<fixed_proto> peer sends,
// captured from a real handshake.
const std::vector<std::uint8_t>& captured_binary_hello() {
    static const std::vector<std::uint8_t> hello = [] {
        auto pair = parley::make_memory_pair();
        auto log_a = std::make_shared<std::vector<std::uint8_t>>();
        auto log_b = std::make_shared<std::vector<std::uint8_t>>();
        RecTransport ta{std::move(pair.first), log_a};
        RecTransport tb{std::move(pair.second), log_b};
        bool ok_b = false;
        std::thread peer([&] {
            auto r = parley::handshake<parley::dual_t<fixed_proto>>(
                std::move(tb));
            ok_b = r.has_value();
        });
        auto r = parley::handshake<fixed_proto>(std::move(ta));
        peer.join();
        require(r.has_value() && ok_b && log_b->size() == 22,
                "binary hello capture");
        return *log_b;
    }();
    return hello;
}

struct MpHellos {
    std::vector<std::uint8_t> server;  // 32 bytes, role 1
    std::vector<std::uint8_t> logger;  // 32 bytes, role 2
};

// The 32-byte hellos the Server and Logger roles send,
// captured from a real MP handshake. A role's hello is
// identical to every peer (it carries the sender's role
// index and local fingerprint), so the first 32 bytes a
// role sends are its hello.
const MpHellos& captured_mp_hellos() {
    static const MpHellos hellos = [] {
        parley::mp_memory_hub hub(3);
        auto log_c = std::make_shared<std::vector<std::uint8_t>>();
        auto log_s = std::make_shared<std::vector<std::uint8_t>>();
        auto log_l = std::make_shared<std::vector<std::uint8_t>>();
        bool ok_s = false, ok_l = false;
        std::thread t_s([&] {
            auto r = parley::mp_handshake<auth_log, Server>(
                RecChannel{hub.channel(1), log_s});
            ok_s = r.has_value();
        });
        std::thread t_l([&] {
            auto r = parley::mp_handshake<auth_log, Logger>(
                RecChannel{hub.channel(2), log_l});
            ok_l = r.has_value();
        });
        auto r = parley::mp_handshake<auth_log, Client>(
            RecChannel{hub.channel(0), log_c});
        t_s.join();
        t_l.join();
        require(r.has_value() && ok_s && ok_l && log_s->size() >= 32 &&
                    log_l->size() >= 32,
                "MP hello capture");
        MpHellos h;
        h.server.assign(log_s->begin(), log_s->begin() + 32);
        h.logger.assign(log_l->begin(), log_l->begin() + 32);
        return h;
    }();
    return hellos;
}

// --- persistent peers ----------------------------------------------------

class BinaryPeer {
public:
    BinaryPeer() : th_([this] { loop(); }) {}
    ~BinaryPeer() {
        {
            std::lock_guard<std::mutex> lock(m_);
            stop_ = true;
        }
        cv_.notify_all();
        th_.join();
    }

    void post(parley::memory_transport t) {
        {
            std::lock_guard<std::mutex> lock(m_);
            slot_ = std::move(t);
            has_job_ = true;
            done_ = false;
        }
        cv_.notify_all();
    }

    bool wait_done() {
        std::unique_lock<std::mutex> lock(m_);
        cv_.wait(lock, [&] { return done_; });
        return ok_;
    }

private:
    void loop() {
        for (;;) {
            parley::memory_transport t;
            {
                std::unique_lock<std::mutex> lock(m_);
                cv_.wait(lock, [&] { return has_job_ || stop_; });
                if (stop_) return;
                t = std::move(*slot_);
                slot_.reset();
                has_job_ = false;
            }
            auto r = parley::handshake<parley::dual_t<fixed_proto>>(
                std::move(t));
            {
                std::lock_guard<std::mutex> lock(m_);
                ok_ = r.has_value();
                done_ = true;
            }
            cv_.notify_all();
        }
    }

    std::mutex m_;
    std::condition_variable cv_;
    std::optional<parley::memory_transport> slot_;
    bool has_job_ = false;
    bool done_ = false;
    bool ok_ = false;
    bool stop_ = false;
    std::thread th_;
};

class MpPeer {
public:
    explicit MpPeer(std::function<bool(parley::mp_channel)> fn)
        : fn_(std::move(fn)), th_([this] { loop(); }) {}
    ~MpPeer() {
        {
            std::lock_guard<std::mutex> lock(m_);
            stop_ = true;
        }
        cv_.notify_all();
        th_.join();
    }

    void post(parley::mp_channel ch) {
        {
            std::lock_guard<std::mutex> lock(m_);
            slot_ = std::move(ch);
            has_job_ = true;
            done_ = false;
        }
        cv_.notify_all();
    }

    bool wait_done() {
        std::unique_lock<std::mutex> lock(m_);
        cv_.wait(lock, [&] { return done_; });
        return ok_;
    }

private:
    void loop() {
        for (;;) {
            parley::mp_channel ch;
            {
                std::unique_lock<std::mutex> lock(m_);
                cv_.wait(lock, [&] { return has_job_ || stop_; });
                if (stop_) return;
                ch = std::move(*slot_);
                slot_.reset();
                has_job_ = false;
            }
            const bool ok = fn_(std::move(ch));
            {
                std::lock_guard<std::mutex> lock(m_);
                ok_ = ok;
                done_ = true;
            }
            cv_.notify_all();
        }
    }

    std::function<bool(parley::mp_channel)> fn_;
    std::mutex m_;
    std::condition_variable cv_;
    std::optional<parley::mp_channel> slot_;
    bool has_job_ = false;
    bool done_ = false;
    bool ok_ = false;
    bool stop_ = false;
    std::thread th_;
};

class HandoffPeer {
public:
    HandoffPeer() : th_([this] { loop(); }) {}
    ~HandoffPeer() {
        {
            std::lock_guard<std::mutex> lock(m_);
            stop_ = true;
        }
        cv_.notify_all();
        th_.join();
    }

    void post() {
        {
            std::lock_guard<std::mutex> lock(m_);
            has_job_ = true;
            done_ = false;
        }
        cv_.notify_all();
    }

    void wait_done() {
        std::unique_lock<std::mutex> lock(m_);
        cv_.wait(lock, [&] { return done_; });
    }

private:
    void loop() {
        for (;;) {
            {
                std::unique_lock<std::mutex> lock(m_);
                cv_.wait(lock, [&] { return has_job_ || stop_; });
                if (stop_) return;
                has_job_ = false;
                done_ = true;
            }
            cv_.notify_all();
        }
    }

    std::mutex m_;
    std::condition_variable cv_;
    bool has_job_ = false;
    bool done_ = false;
    bool stop_ = false;
    std::thread th_;
};

// --- single-session drivers (verification + warmup) ----------------------

bool binary_library_session() {
    const auto& hello = captured_binary_hello();
    auto transports = parley::make_memory_pair();
    if (!transports.second.send_bytes(hello.data(), hello.size()))
        return false;
    auto r = parley::handshake<fixed_proto>(std::move(transports.first));
    return r.has_value();
}

bool mp_library_session() {
    const auto& hellos = captured_mp_hellos();
    parley::mp_memory_hub hub(3);
    auto sc = hub.channel(1);
    auto lc = hub.channel(2);
    if (!sc.send_to(0, hellos.server.data(), hellos.server.size()))
        return false;
    if (!lc.send_to(0, hellos.logger.data(), hellos.logger.size()))
        return false;
    auto r = parley::mp_handshake<auth_log, Client>(hub.channel(0));
    return r.has_value();
}

bool binary_threaded_session(BinaryPeer& peer) {
    auto transports = parley::make_memory_pair();
    peer.post(std::move(transports.second));
    auto r = parley::handshake<fixed_proto>(std::move(transports.first));
    return r.has_value() && peer.wait_done();
}

bool mp_threaded_session(MpPeer& server, MpPeer& logger) {
    parley::mp_memory_hub hub(3);
    server.post(hub.channel(1));
    logger.post(hub.channel(2));
    auto r = parley::mp_handshake<auth_log, Client>(hub.channel(0));
    return r.has_value() && server.wait_done() && logger.wait_done();
}

MpPeer make_server_peer() {
    return MpPeer([](parley::mp_channel ch) {
        auto r = parley::mp_handshake<auth_log, Server>(std::move(ch));
        return r.has_value();
    });
}

MpPeer make_logger_peer() {
    return MpPeer([](parley::mp_channel ch) {
        auto r = parley::mp_handshake<auth_log, Logger>(std::move(ch));
        return r.has_value();
    });
}

}  // namespace

void verify_handshake() {
    for (int i = 0; i < 10; ++i)
        require(binary_library_session(), "binary library handshake");
    for (int i = 0; i < 10; ++i)
        require(mp_library_session(), "MP library handshake");
    BinaryPeer peer;
    for (int i = 0; i < 5; ++i)
        require(binary_threaded_session(peer), "binary threaded handshake");
    auto server = make_server_peer();
    auto logger = make_logger_peer();
    for (int i = 0; i < 5; ++i)
        require(mp_threaded_session(server, logger),
                "MP threaded handshake");
}

}  // namespace bench

namespace {

// Library-side cases batch 64 handshakes per Google
// Benchmark iteration: setup and teardown run under one
// PauseTiming pair per batch, so per-iteration timer
// stop/start overhead is amortized across the batch
// instead of dominating a sub-microsecond operation.
// The reported time is per batch; ns per handshake is
// the median CPU time divided by the batch size (see
// docs/performance.md).

constexpr std::size_t kHandshakeBatch = 64;

void BM_HandshakeBinaryLibrary(benchmark::State& state) {
    const auto& hello = bench::captured_binary_hello();
    for (int i = 0; i < 100; ++i)
        bench::require(bench::binary_library_session(),
                       "binary library warmup");
    using endpoint_t =
        parley::endpoint<bench::fixed_proto, parley::memory_transport>;
    for (auto _ : state) {
        state.PauseTiming();
        std::array<std::optional<endpoint_t>, kHandshakeBatch> endpoints;
        std::array<std::optional<parley::memory_transport>, kHandshakeBatch>
            peer_ends;
        std::array<std::optional<parley::memory_transport>, kHandshakeBatch>
            main_ends;
        for (std::size_t i = 0; i < kHandshakeBatch; ++i) {
            auto transports = parley::make_memory_pair();
            bench::require(
                transports.second.send_bytes(hello.data(), hello.size()),
                "binary hello pre-queue");
            main_ends[i].emplace(std::move(transports.first));
            peer_ends[i].emplace(std::move(transports.second));
        }
        state.ResumeTiming();
        for (std::size_t i = 0; i < kHandshakeBatch; ++i) {
            auto r = parley::handshake<bench::fixed_proto>(
                std::move(*main_ends[i]));
            if (r) endpoints[i].emplace(std::move(r).value());
        }
        state.PauseTiming();
        for (std::size_t i = 0; i < kHandshakeBatch; ++i)
            bench::require(endpoints[i].has_value(),
                           "binary library handshake");
        state.ResumeTiming();
    }
    state.SetItemsProcessed(static_cast<std::int64_t>(state.iterations()) *
                            static_cast<std::int64_t>(kHandshakeBatch));
    state.counters["batch"] = static_cast<double>(kHandshakeBatch);
}

void BM_HandshakeMpLibrary(benchmark::State& state) {
    const auto& hellos = bench::captured_mp_hellos();
    for (int i = 0; i < 50; ++i)
        bench::require(bench::mp_library_session(), "MP library warmup");
    using endpoint_t =
        parley::mp_endpoint<bench::auth_log, bench::Client>;
    for (auto _ : state) {
        state.PauseTiming();
        std::array<std::optional<endpoint_t>, kHandshakeBatch> endpoints;
        std::array<std::optional<parley::mp_memory_hub>, kHandshakeBatch>
            hubs;
        for (std::size_t i = 0; i < kHandshakeBatch; ++i) {
            hubs[i].emplace(3);
            auto sc = hubs[i]->channel(1);
            auto lc = hubs[i]->channel(2);
            bench::require(
                sc.send_to(0, hellos.server.data(), hellos.server.size()) &&
                    lc.send_to(0, hellos.logger.data(),
                               hellos.logger.size()),
                "MP hello pre-queue");
        }
        state.ResumeTiming();
        for (std::size_t i = 0; i < kHandshakeBatch; ++i) {
            auto r = parley::mp_handshake<bench::auth_log, bench::Client>(
                hubs[i]->channel(0));
            if (r) endpoints[i].emplace(std::move(r).value());
        }
        state.PauseTiming();
        for (std::size_t i = 0; i < kHandshakeBatch; ++i)
            bench::require(endpoints[i].has_value(), "MP library handshake");
        state.ResumeTiming();
    }
    state.SetItemsProcessed(static_cast<std::int64_t>(state.iterations()) *
                            static_cast<std::int64_t>(kHandshakeBatch));
    state.counters["batch"] = static_cast<double>(kHandshakeBatch);
}

void BM_HandshakeBinaryThreadedMain(benchmark::State& state) {
    bench::BinaryPeer peer;
    for (int i = 0; i < 50; ++i)
        bench::require(bench::binary_threaded_session(peer),
                       "binary threaded warmup");
    for (auto _ : state) {
        state.PauseTiming();
        bool ok = false;
        {
            auto transports = parley::make_memory_pair();
            peer.post(std::move(transports.second));
            state.ResumeTiming();
            auto r = parley::handshake<bench::fixed_proto>(
                std::move(transports.first));
            state.PauseTiming();
            ok = r.has_value() && peer.wait_done();
        }  // endpoint/transport teardown runs paused
        bench::require(ok, "binary threaded handshake");
        state.ResumeTiming();
    }
}

void BM_HandshakeBinaryThreadedWall(benchmark::State& state) {
    bench::BinaryPeer peer;
    for (int i = 0; i < 50; ++i)
        bench::require(bench::binary_threaded_session(peer),
                       "binary threaded warmup");
    for (auto _ : state) {
        bench::require(bench::binary_threaded_session(peer),
                       "binary threaded handshake");
    }
}

void BM_HandshakeMpThreadedMain(benchmark::State& state) {
    auto server = bench::make_server_peer();
    auto logger = bench::make_logger_peer();
    for (int i = 0; i < 25; ++i)
        bench::require(bench::mp_threaded_session(server, logger),
                       "MP threaded warmup");
    for (auto _ : state) {
        state.PauseTiming();
        bool ok = false;
        {
            parley::mp_memory_hub hub(3);
            server.post(hub.channel(1));
            logger.post(hub.channel(2));
            state.ResumeTiming();
            auto r = parley::mp_handshake<bench::auth_log, bench::Client>(
                hub.channel(0));
            state.PauseTiming();
            ok = r.has_value() && server.wait_done() && logger.wait_done();
        }  // endpoint/hub teardown runs paused
        bench::require(ok, "MP threaded handshake");
        state.ResumeTiming();
    }
}

void BM_HandshakeMpThreadedWall(benchmark::State& state) {
    auto server = bench::make_server_peer();
    auto logger = bench::make_logger_peer();
    for (int i = 0; i < 25; ++i)
        bench::require(bench::mp_threaded_session(server, logger),
                       "MP threaded warmup");
    for (auto _ : state) {
        bench::require(bench::mp_threaded_session(server, logger),
                       "MP threaded handshake");
    }
}

void BM_Handoff1Peer(benchmark::State& state) {
    bench::HandoffPeer peer;
    for (int i = 0; i < 100; ++i) {
        peer.post();
        peer.wait_done();
    }
    for (auto _ : state) {
        peer.post();
        peer.wait_done();
    }
}

void BM_Handoff2Peers(benchmark::State& state) {
    bench::HandoffPeer p1;
    bench::HandoffPeer p2;
    for (int i = 0; i < 100; ++i) {
        p1.post();
        p2.post();
        p1.wait_done();
        p2.wait_done();
    }
    for (auto _ : state) {
        p1.post();
        p2.post();
        p1.wait_done();
        p2.wait_done();
    }
}

}  // namespace

BENCHMARK(BM_HandshakeBinaryLibrary)->Unit(benchmark::kNanosecond);
BENCHMARK(BM_HandshakeMpLibrary)->Unit(benchmark::kNanosecond);
BENCHMARK(BM_HandshakeBinaryThreadedMain)->Unit(benchmark::kNanosecond);
BENCHMARK(BM_HandshakeBinaryThreadedWall)->Unit(benchmark::kNanosecond);
BENCHMARK(BM_HandshakeMpThreadedMain)->Unit(benchmark::kNanosecond);
BENCHMARK(BM_HandshakeMpThreadedWall)->Unit(benchmark::kNanosecond);
BENCHMARK(BM_Handoff1Peer)->Unit(benchmark::kNanosecond);
BENCHMARK(BM_Handoff2Peers)->Unit(benchmark::kNanosecond);
