// Multiparty benchmarks: 3-role auth/query/log cycle
// over mp_memory_hub. One cycle is select(Query) (one
// branch frame to Server, one to Logger) +
// Client->Server Request + Server->Logger LogEntry +
// Server->Client Response: 3 payload messages, 5
// frames.

#include "bench_common.hxx"

namespace bench {
namespace {

using client_start = parley::mp_endpoint<auth_log, Client>;
using server_start = parley::mp_endpoint<auth_log, Server>;
using logger_start = parley::mp_endpoint<auth_log, Logger>;

using client_loop = std::decay_t<decltype(
    std::declval<client_start&&>()
        .send_to(Server{}, Auth{1})
        .value()
        .recv_from(Server{})
        .value()
        .next)>;
using server_loop = std::decay_t<decltype(
    std::declval<server_start&&>()
        .recv_from(Client{})
        .value()
        .next.send_to(Client{}, Welcome{42})
        .value())>;

bool client_cycle(client_loop& cur, std::uint32_t seq, std::uint64_t& sink,
                  bool accumulate) {
    auto sel = std::move(cur).select(Query{});
    if (!sel) return false;
    auto sent = std::move(sel).value().send_to(Server{}, Request{seq});
    if (!sent) return false;
    auto resp_r = std::move(sent).value().recv_from(Server{});
    if (!resp_r) return false;
    auto resp = std::move(resp_r).value();
    if (resp.msg.seq != seq) return false;
    if (accumulate) sink += resp.msg.seq;
    cur = std::move(resp.next);
    return true;
}

bool run_server(server_start ep, std::size_t& served, std::uint64_t& sink) {
    auto auth_r = std::move(ep).recv_from(Client{});
    if (!auth_r) return false;
    auto auth = std::move(auth_r).value();
    if (auth.msg.token != 1) return false;
    auto wel = std::move(auth.next).send_to(Client{}, Welcome{42});
    if (!wel) return false;
    server_loop cur = std::move(wel).value();
    bool quit = false;
    while (!quit) {
        auto m = std::move(cur).match(
            parley::handler<Query>([&](auto&& qep) {
                auto req_r = std::move(qep).recv_from(Client{});
                if (!req_r) return false;
                auto req = std::move(req_r).value();
                if (req.msg.seq != served) return false;
                ++served;
                sink += req.msg.seq;
                auto logged =
                    std::move(req.next).send_to(Logger{}, LogEntry{req.msg.seq});
                if (!logged) return false;
                auto resp = std::move(logged).value().send_to(
                    Client{}, Response{req.msg.seq});
                if (!resp) return false;
                cur = std::move(resp).value();
                return true;
            }),
            parley::handler<Quit>([&](auto&& qep) {
                auto bye_r = std::move(qep).recv_from(Client{});
                if (!bye_r) return false;
                auto bye = std::move(bye_r).value();
                if (bye.msg.queries != served) return false;
                auto logged = std::move(bye.next).send_to(
                    Logger{}, LogEntry{0xffffffffu});
                if (!logged) return false;
                quit = true;
                return true;
            }));
        if (!m || !m.value()) return false;
    }
    return true;
}

bool run_logger(logger_start ep, std::size_t& entries,
                std::uint64_t& sink) {
    logger_start cur = std::move(ep);
    bool quit = false;
    while (!quit) {
        auto entry_r = std::move(cur).recv_from(Server{});
        if (!entry_r) return false;
        auto entry = std::move(entry_r).value();
        if (entry.msg.seq != 0xffffffffu &&
            entry.msg.seq != entries)
            return false;
        ++entries;
        if (entry.msg.seq != 0xffffffffu) sink += entry.msg.seq;
        auto m = std::move(entry.next).match(
            parley::handler<Query>([&](auto&& qep) {
                cur = std::move(qep);
                return true;
            }),
            parley::handler<Quit>([&](auto&&) {
                quit = true;
                return true;
            }));
        if (!m || !m.value()) return false;
    }
    return true;
}

}  // namespace

struct MpThreadedSession::Impl {
    std::optional<client_loop> cur;
    std::thread t_server;
    std::thread t_logger;
    std::size_t served = 0;
    std::size_t entries = 0;
    std::uint64_t server_sink = 0;
    std::uint64_t logger_sink = 0;
    bool server_ok = false;
    bool logger_ok = false;
    bool setup_ok = false;
    bool finished = false;
    bool finish_ok = false;
    std::uint32_t seq = 0;

    Impl() {
        auto session = parley::make_mp_session<auth_log>();
        t_server = std::thread([this, ep = std::move(std::get<1>(session))]() mutable {
            server_ok = run_server(std::move(ep), served, server_sink);
        });
        t_logger = std::thread([this, ep = std::move(std::get<2>(session))]() mutable {
            logger_ok = run_logger(std::move(ep), entries, logger_sink);
        });
        auto ep = std::move(std::get<0>(session));
        auto sent = std::move(ep).send_to(Server{}, Auth{1});
        if (!sent) return;
        auto wel_r = std::move(sent).value().recv_from(Server{});
        if (!wel_r) return;
        auto wel = std::move(wel_r).value();
        if (wel.msg.session != 42) return;
        cur.emplace(std::move(wel.next));
        setup_ok = true;
    }

    ~Impl() { finish(); }

    bool cycle(std::uint64_t& sink, bool accumulate) {
        if (!setup_ok || !cur) return false;
        return client_cycle(*cur, seq++, sink, accumulate);
    }

    bool finish() {
        if (finished) return finish_ok;
        finished = true;
        bool ok = setup_ok;
        if (ok && cur) {
            auto sel = std::move(*cur).select(Quit{});
            ok = sel.has_value();
            if (ok) {
                auto bye = std::move(sel).value().send_to(Server{}, Bye{seq});
                ok = bye.has_value();
            }
            cur.reset();
        } else {
            cur.reset();
        }
        if (t_server.joinable()) t_server.join();
        if (t_logger.joinable()) t_logger.join();
        finish_ok = ok && server_ok && logger_ok && served == seq &&
                    entries == static_cast<std::size_t>(seq) + 1;
        return finish_ok;
    }
};

MpThreadedSession::MpThreadedSession() : impl_(std::make_unique<Impl>()) {}
MpThreadedSession::~MpThreadedSession() = default;

bool MpThreadedSession::warmup(std::size_t cycles) {
    std::uint64_t sink = 0;
    for (std::size_t i = 0; i < cycles; ++i)
        if (!impl_->cycle(sink, false)) return false;
    return true;
}

bool MpThreadedSession::cycle(std::uint64_t& sink, bool accumulate) {
    return impl_->cycle(sink, accumulate);
}

bool MpThreadedSession::finish() { return impl_->finish(); }

std::uint64_t MpThreadedSession::peer_sink() const {
    return impl_->server_sink + impl_->logger_sink;
}

struct MpLockstepSession::Impl {
    std::optional<client_loop> c_cur;
    std::optional<server_loop> s_cur;
    std::optional<logger_start> l_cur;
    bool setup_ok = false;
    bool finished = false;
    bool finish_ok = false;
    std::uint32_t seq = 0;
    std::size_t served = 0;
    std::size_t entries = 0;

    Impl() {
        auto session = parley::make_mp_session<auth_log>(parley::nonblocking);
        auto client = std::move(std::get<0>(session));
        auto server = std::move(std::get<1>(session));
        auto logger = std::move(std::get<2>(session));

        auto c_sent = std::move(client).send_to(Server{}, Auth{1});
        if (!c_sent) return;
        auto s_auth_r = std::move(server).recv_from(Client{});
        if (!s_auth_r) return;
        auto s_auth = std::move(s_auth_r).value();
        if (s_auth.msg.token != 1) return;
        auto s_wel = std::move(s_auth.next).send_to(Client{}, Welcome{42});
        if (!s_wel) return;
        s_cur.emplace(std::move(s_wel).value());
        auto c_wel_r = std::move(c_sent).value().recv_from(Server{});
        if (!c_wel_r) return;
        auto c_wel = std::move(c_wel_r).value();
        if (c_wel.msg.session != 42) return;
        c_cur.emplace(std::move(c_wel.next));
        l_cur.emplace(std::move(logger));
        setup_ok = true;
    }

    bool cycle(std::uint64_t& sink, bool accumulate) {
        if (!setup_ok || !c_cur || !s_cur || !l_cur) return false;
        const std::uint32_t s = seq;
        auto sel = std::move(*c_cur).select(Query{});
        if (!sel) return false;
        auto sent = std::move(sel).value().send_to(Server{}, Request{s});
        if (!sent) return false;
        bool server_ok = false;
        auto m = std::move(*s_cur).match(
            parley::handler<Query>([&](auto&& qep) {
                auto req_r = std::move(qep).recv_from(Client{});
                if (!req_r) return false;
                auto req = std::move(req_r).value();
                if (req.msg.seq != s) return false;
                ++served;
                if (accumulate) sink += req.msg.seq;
                auto logged =
                    std::move(req.next).send_to(Logger{}, LogEntry{s});
                if (!logged) return false;
                auto resp = std::move(logged).value().send_to(
                    Client{}, Response{s});
                if (!resp) return false;
                s_cur.emplace(std::move(resp).value());
                server_ok = true;
                return true;
            }),
            parley::handler<Quit>([](auto&&) { return false; }));
        if (!m || !m.value() || !server_ok) return false;
        auto entry_r = std::move(*l_cur).recv_from(Server{});
        if (!entry_r) return false;
        auto entry = std::move(entry_r).value();
        if (entry.msg.seq != s) return false;
        ++entries;
        if (accumulate) sink += entry.msg.seq;
        bool logger_ok = false;
        auto lm = std::move(entry.next).match(
            parley::handler<Query>([&](auto&& qep) {
                l_cur.emplace(std::move(qep));
                logger_ok = true;
                return true;
            }),
            parley::handler<Quit>([](auto&&) { return false; }));
        if (!lm || !lm.value() || !logger_ok) return false;
        auto resp_r = std::move(sent).value().recv_from(Server{});
        if (!resp_r) return false;
        auto resp = std::move(resp_r).value();
        if (resp.msg.seq != s) return false;
        if (accumulate) sink += resp.msg.seq;
        c_cur.emplace(std::move(resp.next));
        ++seq;
        return true;
    }

    bool finish() {
        if (finished) return finish_ok;
        finished = true;
        if (!setup_ok || !c_cur || !s_cur || !l_cur) return false;
        auto sel = std::move(*c_cur).select(Quit{});
        if (!sel) return false;
        auto bye = std::move(sel).value().send_to(Server{}, Bye{seq});
        if (!bye) return false;
        bool quit_ok = false;
        auto m = std::move(*s_cur).match(
            parley::handler<Query>([](auto&&) { return false; }),
            parley::handler<Quit>([&](auto&& qep) {
                auto bye_r = std::move(qep).recv_from(Client{});
                if (!bye_r) return false;
                auto got = std::move(bye_r).value();
                if (got.msg.queries != seq) return false;
                auto logged = std::move(got.next).send_to(
                    Logger{}, LogEntry{0xffffffffu});
                if (!logged) return false;
                quit_ok = true;
                return true;
            }));
        if (!m || !m.value() || !quit_ok) return false;
        auto entry_r = std::move(*l_cur).recv_from(Server{});
        if (!entry_r) return false;
        auto entry = std::move(entry_r).value();
        ++entries;
        bool logger_quit = false;
        auto lm = std::move(entry.next).match(
            parley::handler<Query>([](auto&&) { return false; }),
            parley::handler<Quit>([&](auto&&) {
                logger_quit = true;
                return true;
            }));
        if (!lm || !lm.value() || !logger_quit) return false;
        finish_ok = served == seq &&
                    entries == static_cast<std::size_t>(seq) + 1;
        return finish_ok;
    }
};

MpLockstepSession::MpLockstepSession() : impl_(std::make_unique<Impl>()) {}
MpLockstepSession::~MpLockstepSession() = default;

bool MpLockstepSession::warmup(std::size_t cycles) {
    std::uint64_t sink = 0;
    for (std::size_t i = 0; i < cycles; ++i)
        if (!impl_->cycle(sink, false)) return false;
    return true;
}

bool MpLockstepSession::cycle(std::uint64_t& sink, bool accumulate) {
    return impl_->cycle(sink, accumulate);
}

bool MpLockstepSession::finish() { return impl_->finish(); }

void verify_mp() {
    {
        MpThreadedSession session;
        require(session.warmup(50), "mp threaded warmup");
        std::uint64_t sink = 0;
        for (int i = 0; i < 200; ++i)
            require(session.cycle(sink, true), "mp threaded cycle");
        require(session.finish(), "mp threaded finish");
    }
    {
        MpLockstepSession session;
        require(session.warmup(50), "mp lockstep warmup");
        std::uint64_t sink = 0;
        for (int i = 0; i < 200; ++i)
            require(session.cycle(sink, true), "mp lockstep cycle");
        require(session.finish(), "mp lockstep finish");
    }
}

}  // namespace bench

namespace {

void BM_MpThreaded(benchmark::State& state) {
    bench::MpThreadedSession session;
    bench::require(session.warmup(200), "mp threaded warmup");
    std::uint64_t sink = 0;
    for (auto _ : state) {
        bench::require(session.cycle(sink, true), "mp threaded cycle");
    }
    benchmark::DoNotOptimize(sink);
    bench::require(session.finish(), "mp threaded finish");
    state.SetItemsProcessed(static_cast<std::int64_t>(state.iterations()) *
                            3);
    state.counters["frames/op"] = 5.0;
}

void BM_MpLockstep(benchmark::State& state) {
    bench::MpLockstepSession session;
    bench::require(session.warmup(500), "mp lockstep warmup");
    std::uint64_t sink = 0;
    for (auto _ : state) {
        bench::require(session.cycle(sink, true), "mp lockstep cycle");
    }
    benchmark::DoNotOptimize(sink);
    bench::require(session.finish(), "mp lockstep finish");
    state.SetItemsProcessed(static_cast<std::int64_t>(state.iterations()) *
                            3);
    state.counters["frames/op"] = 5.0;
}

}  // namespace

BENCHMARK(BM_MpThreaded)->Unit(benchmark::kNanosecond);
BENCHMARK(BM_MpLockstep)->Unit(benchmark::kNanosecond);
