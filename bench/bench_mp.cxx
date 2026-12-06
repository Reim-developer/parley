// Multiparty benchmark: 3-role auth/query/log cycle over
// mp_memory_hub. One cycle is select(Query) (one branch
// frame to Server, one to Logger) + Client->Server
// Request + Server->Logger LogEntry + Server->Client
// Response: 3 payload messages, 5 frames. Each role runs
// on its own thread; the Client thread times the cycles.

#include "bench_common.hxx"

namespace bench {
namespace {

using client_ep = parley::mp_endpoint<auth_log, Client>;
using server_ep = parley::mp_endpoint<auth_log, Server>;
using logger_ep = parley::mp_endpoint<auth_log, Logger>;

bool run_server(server_ep ep, std::size_t warmup, std::size_t& served,
                std::uint64_t& sink) {
    auto auth_r = std::move(ep).recv_from(Client{});
    if (!auth_r) return false;
    auto auth = std::move(auth_r).value();
    if (auth.msg.token != 1) return false;
    auto wel = std::move(auth.next).send_to(Client{}, Welcome{42});
    if (!wel) return false;
    auto cur = std::move(wel).value();
    bool quit = false;
    while (!quit) {
        auto m = std::move(cur).match(
            parley::handler<Query>([&](auto&& qep) {
                auto req_r = std::move(qep).recv_from(Client{});
                if (!req_r) return false;
                auto req = std::move(req_r).value();
                const std::uint32_t seq = req.msg.seq;
                ++served;
                if (seq >= warmup) sink += seq;
                auto logged =
                    std::move(req.next).send_to(Logger{}, LogEntry{seq});
                if (!logged) return false;
                auto resp = std::move(logged).value().send_to(
                    Client{}, Response{seq});
                if (!resp) return false;
                cur = std::move(resp).value();
                return true;
            }),
            parley::handler<Quit>([&](auto&& qep) {
                auto bye_r = std::move(qep).recv_from(Client{});
                if (!bye_r) return false;
                auto bye = std::move(bye_r).value();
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

bool run_logger(logger_ep ep, std::size_t warmup, std::size_t& entries,
                std::uint64_t& sink) {
    auto cur = std::move(ep);
    bool quit = false;
    while (!quit) {
        auto entry_r = std::move(cur).recv_from(Server{});
        if (!entry_r) return false;
        auto entry = std::move(entry_r).value();
        ++entries;
        if (entry.msg.seq != 0xffffffffu && entry.msg.seq >= warmup)
            sink += entry.msg.seq;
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

// Templated on the endpoint type: the loop-state endpoint
// (Local = the lrec projection) differs from the
// session-start client_ep alias.
template <class Ep>
bool client_cycle(Ep& cur, std::uint32_t seq, std::uint64_t& sink,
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

}  // namespace

// Runs one full session: warmup cycles untimed, then
// `iters` timed cycles. `after_warmup` (if set) runs on
// the client thread between warmup and the timed region.
// The returned ns is the client-side wall time of the
// timed cycles.
RunOutcome run_mp_cycles(std::size_t warmup, std::size_t iters,
                         const std::function<void()>& after_warmup) {
    auto session = parley::make_mp_session<auth_log>();
    std::size_t served = 0, entries = 0;
    std::uint64_t server_sink = 0, logger_sink = 0;
    bool server_ok = false, logger_ok = false;
    std::thread t_server([&] {
        server_ok = run_server(std::move(std::get<1>(session)), warmup,
                               served, server_sink);
    });
    std::thread t_logger([&] {
        logger_ok = run_logger(std::move(std::get<2>(session)), warmup,
                               entries, logger_sink);
    });
    auto ep = std::move(std::get<0>(session));
    bool ok = true;
    auto sent = std::move(ep).send_to(Server{}, Auth{1});
    if (!sent) ok = false;
    std::uint64_t sink = 0;
    double elapsed = 0.0;
    if (ok) {
        auto wel_r = std::move(sent).value().recv_from(Server{});
        if (!wel_r) {
            ok = false;
        } else {
            auto wel = std::move(wel_r).value();
            if (wel.msg.session != 42) ok = false;
            auto cur = std::move(wel.next);
            for (std::size_t i = 0; i < warmup && ok; ++i)
                ok = client_cycle(cur, static_cast<std::uint32_t>(i), sink,
                                  false);
            if (ok && after_warmup) after_warmup();
            const double t0 = now_ns();
            for (std::size_t i = 0; i < iters && ok; ++i)
                ok = client_cycle(cur,
                                  static_cast<std::uint32_t>(warmup + i),
                                  sink, true);
            const double t1 = now_ns();
            elapsed = t1 - t0;
            if (ok) {
                auto sel = std::move(cur).select(Quit{});
                ok = sel.has_value();
                if (ok) {
                    auto bye = std::move(sel).value().send_to(
                        Server{},
                        Bye{static_cast<std::uint32_t>(warmup + iters)});
                    ok = bye.has_value();
                }
            }
        }
    }
    t_server.join();
    t_logger.join();
    ok = ok && server_ok && logger_ok && served == warmup + iters &&
         entries == warmup + iters + 1;
    return {elapsed, sink + server_sink + logger_sink, ok};
}

// Single-thread lockstep variant: all three roles are
// driven on one thread in causal order over non-blocking
// channels, so every receive finds its frame already
// queued. This isolates library + hub cost from thread
// scheduling, mirroring the binary lockstep benchmark.
RunOutcome run_mp_lockstep(std::size_t iters) {
    constexpr std::size_t kWarmup = 5000;
    auto session = parley::make_mp_session<auth_log>(parley::nonblocking);
    auto client = std::move(std::get<0>(session));
    auto server = std::move(std::get<1>(session));
    auto logger = std::move(std::get<2>(session));

    auto c_sent = std::move(client).send_to(Server{}, Auth{1});
    if (!c_sent) return {};
    auto s_auth_r = std::move(server).recv_from(Client{});
    if (!s_auth_r) return {};
    auto s_auth = std::move(s_auth_r).value();
    if (s_auth.msg.token != 1) return {};
    auto s_wel = std::move(s_auth.next).send_to(Client{}, Welcome{42});
    if (!s_wel) return {};
    auto s_cur = std::move(s_wel).value();
    auto c_wel_r = std::move(c_sent).value().recv_from(Server{});
    if (!c_wel_r) return {};
    auto c_wel = std::move(c_wel_r).value();
    if (c_wel.msg.session != 42) return {};
    auto c_cur = std::move(c_wel.next);
    auto l_cur = std::move(logger);

    std::uint64_t sink = 0;
    std::size_t served = 0, entries = 0;
    auto cycle = [&](std::uint32_t seq, bool accumulate) {
        auto sel = std::move(c_cur).select(Query{});
        if (!sel) return false;
        auto sent = std::move(sel).value().send_to(Server{}, Request{seq});
        if (!sent) return false;
        bool server_ok = false;
        auto m = std::move(s_cur).match(
            parley::handler<Query>([&](auto&& qep) {
                auto req_r = std::move(qep).recv_from(Client{});
                if (!req_r) return false;
                auto req = std::move(req_r).value();
                if (req.msg.seq != seq) return false;
                ++served;
                if (accumulate) sink += req.msg.seq;
                auto logged =
                    std::move(req.next).send_to(Logger{}, LogEntry{seq});
                if (!logged) return false;
                auto resp = std::move(logged).value().send_to(
                    Client{}, Response{seq});
                if (!resp) return false;
                s_cur = std::move(resp).value();
                server_ok = true;
                return true;
            }),
            parley::handler<Quit>([](auto&&) { return false; }));
        if (!m || !m.value() || !server_ok) return false;
        auto entry_r = std::move(l_cur).recv_from(Server{});
        if (!entry_r) return false;
        auto entry = std::move(entry_r).value();
        if (entry.msg.seq != seq) return false;
        ++entries;
        if (accumulate) sink += entry.msg.seq;
        bool logger_ok = false;
        auto lm = std::move(entry.next).match(
            parley::handler<Query>([&](auto&& qep) {
                l_cur = std::move(qep);
                logger_ok = true;
                return true;
            }),
            parley::handler<Quit>([](auto&&) { return false; }));
        if (!lm || !lm.value() || !logger_ok) return false;
        auto resp_r = std::move(sent).value().recv_from(Server{});
        if (!resp_r) return false;
        auto resp = std::move(resp_r).value();
        if (resp.msg.seq != seq) return false;
        if (accumulate) sink += resp.msg.seq;
        c_cur = std::move(resp.next);
        return true;
    };

    for (std::size_t i = 0; i < kWarmup; ++i)
        if (!cycle(static_cast<std::uint32_t>(i), false)) return {};
    const double t0 = now_ns();
    for (std::size_t i = 0; i < iters; ++i)
        if (!cycle(static_cast<std::uint32_t>(kWarmup + i), true)) return {};
    const double t1 = now_ns();

    // Quit sequence (untimed): completes the protocol.
    auto sel = std::move(c_cur).select(Quit{});
    if (!sel) return {};
    auto bye = std::move(sel).value().send_to(
        Server{}, Bye{static_cast<std::uint32_t>(kWarmup + iters)});
    if (!bye) return {};
    bool quit_ok = false;
    auto m = std::move(s_cur).match(
        parley::handler<Query>([](auto&&) { return false; }),
        parley::handler<Quit>([&](auto&& qep) {
            auto bye_r = std::move(qep).recv_from(Client{});
            if (!bye_r) return false;
            auto got = std::move(bye_r).value();
            auto logged = std::move(got.next).send_to(
                Logger{}, LogEntry{0xffffffffu});
            if (!logged) return false;
            quit_ok = true;
            return true;
        }));
    if (!m || !m.value() || !quit_ok) return {};
    auto entry_r = std::move(l_cur).recv_from(Server{});
    if (!entry_r) return {};
    auto entry = std::move(entry_r).value();
    ++entries;
    bool logger_quit = false;
    auto lm = std::move(entry.next).match(
        parley::handler<Query>([](auto&&) { return false; }),
        parley::handler<Quit>([&](auto&&) {
            logger_quit = true;
            return true;
        }));
    if (!lm || !lm.value() || !logger_quit) return {};
    if (served != kWarmup + iters || entries != kWarmup + iters + 1)
        return {};
    return {t1 - t0, sink, true};
}

void bench_mp() {
    std::printf("\n== Multiparty 3-role cycle, mp_memory_hub ==\n");
    auto r = run_bench("mp threaded auth/query/log cycle", 50000, 7,
                       [](std::size_t it) {
                           return run_mp_cycles(2000, it, nullptr);
                       });
    print_result(r, 3.0, "cycle");
    g_sink += r.checksum;
    if (r.median_ns > 0.0) {
        std::printf(
            "  frames: %.0f frame/s (5 frames/cycle: 2 select + 3 "
            "payload); payload messages: %.0f msg/s\n",
            5e9 / r.median_ns, 3e9 / r.median_ns);
    }
    auto rl = run_bench("mp lockstep auth/query/log cycle", 200000, 7,
                        [](std::size_t it) { return run_mp_lockstep(it); });
    print_result(rl, 3.0, "cycle");
    g_sink += rl.checksum;
    if (rl.median_ns > 0.0) {
        std::printf(
            "  frames: %.0f frame/s (5 frames/cycle: 2 select + 3 "
            "payload); payload messages: %.0f msg/s\n",
            5e9 / rl.median_ns, 3e9 / rl.median_ns);
    }
}

}  // namespace bench
