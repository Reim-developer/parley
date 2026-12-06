// Multiparty handshake: native acceptance, skew
// serving, negotiated generations, and hostile hellos.
#include <parley/parley.hxx>

#include <array>
#include <cstdint>
#include <map>
#include <thread>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

namespace {

struct Client {};
struct Server {};
struct Logger {};
struct Query {};
struct Quit {};
struct Ping {};
struct Loop {};

struct Auth {
    std::uint32_t id;
};
struct Welcome {
    std::uint32_t id;
};

enum class ReqKind : std::uint32_t { get = 1, put = 2, del = 3 };
enum class ByeCode : std::uint32_t { done = 7 };

using roles3 = parley::roles<Client, Server, Logger>;

// Generation 1: scalar payloads.
using g1 = parley::global<
    roles3,
    parley::gseq<
        parley::gmsg<Client, Server, Auth>,
        parley::gmsg<Server, Client, Welcome>,
        parley::grec<
            Loop,
            parley::gchoice<
                Client,
                parley::gbranch<Query,
                                parley::gseq<parley::gmsg<Client, Server,
                                                          std::uint32_t>,
                                             parley::gmsg<Server, Logger,
                                                          std::uint8_t>,
                                             parley::gmsg<Server, Client,
                                                          std::uint32_t>,
                                             parley::gvar<Loop>>>,
                parley::gbranch<Quit,
                                parley::gseq<parley::gmsg<Client, Server,
                                                          std::uint32_t>,
                                             parley::gmsg<Server, Logger,
                                                          std::uint8_t>>>>>>>;

// Generation 2: wire-equivalent enum payloads.
using g2 = parley::global<
    roles3,
    parley::gseq<
        parley::gmsg<Client, Server, Auth>,
        parley::gmsg<Server, Client, Welcome>,
        parley::grec<
            Loop,
            parley::gchoice<
                Client,
                parley::gbranch<Query,
                                parley::gseq<parley::gmsg<Client, Server,
                                                          ReqKind>,
                                             parley::gmsg<Server, Logger,
                                                          std::uint8_t>,
                                             parley::gmsg<Server, Client,
                                                          std::uint32_t>,
                                             parley::gvar<Loop>>>,
                parley::gbranch<Quit,
                                parley::gseq<parley::gmsg<Client, Server,
                                                          ByeCode>,
                                             parley::gmsg<Server, Logger,
                                                          std::uint8_t>>>>>>>;

// Generation 3: g1 plus a Ping branch appended to the
// choice (width evolution).
using g3 = parley::global<
    roles3,
    parley::gseq<
        parley::gmsg<Client, Server, Auth>,
        parley::gmsg<Server, Client, Welcome>,
        parley::grec<
            Loop,
            parley::gchoice<
                Client,
                parley::gbranch<Query,
                                parley::gseq<parley::gmsg<Client, Server,
                                                          std::uint32_t>,
                                             parley::gmsg<Server, Logger,
                                                          std::uint8_t>,
                                             parley::gmsg<Server, Client,
                                                          std::uint32_t>,
                                             parley::gvar<Loop>>>,
                parley::gbranch<Quit,
                                parley::gseq<parley::gmsg<Client, Server,
                                                          std::uint32_t>,
                                             parley::gmsg<Server, Logger,
                                                          std::uint8_t>>>,
                parley::gbranch<Ping,
                                parley::gseq<parley::gmsg<Client, Server,
                                                          std::uint32_t>,
                                             parley::gmsg<Server, Logger,
                                                          std::uint8_t>,
                                             parley::gvar<Loop>>>>>>>;

// An unrelated generation: same shape, different
// payloads, no predecessor relation to g1/g2/g3.
using gx = parley::global<
    roles3,
    parley::gseq<
        parley::gmsg<Client, Server, Auth>,
        parley::gmsg<Server, Client, Welcome>,
        parley::grec<
            Loop,
            parley::gchoice<
                Client,
                parley::gbranch<Query,
                                parley::gseq<parley::gmsg<Client, Server,
                                                          std::uint16_t>,
                                             parley::gmsg<Server, Logger,
                                                          std::uint8_t>,
                                             parley::gmsg<Server, Client,
                                                          std::uint32_t>,
                                             parley::gvar<Loop>>>,
                parley::gbranch<Quit,
                                parley::gseq<parley::gmsg<Client, Server,
                                                          std::uint16_t>,
                                             parley::gmsg<Server, Logger,
                                                          std::uint8_t>>>>>>>;

}  // namespace

namespace parley {
template <>
struct codec<Auth> : struct_codec<Auth, &Auth::id> {};
template <>
struct codec<Welcome> : struct_codec<Welcome, &Welcome::id> {};
template <>
struct payload_tag<Auth> : field_tags<std::uint32_t> {};
template <>
struct payload_tag<Welcome> : field_tags<std::uint32_t> {};
template <>
struct label_id<Query> : std::integral_constant<std::uint64_t, 1> {};
template <>
struct label_id<Quit> : std::integral_constant<std::uint64_t, 2> {};
template <>
struct label_id<Ping> : std::integral_constant<std::uint64_t, 3> {};
template <>
struct global_predecessor<g2> {
    using type = g1;
};
template <>
struct global_predecessor<g3> {
    using type = g1;
};
}  // namespace parley

namespace {

// --- session drivers (g1 script) ----------------------------------------

template <class G, class Req, class Bye>
bool drive_client(parley::mp_endpoint<G, Client> ep, Req req, Bye bye) {
    auto sent = std::move(ep).send_to(Server{}, Auth{7});
    if (!sent) return false;
    auto welcome = std::move(sent).value().recv_from(Server{});
    if (!welcome || welcome.value().msg.id != 9) return false;
    auto sel = std::move(welcome).value().next.select(Query{});
    if (!sel) return false;
    auto req_sent = std::move(sel).value().send_to(Server{}, req);
    if (!req_sent) return false;
    auto resp = std::move(req_sent).value().recv_from(Server{});
    if (!resp || resp.value().msg != 42u) return false;
    auto quit = std::move(resp).value().next.select(Quit{});
    if (!quit) return false;
    auto bye_sent = std::move(quit).value().send_to(Server{}, bye);
    return bye_sent.has_value();
}

template <class G>
bool drive_server(parley::mp_endpoint<G, Server> ep) {
    auto auth = std::move(ep).recv_from(Client{});
    if (!auth || auth.value().msg.id != 7) return false;
    auto sent = std::move(auth).value().next.send_to(Client{}, Welcome{9});
    if (!sent) return false;
    auto m = std::move(sent).value().match(
        parley::handler<Query>([](auto&& branch_ep) {
            auto req = std::move(branch_ep).template recv_from<Client>();
            if (!req) return false;
            auto logged = std::move(req).value().next.send_to(
                Logger{}, std::uint8_t{1});
            if (!logged) return false;
            auto resp = std::move(logged).value().send_to(
                Client{}, std::uint32_t{42});
            if (!resp) return false;
            auto m2 = std::move(resp).value().match(
                parley::handler<Query>([](auto&&) { return false; }),
                parley::handler<Quit>([](auto&& quit_ep) {
                    auto bye =
                        std::move(quit_ep).template recv_from<Client>();
                    if (!bye) return false;
                    auto logged2 = std::move(bye).value().next.send_to(
                        Logger{}, std::uint8_t{2});
                    return logged2.has_value();
                }));
            return m2.has_value() && m2.value();
        }),
        parley::handler<Quit>([](auto&&) { return false; }));
    return m.has_value() && m.value();
}

template <class G>
bool drive_logger(parley::mp_endpoint<G, Logger> ep) {
    auto first = std::move(ep).recv_from(Server{});
    if (!first || first.value().msg != std::uint8_t{1}) return false;
    auto m = std::move(first).value().next.match(
        parley::handler<Query>([](auto&& branch_ep) {
            auto second =
                std::move(branch_ep).template recv_from<Server>();
            if (!second || second.value().msg != std::uint8_t{2}) {
                return false;
            }
            auto m2 = std::move(second).value().next.match(
                parley::handler<Query>([](auto&&) { return false; }),
                parley::handler<Quit>([](auto&&) { return true; }));
            return m2.has_value() && m2.value();
        }),
        parley::handler<Quit>([](auto&&) { return false; }));
    return m.has_value() && m.value();
}

// --- g3 drivers (Ping round, then the g1 script) -------------------------

bool drive_client_g3(parley::mp_endpoint<g3, Client> ep) {
    auto sent = std::move(ep).send_to(Server{}, Auth{7});
    if (!sent) return false;
    auto welcome = std::move(sent).value().recv_from(Server{});
    if (!welcome || welcome.value().msg.id != 9) return false;
    auto ping = std::move(welcome).value().next.select(Ping{});
    if (!ping) return false;
    auto ping_sent =
        std::move(ping).value().send_to(Server{}, std::uint32_t{5});
    if (!ping_sent) return false;
    auto sel = std::move(ping_sent).value().select(Query{});
    if (!sel) return false;
    auto req_sent =
        std::move(sel).value().send_to(Server{}, std::uint32_t{2});
    if (!req_sent) return false;
    auto resp = std::move(req_sent).value().recv_from(Server{});
    if (!resp || resp.value().msg != 42u) return false;
    auto quit = std::move(resp).value().next.select(Quit{});
    if (!quit) return false;
    auto bye_sent =
        std::move(quit).value().send_to(Server{}, std::uint32_t{7});
    return bye_sent.has_value();
}

bool drive_server_g3(parley::mp_endpoint<g3, Server> ep) {
    auto auth = std::move(ep).recv_from(Client{});
    if (!auth || auth.value().msg.id != 7) return false;
    auto sent = std::move(auth).value().next.send_to(Client{}, Welcome{9});
    if (!sent) return false;
    auto m = std::move(sent).value().match(
        parley::handler<Query>([](auto&&) { return false; }),
        parley::handler<Quit>([](auto&&) { return false; }),
        parley::handler<Ping>([](auto&& ping_ep) {
            auto ping = std::move(ping_ep).template recv_from<Client>();
            if (!ping || ping.value().msg != 5u) return false;
            auto logged = std::move(ping).value().next.send_to(
                Logger{}, std::uint8_t{3});
            if (!logged) return false;
            auto m2 = std::move(logged).value().match(
                parley::handler<Query>([](auto&& branch_ep) {
                    auto req =
                        std::move(branch_ep).template recv_from<Client>();
                    if (!req) return false;
                    auto logged2 = std::move(req).value().next.send_to(
                        Logger{}, std::uint8_t{1});
                    if (!logged2) return false;
                    auto resp = std::move(logged2).value().send_to(
                        Client{}, std::uint32_t{42});
                    if (!resp) return false;
                    auto m3 = std::move(resp).value().match(
                        parley::handler<Query>(
                            [](auto&&) { return false; }),
                        parley::handler<Quit>([](auto&& quit_ep) {
                            auto bye = std::move(quit_ep)
                                           .template recv_from<Client>();
                            if (!bye) return false;
                            auto logged3 =
                                std::move(bye).value().next.send_to(
                                    Logger{}, std::uint8_t{2});
                            return logged3.has_value();
                        }),
                        parley::handler<Ping>(
                            [](auto&&) { return false; }));
                    return m3.has_value() && m3.value();
                }),
                parley::handler<Quit>([](auto&&) { return false; }),
                parley::handler<Ping>([](auto&&) { return false; }));
            return m2.has_value() && m2.value();
        }));
    return m.has_value() && m.value();
}

bool drive_logger_g3(parley::mp_endpoint<g3, Logger> ep) {
    auto first = std::move(ep).recv_from(Server{});
    if (!first || first.value().msg != std::uint8_t{3}) return false;
    auto m = std::move(first).value().next.match(
        parley::handler<Query>([](auto&&) { return false; }),
        parley::handler<Quit>([](auto&&) { return false; }),
        parley::handler<Ping>([](auto&& ping_ep) {
            auto second =
                std::move(ping_ep).template recv_from<Server>();
            if (!second || second.value().msg != std::uint8_t{1}) {
                return false;
            }
            auto m2 = std::move(second).value().next.match(
                parley::handler<Query>([](auto&& branch_ep) {
                    auto third =
                        std::move(branch_ep).template recv_from<Server>();
                    if (!third || third.value().msg != std::uint8_t{2}) {
                        return false;
                    }
                    auto m3 = std::move(third).value().next.match(
                        parley::handler<Query>(
                            [](auto&&) { return false; }),
                        parley::handler<Quit>(
                            [](auto&&) { return true; }),
                        parley::handler<Ping>(
                            [](auto&&) { return false; }));
                    return m3.has_value() && m3.value();
                }),
                parley::handler<Quit>([](auto&&) { return false; }),
                parley::handler<Ping>([](auto&&) { return false; }));
            return m2.has_value() && m2.value();
        }));
    return m.has_value() && m.value();
}

struct session_result {
    bool client_ok = false;
    bool server_ok = false;
    bool logger_ok = false;
    parley::error client_err = parley::error::ok;
    parley::error server_err = parley::error::ok;
    parley::error logger_err = parley::error::ok;
    parley::negotiated_generation server_gen =
        parley::negotiated_generation::current;
};

}  // namespace

TEST(MpHandshake, SameGenerationSession) {
    parley::mp_memory_hub hub{3};
    session_result r;
    std::thread server_thread([&] {
        auto ep = parley::mp_handshake<g1, Server>(hub.channel(1));
        if (!ep) {
            r.server_err = ep.error();
            return;
        }
        r.server_ok = drive_server<g1>(std::move(ep).value());
    });
    std::thread logger_thread([&] {
        auto ep = parley::mp_handshake<g1, Logger>(hub.channel(2));
        if (!ep) {
            r.logger_err = ep.error();
            return;
        }
        r.logger_ok = drive_logger<g1>(std::move(ep).value());
    });
    auto ep = parley::mp_handshake<g1, Client>(hub.channel(0));
    ASSERT_TRUE(ep.has_value()) << parley::to_string(ep.error());
    r.client_ok =
        drive_client<g1>(std::move(ep).value(), std::uint32_t{2},
                         std::uint32_t{7});
    server_thread.join();
    logger_thread.join();
    EXPECT_TRUE(r.client_ok);
    EXPECT_TRUE(r.server_ok) << parley::to_string(r.server_err);
    EXPECT_TRUE(r.logger_ok) << parley::to_string(r.logger_err);
}

TEST(MpHandshake, NativeSkewSession) {
    // g2 client and logger (predecessor g1) speak
    // natively to a g1 server: wire compatibility keeps
    // every selection index aligned.
    parley::mp_memory_hub hub{3};
    session_result r;
    std::thread server_thread([&] {
        auto ep = parley::mp_handshake<g1, Server>(hub.channel(1));
        if (!ep) {
            r.server_err = ep.error();
            return;
        }
        r.server_ok = drive_server<g1>(std::move(ep).value());
    });
    std::thread logger_thread([&] {
        auto ep = parley::mp_handshake<g2, Logger>(hub.channel(2));
        if (!ep) {
            r.logger_err = ep.error();
            return;
        }
        r.logger_ok = drive_logger<g2>(std::move(ep).value());
    });
    auto ep = parley::mp_handshake<g2, Client>(hub.channel(0));
    ASSERT_TRUE(ep.has_value()) << parley::to_string(ep.error());
    r.client_ok =
        drive_client<g2>(std::move(ep).value(), ReqKind::put,
                         ByeCode::done);
    server_thread.join();
    logger_thread.join();
    EXPECT_TRUE(r.client_ok);
    EXPECT_TRUE(r.server_ok) << parley::to_string(r.server_err);
    EXPECT_TRUE(r.logger_ok) << parley::to_string(r.logger_err);
}

TEST(MpHandshake, ServeAsSession) {
    // A g2-capable client serving as g1 on the wire.
    parley::mp_memory_hub hub{3};
    session_result r;
    std::thread server_thread([&] {
        auto ep = parley::mp_handshake<g1, Server>(hub.channel(1));
        if (!ep) {
            r.server_err = ep.error();
            return;
        }
        r.server_ok = drive_server<g1>(std::move(ep).value());
    });
    std::thread logger_thread([&] {
        auto ep = parley::mp_handshake<g1, Logger>(hub.channel(2));
        if (!ep) {
            r.logger_err = ep.error();
            return;
        }
        r.logger_ok = drive_logger<g1>(std::move(ep).value());
    });
    auto ep = parley::mp_handshake_as<g2, g1, Client>(hub.channel(0));
    ASSERT_TRUE(ep.has_value()) << parley::to_string(ep.error());
    r.client_ok =
        drive_client<g1>(std::move(ep).value(), std::uint32_t{2},
                         std::uint32_t{7});
    server_thread.join();
    logger_thread.join();
    EXPECT_TRUE(r.client_ok);
    EXPECT_TRUE(r.server_ok) << parley::to_string(r.server_err);
    EXPECT_TRUE(r.logger_ok) << parley::to_string(r.logger_err);
}

TEST(MpHandshake, NegotiatedWidthEvolution) {
    // g3 server negotiates with g1 peers: the session
    // runs g1 in full, dispatched on the negotiated
    // generation.
    parley::mp_memory_hub hub{3};
    session_result r;
    std::thread server_thread([&] {
        auto ep = parley::mp_negotiated_handshake<g3, Server>(
            hub.channel(1));
        if (!ep) {
            r.server_err = ep.error();
            return;
        }
        r.server_gen = ep.value().generation();
        r.server_ok = std::move(ep).value().dispatch(
            [](auto&& endpoint) {
                using ep_t = std::decay_t<decltype(endpoint)>;
                if constexpr (std::is_same_v<
                                  typename ep_t::global_protocol, g3>) {
                    return drive_server_g3(std::move(endpoint));
                } else {
                    return drive_server<g1>(std::move(endpoint));
                }
            });
    });
    std::thread logger_thread([&] {
        auto ep = parley::mp_handshake<g1, Logger>(hub.channel(2));
        if (!ep) {
            r.logger_err = ep.error();
            return;
        }
        r.logger_ok = drive_logger<g1>(std::move(ep).value());
    });
    auto ep = parley::mp_handshake<g1, Client>(hub.channel(0));
    ASSERT_TRUE(ep.has_value()) << parley::to_string(ep.error());
    r.client_ok =
        drive_client<g1>(std::move(ep).value(), std::uint32_t{2},
                         std::uint32_t{7});
    server_thread.join();
    logger_thread.join();
    EXPECT_TRUE(r.client_ok);
    EXPECT_TRUE(r.server_ok) << parley::to_string(r.server_err);
    EXPECT_TRUE(r.logger_ok) << parley::to_string(r.logger_err);
    EXPECT_EQ(r.server_gen, parley::negotiated_generation::predecessor);
}

TEST(MpHandshake, NegotiatedCurrentGeneration) {
    // All roles at g3: negotiation settles on current
    // and the Ping branch is usable.
    parley::mp_memory_hub hub{3};
    session_result r;
    std::thread server_thread([&] {
        auto ep = parley::mp_negotiated_handshake<g3, Server>(
            hub.channel(1));
        if (!ep) {
            r.server_err = ep.error();
            return;
        }
        r.server_gen = ep.value().generation();
        r.server_ok = std::move(ep).value().dispatch(
            [](auto&& endpoint) {
                using ep_t = std::decay_t<decltype(endpoint)>;
                if constexpr (std::is_same_v<
                                  typename ep_t::global_protocol, g3>) {
                    return drive_server_g3(std::move(endpoint));
                } else {
                    return drive_server<g1>(std::move(endpoint));
                }
            });
    });
    std::thread logger_thread([&] {
        auto ep = parley::mp_negotiated_handshake<g3, Logger>(
            hub.channel(2));
        if (!ep) {
            r.logger_err = ep.error();
            return;
        }
        r.logger_ok = std::move(ep).value().dispatch(
            [](auto&& endpoint) {
                using ep_t = std::decay_t<decltype(endpoint)>;
                if constexpr (std::is_same_v<
                                  typename ep_t::global_protocol, g3>) {
                    return drive_logger_g3(std::move(endpoint));
                } else {
                    return drive_logger<g1>(std::move(endpoint));
                }
            });
    });
    auto ep = parley::mp_negotiated_handshake<g3, Client>(hub.channel(0));
    ASSERT_TRUE(ep.has_value()) << parley::to_string(ep.error());
    EXPECT_EQ(ep.value().generation(),
              parley::negotiated_generation::current);
    r.client_ok = std::move(ep).value().dispatch([](auto&& endpoint) {
        using ep_t = std::decay_t<decltype(endpoint)>;
        if constexpr (std::is_same_v<typename ep_t::global_protocol,
                                     g3>) {
            return drive_client_g3(std::move(endpoint));
        } else {
            return drive_client<g1>(std::move(endpoint),
                                    std::uint32_t{2}, std::uint32_t{7});
        }
    });
    server_thread.join();
    logger_thread.join();
    EXPECT_TRUE(r.client_ok);
    EXPECT_TRUE(r.server_ok) << parley::to_string(r.server_err);
    EXPECT_TRUE(r.logger_ok) << parley::to_string(r.logger_err);
    EXPECT_EQ(r.server_gen, parley::negotiated_generation::current);
}

TEST(MpHandshake, IncompatibleGenerationRejected) {
    parley::mp_memory_hub hub{3};
    session_result r;
    std::thread server_thread([&] {
        auto ep = parley::mp_handshake<g1, Server>(hub.channel(1));
        if (!ep) r.server_err = ep.error();
    });
    std::thread logger_thread([&] {
        auto ep = parley::mp_handshake<g1, Logger>(hub.channel(2));
        if (!ep) r.logger_err = ep.error();
    });
    auto ep = parley::mp_handshake<gx, Client>(hub.channel(0));
    ASSERT_FALSE(ep.has_value());
    EXPECT_EQ(ep.error(), parley::error::protocol_mismatch);
    server_thread.join();
    logger_thread.join();
    EXPECT_EQ(r.server_err, parley::error::protocol_mismatch);
    // The client fails its Server exchange first and
    // never sends the Logger a hello; the Logger
    // observes the closed channel.
    EXPECT_EQ(r.logger_err, parley::error::peer_closed);
}

// --- hostile hellos -------------------------------------------------------

namespace {

// Serves canned bytes per peer, then reports closed.
struct scripted_channel {
    std::map<std::size_t, std::vector<std::uint8_t>> inbound;
    std::map<std::size_t, std::size_t> pos;
    std::vector<std::uint8_t> sent;

    bool send_to(std::size_t, const std::uint8_t* data, std::size_t size) {
        sent.insert(sent.end(), data, data + size);
        return true;
    }

    parley::recv_outcome recv_from(std::size_t peer, std::uint8_t* data,
                                   std::size_t size) {
        auto it = inbound.find(peer);
        if (it == inbound.end()) return {parley::recv_status::closed, 0};
        std::size_t& p = pos[peer];
        if (p >= it->second.size()) {
            return {parley::recv_status::closed, 0};
        }
        const std::size_t n =
            std::min(size, it->second.size() - p);
        std::copy(it->second.begin() + static_cast<std::ptrdiff_t>(p),
                  it->second.begin() +
                      static_cast<std::ptrdiff_t>(p + n),
                  data);
        p += n;
        return {parley::recv_status::bytes, n};
    }
};

std::array<std::uint8_t, 32> hello_bytes(std::uint64_t global_fp,
                                         std::uint64_t compat_fp,
                                         std::uint16_t role_index,
                                         std::uint64_t local_fp,
                                         std::uint16_t version = 0x8001) {
    std::array<std::uint8_t, 32> out{};
    out[0] = 'P';
    out[1] = 'R';
    out[2] = 'L';
    out[3] = 'Y';
    out[4] = static_cast<std::uint8_t>(version & 0xff);
    out[5] = static_cast<std::uint8_t>((version >> 8) & 0xff);
    auto store64 = [&](std::size_t off, std::uint64_t v) {
        for (int i = 0; i < 8; ++i) {
            out[off + static_cast<std::size_t>(i)] =
                static_cast<std::uint8_t>(v & 0xff);
            v >>= 8;
        }
    };
    store64(6, global_fp);
    store64(14, compat_fp);
    out[22] = static_cast<std::uint8_t>(role_index & 0xff);
    out[23] = static_cast<std::uint8_t>((role_index >> 8) & 0xff);
    store64(24, local_fp);
    return out;
}

std::vector<std::uint8_t> server_hello() {
    const auto h = hello_bytes(
        parley::global_fingerprint_v<g1>, 0, 1,
        parley::local_fingerprint_v<parley::project_t<g1, Server>,
                                    roles3>);
    return {h.begin(), h.end()};
}

std::vector<std::uint8_t> logger_hello() {
    const auto h = hello_bytes(
        parley::global_fingerprint_v<g1>, 0, 2,
        parley::local_fingerprint_v<parley::project_t<g1, Logger>,
                                    roles3>);
    return {h.begin(), h.end()};
}

scripted_channel good_channel() {
    scripted_channel ch;
    ch.inbound[1] = server_hello();
    ch.inbound[2] = logger_hello();
    return ch;
}

}  // namespace

TEST(MpHandshakeHostile, ValidScriptedHelloAccepted) {
    auto ep = parley::mp_handshake<g1, Client>(good_channel());
    ASSERT_TRUE(ep.has_value()) << parley::to_string(ep.error());
    EXPECT_TRUE(ep.value().alive());
}

TEST(MpHandshakeHostile, TruncatedHello) {
    scripted_channel ch = good_channel();
    ch.inbound[1].resize(10);
    auto ep = parley::mp_handshake<g1, Client>(std::move(ch));
    ASSERT_FALSE(ep.has_value());
    EXPECT_EQ(ep.error(), parley::error::truncated_frame);
    EXPECT_EQ(ep.error_info().expected, 32u);
    EXPECT_EQ(ep.error_info().observed, 10u);
}

TEST(MpHandshakeHostile, PeerClosedImmediately) {
    scripted_channel ch;
    auto ep = parley::mp_handshake<g1, Client>(std::move(ch));
    ASSERT_FALSE(ep.has_value());
    EXPECT_EQ(ep.error(), parley::error::peer_closed);
}

TEST(MpHandshakeHostile, BadMagic) {
    scripted_channel ch = good_channel();
    ch.inbound[1][0] = 'X';
    auto ep = parley::mp_handshake<g1, Client>(std::move(ch));
    ASSERT_FALSE(ep.has_value());
    EXPECT_EQ(ep.error(), parley::error::protocol_mismatch);
}

TEST(MpHandshakeHostile, MissingMpMarker) {
    scripted_channel ch = good_channel();
    ch.inbound[1][5] = 0x00;  // version 0x0001: binary hello
    auto ep = parley::mp_handshake<g1, Client>(std::move(ch));
    ASSERT_FALSE(ep.has_value());
    EXPECT_EQ(ep.error(), parley::error::protocol_mismatch);
}

TEST(MpHandshakeHostile, WrongRoleIndex) {
    scripted_channel ch = good_channel();
    ch.inbound[1][22] = 2;  // Logger's index on the Server channel
    auto ep = parley::mp_handshake<g1, Client>(std::move(ch));
    ASSERT_FALSE(ep.has_value());
    EXPECT_EQ(ep.error(), parley::error::protocol_mismatch);
}

TEST(MpHandshakeHostile, WrongLocalFingerprint) {
    scripted_channel ch = good_channel();
    ch.inbound[1][24] ^= 0xff;
    auto ep = parley::mp_handshake<g1, Client>(std::move(ch));
    ASSERT_FALSE(ep.has_value());
    EXPECT_EQ(ep.error(), parley::error::protocol_mismatch);
}

TEST(MpHandshakeHostile, WrongGlobalFingerprint) {
    scripted_channel ch = good_channel();
    ch.inbound[1][6] ^= 0xff;
    auto ep = parley::mp_handshake<g1, Client>(std::move(ch));
    ASSERT_FALSE(ep.has_value());
    EXPECT_EQ(ep.error(), parley::error::protocol_mismatch);
}

TEST(MpHandshakeHostile, BinaryHelloIsTruncated) {
    // A 22-byte binary hello followed by close: the MP
    // side needs 32 bytes.
    scripted_channel ch = good_channel();
    ch.inbound[1].resize(22);
    auto ep = parley::mp_handshake<g1, Client>(std::move(ch));
    ASSERT_FALSE(ep.has_value());
    EXPECT_EQ(ep.error(), parley::error::truncated_frame);
    EXPECT_EQ(ep.error_info().expected, 32u);
    EXPECT_EQ(ep.error_info().observed, 22u);
}
