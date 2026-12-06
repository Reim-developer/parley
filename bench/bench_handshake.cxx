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
//    synchronous library work for one side.
//
// 2. Threaded setup (persistent peer threads). The
//    synchronous handshake blocks reading the peer hello,
//    so a peer thread is required. Peers are persistent
//    (no thread-spawn cost): each session hands a fresh
//    transport to the waiting peer. Reported: the
//    main-side handshake duration and the full pair wall
//    time. A condition-variable handoff loop measures the
//    scheduling component on its own for scale.

#include "bench_common.hxx"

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
        if (!r || !ok_b || log_b->size() != 22) {
            std::fprintf(stderr, "hello capture failed (binary)\n");
            g_failed = true;
            return std::vector<std::uint8_t>{};
        }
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
        if (!r || !ok_s || !ok_l || log_s->size() < 32 ||
            log_l->size() < 32) {
            std::fprintf(stderr, "hello capture failed (MP)\n");
            g_failed = true;
            return MpHellos{};
        }
        MpHellos h;
        h.server.assign(log_s->begin(), log_s->begin() + 32);
        h.logger.assign(log_l->begin(), log_l->begin() + 32);
        return h;
    }();
    return hellos;
}

// --- library-side (pre-queued hello) -----------------------------------

RunOutcome run_binary_handshake_library(std::size_t iters) {
    const auto& hello = captured_binary_hello();
    if (hello.size() != 22) return {};
    auto one = [&] {
        auto transports = parley::make_memory_pair();
        if (!transports.second.send_bytes(hello.data(), hello.size()))
            return -1.0;
        const double t0 = now_ns();
        auto r = parley::handshake<fixed_proto>(
            std::move(transports.first));
        const double t1 = now_ns();
        return r.has_value() ? (t1 - t0) : -1.0;
    };
    for (int i = 0; i < 1000; ++i)
        if (one() < 0.0) return {};
    double total = 0.0;
    for (std::size_t i = 0; i < iters; ++i) {
        const double d = one();
        if (d < 0.0) return {};
        total += d;
    }
    return {total, static_cast<std::uint64_t>(iters), true};
}

RunOutcome run_mp_handshake_library(std::size_t iters) {
    const auto& hellos = captured_mp_hellos();
    if (hellos.server.size() != 32 || hellos.logger.size() != 32) return {};
    auto one = [&] {
        parley::mp_memory_hub hub(3);
        auto sc = hub.channel(1);
        auto lc = hub.channel(2);
        if (!sc.send_to(0, hellos.server.data(), hellos.server.size()))
            return -1.0;
        if (!lc.send_to(0, hellos.logger.data(), hellos.logger.size()))
            return -1.0;
        const double t0 = now_ns();
        auto r = parley::mp_handshake<auth_log, Client>(hub.channel(0));
        const double t1 = now_ns();
        return r.has_value() ? (t1 - t0) : -1.0;
    };
    for (int i = 0; i < 500; ++i)
        if (one() < 0.0) return {};
    double total = 0.0;
    for (std::size_t i = 0; i < iters; ++i) {
        const double d = one();
        if (d < 0.0) return {};
        total += d;
    }
    return {total, static_cast<std::uint64_t>(iters), true};
}

// --- threaded setup (persistent peers) ---------------------------------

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

RunOutcome run_binary_handshake_threaded(std::size_t iters, bool pair_wall) {
    constexpr std::size_t kWarmup = 200;
    BinaryPeer peer;
    auto one_session = [&](double& main_ns, double& wall_ns) {
        auto transports = parley::make_memory_pair();
        const double w0 = now_ns();
        peer.post(std::move(transports.second));
        const double t0 = now_ns();
        auto r = parley::handshake<fixed_proto>(
            std::move(transports.first));
        const double t1 = now_ns();
        const bool pok = peer.wait_done();
        const double w1 = now_ns();
        main_ns = t1 - t0;
        wall_ns = w1 - w0;
        return r.has_value() && pok;
    };
    double m = 0.0, w = 0.0;
    for (std::size_t i = 0; i < kWarmup; ++i)
        if (!one_session(m, w)) return {};
    double total = 0.0;
    for (std::size_t i = 0; i < iters; ++i) {
        if (!one_session(m, w)) return {};
        total += pair_wall ? w : m;
    }
    return {total, static_cast<std::uint64_t>(iters), true};
}

RunOutcome run_mp_handshake_threaded(std::size_t iters, bool pair_wall) {
    constexpr std::size_t kWarmup = 100;
    MpPeer server([](parley::mp_channel ch) {
        auto r = parley::mp_handshake<auth_log, Server>(std::move(ch));
        return r.has_value();
    });
    MpPeer logger([](parley::mp_channel ch) {
        auto r = parley::mp_handshake<auth_log, Logger>(std::move(ch));
        return r.has_value();
    });
    auto one_session = [&](double& main_ns, double& wall_ns) {
        parley::mp_memory_hub hub(3);
        const double w0 = now_ns();
        server.post(hub.channel(1));
        logger.post(hub.channel(2));
        const double t0 = now_ns();
        auto r = parley::mp_handshake<auth_log, Client>(hub.channel(0));
        const double t1 = now_ns();
        const bool sok = server.wait_done();
        const bool lok = logger.wait_done();
        const double w1 = now_ns();
        main_ns = t1 - t0;
        wall_ns = w1 - w0;
        return r.has_value() && sok && lok;
    };
    double m = 0.0, w = 0.0;
    for (std::size_t i = 0; i < kWarmup; ++i)
        if (!one_session(m, w)) return {};
    double total = 0.0;
    for (std::size_t i = 0; i < iters; ++i) {
        if (!one_session(m, w)) return {};
        total += pair_wall ? w : m;
    }
    return {total, static_cast<std::uint64_t>(iters), true};
}

RunOutcome run_handoff(std::size_t iters, int peers) {
    constexpr std::size_t kWarmup = 200;
    std::vector<std::unique_ptr<HandoffPeer>> ps;
    for (int i = 0; i < peers; ++i)
        ps.push_back(std::make_unique<HandoffPeer>());
    auto one = [&] {
        const double t0 = now_ns();
        for (auto& p : ps) p->post();
        for (auto& p : ps) p->wait_done();
        return now_ns() - t0;
    };
    for (std::size_t i = 0; i < kWarmup; ++i) (void)one();
    double total = 0.0;
    for (std::size_t i = 0; i < iters; ++i) total += one();
    return {total, static_cast<std::uint64_t>(iters), true};
}

}  // namespace

void bench_handshake() {
    std::printf("\n== Handshake setup, in-memory ==\n");
    auto lib = run_bench("handshake binary library-side (1 side)", 200000, 9,
                         [](std::size_t it) {
                             return run_binary_handshake_library(it);
                         });
    print_result(lib, 0.0, "session");
    auto hs = run_bench("handshake binary threaded main-side", 5000, 9,
                        [](std::size_t it) {
                            return run_binary_handshake_threaded(it, false);
                        });
    print_result(hs, 0.0, "session");
    auto wall = run_bench("handshake binary threaded pair-wall", 5000, 9,
                          [](std::size_t it) {
                              return run_binary_handshake_threaded(it, true);
                          });
    print_result(wall, 0.0, "session");
    auto wake = run_bench("handoff wakeup baseline (1 peer)", 5000, 9,
                          [](std::size_t it) { return run_handoff(it, 1); });
    print_result(wake, 0.0, "handoff");
    std::printf(
        "  binary: library work %.0f ns/side; threaded main-side "
        "exceeds it by %.0f ns (scheduling + peer work)\n",
        lib.median_ns, hs.median_ns - lib.median_ns);

    auto mplib = run_bench("handshake MP library-side (Client)", 100000, 9,
                           [](std::size_t it) {
                               return run_mp_handshake_library(it);
                           });
    print_result(mplib, 0.0, "session");
    auto mp = run_bench("handshake MP threaded main-side", 2000, 9,
                        [](std::size_t it) {
                            return run_mp_handshake_threaded(it, false);
                        });
    print_result(mp, 0.0, "session");
    auto mpwall = run_bench("handshake MP threaded pair-wall", 2000, 9,
                            [](std::size_t it) {
                                return run_mp_handshake_threaded(it, true);
                            });
    print_result(mpwall, 0.0, "session");
    auto wake2 = run_bench("handoff wakeup baseline (2 peers)", 2000, 9,
                           [](std::size_t it) { return run_handoff(it, 2); });
    print_result(wake2, 0.0, "handoff");
    std::printf(
        "  MP: library work %.0f ns (Client side, 2 peer exchanges); "
        "threaded main-side exceeds it by %.0f ns\n",
        mplib.median_ns, mp.median_ns - mplib.median_ns);
}

}  // namespace bench
