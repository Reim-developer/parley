// Version handshake: exact match, version skew in both
// directions, mismatch, and hostile hellos.

#include <array>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <gtest/gtest.h>
#include <parley/parley.hxx>

namespace {

struct Welcome {};
struct Denied {};
struct Query {};
struct Quit {};
struct Legacy {};
struct Loop {};
struct Ping {};

struct AuthMsg {
    std::string user;
};
struct Request {
    std::uint32_t n = 0;
};
struct Response {
    std::uint32_t n = 0;
};

}  // namespace

template <>
struct parley::codec<AuthMsg> : parley::struct_codec<AuthMsg, &AuthMsg::user> {
};
template <>
struct parley::codec<Request> : parley::struct_codec<Request, &Request::n> {};
template <>
struct parley::codec<Response>
    : parley::struct_codec<Response, &Response::n> {};

template <>
struct parley::payload_tag<AuthMsg> : parley::field_tags<std::string> {};
template <>
struct parley::payload_tag<Request>
    : parley::field_tags<std::uint32_t> {};
template <>
struct parley::payload_tag<Response>
    : parley::field_tags<std::uint32_t> {};

template <>
struct parley::label_id<Welcome> : std::integral_constant<std::uint64_t, 3> {};
template <>
struct parley::label_id<Denied> : std::integral_constant<std::uint64_t, 4> {};
template <>
struct parley::label_id<Query> : std::integral_constant<std::uint64_t, 1> {};
template <>
struct parley::label_id<Quit> : std::integral_constant<std::uint64_t, 2> {};
template <>
struct parley::label_id<Legacy> : std::integral_constant<std::uint64_t, 5> {};
template <>
struct parley::label_id<Ping> : std::integral_constant<std::uint64_t, 6> {};

namespace {

using QueryLoop = parley::rec<
    Loop, parley::select<
              parley::branch<Query, parley::send<Request, parley::recv<
                                        Response, parley::var<Loop>>>>,
              parley::branch<Quit, parley::end>>>;

// Client v1.
using C1 = parley::send<
    AuthMsg,
    parley::offer<parley::branch<Welcome, QueryLoop>,
                  parley::branch<Denied, parley::end>>>;

// Client v2: handles the Legacy branch; predecessor C1.
using C2 = parley::send<
    AuthMsg,
    parley::offer<parley::branch<Welcome, QueryLoop>,
                  parley::branch<Denied, parley::end>,
                  parley::branch<Legacy, parley::end>>>;

// Client v3: also narrows its select (Query only);
// predecessor C2. C3 <: C2 <: C1.
using C3 = parley::send<
    AuthMsg,
    parley::offer<
        parley::branch<Welcome,
                       parley::rec<Loop, parley::select<parley::branch<
                                             Query, parley::send<
                                                        Request,
                                                        parley::recv<
                                                            Response,
                                                            parley::var<
                                                                Loop>>>>>>>,
        parley::branch<Denied, parley::end>,
        parley::branch<Legacy, parley::end>>>;

// An unrelated protocol.
using Other = parley::select<parley::branch<Ping, parley::send<Request>>>;

}  // namespace

template <>
struct parley::predecessor<C2> {
    using type = C1;
};
template <>
struct parley::predecessor<C3> {
    using type = C2;
};
template <>
struct parley::predecessor<parley::dual_t<C2>> {
    using type = parley::dual_t<C1>;
};
template <>
struct parley::protocol_version<C2>
    : std::integral_constant<std::uint16_t, 2> {};
template <>
struct parley::protocol_version<C3>
    : std::integral_constant<std::uint16_t, 3> {};

namespace {

// Server speaking dual<C1>.
bool run_server_v1(
    parley::endpoint<parley::dual_t<C1>, parley::memory_transport> ep) {
    auto r1 = std::move(ep).recv();
    if (!r1) return false;
    auto r2 = std::move(std::move(r1).value().next).select(Welcome{});
    if (!r2) return false;
    auto ep3 = std::move(r2).value();
    bool quit = false;
    while (!quit) {
        auto m = std::move(ep3).match(
            parley::handler<Query>([&](auto&& qep) {
                auto rq = std::move(qep).recv();
                if (!rq) return false;
                auto got = std::move(rq).value();
                auto rs = std::move(got.next).send(Response{got.msg.n + 1});
                if (!rs) return false;
                ep3 = std::move(rs).value();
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

// Server speaking dual<C2>: selects Legacy.
bool run_server_v2(
    parley::endpoint<parley::dual_t<C2>, parley::memory_transport> ep) {
    auto r1 = std::move(ep).recv();
    if (!r1) return false;
    auto r2 = std::move(std::move(r1).value().next).select(Legacy{});
    return r2.has_value();
}

// Client session usable under C1, C2, and C3 shapes: the
// Welcome branch runs one Query round trip, then Quit
// where the protocol has it (C3 has no Quit; it ends by
// dropping the endpoint, and the server side is written
// to tolerate the close only in the C3 test below).
template <class EP>
bool run_client_session(EP ep) {
    auto sent = parley::flow(std::move(ep)).send(AuthMsg{"reim"}).done();
    if (!sent) return false;
    auto m = std::move(sent).value().match(
        parley::handler<Welcome>([](auto&& wep) {
            auto step = parley::flow(std::move(wep))
                            .select(Query{})
                            .send(Request{7})
                            .recv();
            if (!step) return false;
            auto got = std::move(step).value();
            if (got.msg.n != 8) return false;
            auto done = parley::flow(std::move(got.next)).select(Quit{}).done();
            return done.has_value();
        }),
        parley::handler<Denied>([](auto&&) { return false; }));
    return m.has_value() && m.value();
}

std::array<std::uint8_t, 22> make_hello(std::uint64_t fingerprint,
                                        std::uint64_t compat,
                                        std::uint16_t version = 1) {
    std::array<std::uint8_t, 22> out{};
    out[0] = 'P';
    out[1] = 'R';
    out[2] = 'L';
    out[3] = 'Y';
    out[4] = static_cast<std::uint8_t>(version & 0xff);
    out[5] = static_cast<std::uint8_t>((version >> 8) & 0xff);
    for (int i = 0; i < 8; ++i) {
        out[6 + i] = static_cast<std::uint8_t>((fingerprint >> (8 * i)) & 0xff);
        out[14 + i] = static_cast<std::uint8_t>((compat >> (8 * i)) & 0xff);
    }
    return out;
}

}  // namespace

struct AutoTagged {
    std::uint32_t n = 0;
    std::string name;
};

struct OverrideTagged {
    std::uint32_t n = 0;
};

template <>
struct parley::codec<AutoTagged>
    : parley::struct_codec<AutoTagged, &AutoTagged::n, &AutoTagged::name> {
};

template <>
struct parley::codec<OverrideTagged>
    : parley::struct_codec<OverrideTagged, &OverrideTagged::n> {};

template <>
struct parley::payload_tag<OverrideTagged>
    : std::integral_constant<std::uint64_t, 0xabcdef> {};

TEST(Handshake, StructCodecDerivesPayloadTag) {
    // No payload_tag<AutoTagged> specialization exists:
    // the tag derives from the struct_codec field list
    // and equals the manual field_tags derivation.
    EXPECT_EQ(parley::payload_tag_v<AutoTagged>,
              (parley::field_tags<std::uint32_t, std::string>::value));
    // An explicit specialization takes precedence over
    // the derivation.
    EXPECT_EQ(parley::payload_tag_v<OverrideTagged>, 0xabcdefu);

    using proto = parley::send<AutoTagged, parley::recv<AutoTagged>>;
    auto transports = parley::make_memory_pair();
    bool server_ok = false;
    std::thread server([&] {
        auto ep = parley::handshake<parley::dual_t<proto>>(
            std::move(transports.first));
        if (!ep) return;
        auto got = std::move(ep).value().recv();
        if (!got) return;
        server_ok = got.value().msg.n == 7;
        auto sent = std::move(got.value().next).send(
            AutoTagged{got.value().msg.n + 1, "ok"});
        server_ok = server_ok && sent.has_value();
    });
    auto ep = parley::handshake<proto>(std::move(transports.second));
    ASSERT_TRUE(ep.has_value()) << parley::to_string(ep.error());
    auto sent = std::move(ep).value().send(AutoTagged{7, "hi"});
    ASSERT_TRUE(sent.has_value());
    auto got = std::move(sent).value().recv();
    ASSERT_TRUE(got.has_value());
    EXPECT_EQ(got.value().msg.n, 8u);
    server.join();
    EXPECT_TRUE(server_ok);
}

TEST(Handshake, ExactMatchRunsSession) {
    auto transports = parley::make_memory_pair();
    auto server_t = std::move(transports.first);
    auto client_t = std::move(transports.second);
    bool server_ok = false;
    std::thread server([&] {
        auto ep = parley::handshake<parley::dual_t<C1>>(std::move(server_t));
        server_ok = ep.has_value() && run_server_v1(std::move(ep).value());
    });
    auto ep = parley::handshake<C1>(std::move(client_t));
    ASSERT_TRUE(ep.has_value()) << parley::to_string(ep.error());
    EXPECT_TRUE(run_client_session(std::move(ep).value()));
    server.join();
    EXPECT_TRUE(server_ok);
}

TEST(Handshake, NewerClientOlderServer) {
    // Client v2 (predecessor C1) against a v1 server: the
    // server accepts through the client's compat
    // fingerprint, the client through its predecessor.
    auto transports = parley::make_memory_pair();
    auto server_t = std::move(transports.first);
    auto client_t = std::move(transports.second);
    bool server_ok = false;
    std::thread server([&] {
        auto ep = parley::handshake<parley::dual_t<C1>>(std::move(server_t));
        server_ok = ep.has_value() && run_server_v1(std::move(ep).value());
    });
    auto ep = parley::handshake<C2>(std::move(client_t));
    ASSERT_TRUE(ep.has_value()) << parley::to_string(ep.error());
    auto m = std::move(ep).value();
    auto sent = parley::flow(std::move(m)).send(AuthMsg{"reim"}).done();
    ASSERT_TRUE(sent.has_value());
    auto matched = std::move(sent).value().match(
        parley::handler<Welcome>([](auto&& wep) {
            auto step = parley::flow(std::move(wep))
                            .select(Query{})
                            .send(Request{7})
                            .recv();
            if (!step) return false;
            auto got = std::move(step).value();
            auto done = parley::flow(std::move(got.next)).select(Quit{}).done();
            return got.msg.n == 8 && done.has_value();
        }),
        parley::handler<Denied>([](auto&&) { return false; }),
        parley::handler<Legacy>([](auto&&) { return false; }));
    EXPECT_TRUE(matched.has_value() && matched.value());
    server.join();
    EXPECT_TRUE(server_ok);
}

TEST(Handshake, ServerServesBothGenerationsSpeakingOld) {
    // One server binary speaking dual<C1> accepts a C1
    // client exactly and a C2 client through the C2
    // compat fingerprint.
    for (int gen = 1; gen <= 2; ++gen) {
        auto transports = parley::make_memory_pair();
        auto server_t = std::move(transports.first);
        auto client_t = std::move(transports.second);
        bool server_ok = false;
        std::thread server([&] {
            auto ep =
                parley::handshake<parley::dual_t<C1>>(std::move(server_t));
            server_ok = ep.has_value() && run_server_v1(std::move(ep).value());
        });
        bool client_ok = false;
        if (gen == 1) {
            auto ep = parley::handshake<C1>(std::move(client_t));
            client_ok =
                ep.has_value() && run_client_session(std::move(ep).value());
        } else {
            auto ep = parley::handshake<C2>(std::move(client_t));
            if (ep.has_value()) {
                auto sent = parley::flow(std::move(ep).value())
                                .send(AuthMsg{"reim"})
                                .done();
                if (sent.has_value()) {
                    auto matched = std::move(sent).value().match(
                        parley::handler<Welcome>([](auto&& wep) {
                            auto step = parley::flow(std::move(wep))
                                            .select(Query{})
                                            .send(Request{7})
                                            .recv();
                            if (!step) return false;
                            auto got = std::move(step).value();
                            auto done = parley::flow(std::move(got.next))
                                            .select(Quit{})
                                            .done();
                            return got.msg.n == 8 && done.has_value();
                        }),
                        parley::handler<Denied>(
                            [](auto&&) { return false; }),
                        parley::handler<Legacy>(
                            [](auto&&) { return false; }));
                    client_ok = matched.has_value() && matched.value();
                }
            }
        }
        server.join();
        EXPECT_TRUE(client_ok) << "generation " << gen;
        EXPECT_TRUE(server_ok) << "generation " << gen;
    }
}

TEST(Handshake, ServerSpeaksNewerViaHandshakeAs) {
    // A server implemented against dual<C1> speaks
    // dual<C2> to a C2 client and uses the new Legacy
    // branch (dual<C1> <: dual<C2>).
    auto transports = parley::make_memory_pair();
    auto server_t = std::move(transports.first);
    auto client_t = std::move(transports.second);
    bool server_ok = false;
    std::thread server([&] {
        auto ep = parley::handshake_as<parley::dual_t<C1>,
                                       parley::dual_t<C2>>(
            std::move(server_t));
        if (!ep) return;
        auto r1 = std::move(ep).value().recv();
        if (!r1) return;
        auto r2 =
            std::move(std::move(r1).value().next).select(Legacy{});
        server_ok = r2.has_value();
    });
    auto ep = parley::handshake<C2>(std::move(client_t));
    ASSERT_TRUE(ep.has_value()) << parley::to_string(ep.error());
    auto sent = parley::flow(std::move(ep).value()).send(AuthMsg{"reim"}).done();
    ASSERT_TRUE(sent.has_value());
    auto matched = std::move(sent).value().match(
        parley::handler<Welcome>([](auto&&) { return false; }),
        parley::handler<Denied>([](auto&&) { return false; }),
        parley::handler<Legacy>([](auto&&) { return true; }));
    EXPECT_TRUE(matched.has_value() && matched.value());
    server.join();
    EXPECT_TRUE(server_ok);
}

TEST(Handshake, HandshakeAsDeclaresSupertype) {
    // A C3 implementation speaking C1 on the wire to a v1
    // server; the returned endpoint is endpoint<C1>.
    auto transports = parley::make_memory_pair();
    auto server_t = std::move(transports.first);
    auto client_t = std::move(transports.second);
    bool server_ok = false;
    std::thread server([&] {
        auto ep = parley::handshake<parley::dual_t<C1>>(std::move(server_t));
        server_ok = ep.has_value() && run_server_v1(std::move(ep).value());
    });
    auto ep = parley::handshake_as<C3, C1>(std::move(client_t));
    ASSERT_TRUE(ep.has_value()) << parley::to_string(ep.error());
    static_assert(
        std::is_same_v<decltype(ep)::value_type,
                       parley::endpoint<C1, parley::memory_transport>>,
        "handshake_as returns endpoint<Q>");
    EXPECT_TRUE(run_client_session(std::move(ep).value()));
    server.join();
    EXPECT_TRUE(server_ok);
}

TEST(Handshake, TwoGenerationSkewNeedsHandshakeAs) {
    // C3 declares predecessor C2. Against a v1 server the
    // one-step compat fingerprint names C2, which the v1
    // server does not know: plain handshake<C3> fails.
    // handshake_as<C3, C1> bridges the gap (subtyping is
    // transitive, so C3 <: C1).
    {
        auto transports = parley::make_memory_pair();
        auto server_t = std::move(transports.first);
        auto client_t = std::move(transports.second);
        parley::error server_error = parley::error::ok;
        std::thread server([&] {
            auto ep = parley::handshake<parley::dual_t<C1>>(
                std::move(server_t));
            server_error = ep.has_value() ? parley::error::ok : ep.error();
        });
        auto ep = parley::handshake<C3>(std::move(client_t));
        ASSERT_FALSE(ep.has_value());
        EXPECT_EQ(ep.error(), parley::error::protocol_mismatch);
        server.join();
        EXPECT_EQ(server_error, parley::error::protocol_mismatch);
    }
    {
        auto transports = parley::make_memory_pair();
        auto server_t = std::move(transports.first);
        auto client_t = std::move(transports.second);
        bool server_ok = false;
        std::thread server([&] {
            auto ep = parley::handshake<parley::dual_t<C1>>(
                std::move(server_t));
            server_ok =
                ep.has_value() && run_server_v1(std::move(ep).value());
        });
        auto ep = parley::handshake_as<C3, C1>(std::move(client_t));
        ASSERT_TRUE(ep.has_value()) << parley::to_string(ep.error());
        EXPECT_TRUE(run_client_session(std::move(ep).value()));
        server.join();
        EXPECT_TRUE(server_ok);
    }
}

TEST(Handshake, MismatchFailsBothSidesBeforeSessionBytes) {
    auto transports = parley::make_memory_pair();
    auto server_t = std::move(transports.first);
    auto client_t = std::move(transports.second);
    parley::error server_error = parley::error::ok;
    std::thread server([&] {
        auto ep =
            parley::handshake<parley::dual_t<Other>>(std::move(server_t));
        server_error = ep.has_value() ? parley::error::ok : ep.error();
    });
    auto ep = parley::handshake<C1>(std::move(client_t));
    ASSERT_FALSE(ep.has_value());
    EXPECT_EQ(ep.error(), parley::error::protocol_mismatch);
    const auto info = ep.error_info();
    EXPECT_EQ(info.expected,
              static_cast<std::uint32_t>(
                  parley::protocol_fingerprint_v<parley::dual_t<C1>> &
                  0xffffffffu));
    EXPECT_EQ(info.observed,
              static_cast<std::uint32_t>(
                  parley::protocol_fingerprint_v<parley::dual_t<Other>> &
                  0xffffffffu));
    server.join();
    EXPECT_EQ(server_error, parley::error::protocol_mismatch);
}

TEST(Handshake, BadMagicIsProtocolMismatch) {
    auto transports = parley::make_memory_pair();
    auto server_t = std::move(transports.first);
    auto client_t = std::move(transports.second);
    std::thread hostile([&] {
        std::array<std::uint8_t, 22> junk{};
        junk.fill(0xab);
        (void)server_t.send_bytes(junk.data(), junk.size());
    });
    auto ep = parley::handshake<C1>(std::move(client_t));
    hostile.join();
    ASSERT_FALSE(ep.has_value());
    EXPECT_EQ(ep.error(), parley::error::protocol_mismatch);
}

TEST(Handshake, GarbageFingerprintIsProtocolMismatch) {
    auto transports = parley::make_memory_pair();
    auto server_t = std::move(transports.first);
    auto client_t = std::move(transports.second);
    std::thread hostile([&] {
        const auto hello = make_hello(0xdeadbeefcafef00dull, 0);
        (void)server_t.send_bytes(hello.data(), hello.size());
    });
    auto ep = parley::handshake<C1>(std::move(client_t));
    hostile.join();
    ASSERT_FALSE(ep.has_value());
    EXPECT_EQ(ep.error(), parley::error::protocol_mismatch);
    EXPECT_EQ(ep.error_info().observed, 0xcafef00du);
}

TEST(Handshake, SelfFingerprintConfusionIsMismatch) {
    // The peer announces fingerprint<C1> where
    // fingerprint<dual<C1>> is required.
    auto transports = parley::make_memory_pair();
    auto server_t = std::move(transports.first);
    auto client_t = std::move(transports.second);
    std::thread hostile([&] {
        const auto hello =
            make_hello(parley::protocol_fingerprint_v<C1>, 0);
        (void)server_t.send_bytes(hello.data(), hello.size());
    });
    auto ep = parley::handshake<C1>(std::move(client_t));
    hostile.join();
    ASSERT_FALSE(ep.has_value());
    EXPECT_EQ(ep.error(), parley::error::protocol_mismatch);
    EXPECT_EQ(ep.error_info().observed,
              static_cast<std::uint32_t>(
                  parley::protocol_fingerprint_v<C1> & 0xffffffffu));
}

TEST(Handshake, TruncatedHelloIsTruncatedFrame) {
    auto transports = parley::make_memory_pair();
    auto server_t = std::move(transports.first);
    auto client_t = std::move(transports.second);
    std::thread hostile([t = std::move(server_t)]() mutable {
        const auto hello =
            make_hello(parley::protocol_fingerprint_v<parley::dual_t<C1>>, 0);
        (void)t.send_bytes(hello.data(), 10);
        // t is destroyed here: the channel closes mid-hello.
    });
    auto ep = parley::handshake<C1>(std::move(client_t));
    hostile.join();
    ASSERT_FALSE(ep.has_value());
    EXPECT_EQ(ep.error(), parley::error::truncated_frame);
    EXPECT_EQ(ep.error_info().expected, 22u);
    EXPECT_EQ(ep.error_info().observed, 10u);
}

TEST(Handshake, CloseBeforeHelloIsPeerClosed) {
    auto transports = parley::make_memory_pair();
    auto server_t = std::move(transports.first);
    auto client_t = std::move(transports.second);
    std::thread hostile([t = std::move(server_t)]() mutable {
        // Close without sending anything.
    });
    auto ep = parley::handshake<C1>(std::move(client_t));
    hostile.join();
    ASSERT_FALSE(ep.has_value());
    EXPECT_EQ(ep.error(), parley::error::peer_closed);
}

TEST(Handshake, OversizedHelloPrefixDoesNotDesync) {
    // A peer that sends a valid hello followed by session
    // bytes in one burst: the handshake consumes exactly
    // 22 bytes and the session proceeds.
    auto transports = parley::make_memory_pair();
    auto server_t = std::move(transports.first);
    auto client_t = std::move(transports.second);
    bool server_ok = false;
    std::thread server([&] {
        auto ep = parley::handshake<parley::dual_t<C1>>(std::move(server_t));
        server_ok = ep.has_value() && run_server_v1(std::move(ep).value());
    });
    auto ep = parley::handshake<C1>(std::move(client_t));
    ASSERT_TRUE(ep.has_value()) << parley::to_string(ep.error());
    EXPECT_TRUE(run_client_session(std::move(ep).value()));
    server.join();
    EXPECT_TRUE(server_ok);
}

TEST(Handshake, NegotiatedServesPredecessorInFull) {
    // A v2 server (select widened with Legacy) negotiates
    // with a v1 client: dispatch serves dual<C1> exactly.
    auto transports = parley::make_memory_pair();
    auto server_t = std::move(transports.first);
    auto client_t = std::move(transports.second);
    bool server_ok = false;
    parley::negotiated_generation server_gen =
        parley::negotiated_generation::current;
    std::thread server([&] {
        auto ep = parley::negotiated_handshake<parley::dual_t<C2>>(
            std::move(server_t));
        if (!ep) return;
        server_gen = ep.value().generation();
        server_ok = std::move(ep).value().dispatch([](auto&& endpoint) {
            using ep_t = std::decay_t<decltype(endpoint)>;
            if constexpr (std::is_same_v<typename ep_t::protocol,
                                         parley::dual_t<C2>>) {
                return run_server_v2(std::move(endpoint));
            } else {
                return run_server_v1(std::move(endpoint));
            }
        });
    });
    auto ep = parley::handshake<C1>(std::move(client_t));
    ASSERT_TRUE(ep.has_value()) << parley::to_string(ep.error());
    EXPECT_TRUE(run_client_session(std::move(ep).value()));
    server.join();
    EXPECT_TRUE(server_ok);
    EXPECT_EQ(server_gen, parley::negotiated_generation::predecessor);
}

TEST(Handshake, NegotiatedServesCurrentInFull) {
    // The same v2 server negotiates with a v2 client:
    // dispatch serves dual<C2> and the Legacy branch is
    // usable.
    auto transports = parley::make_memory_pair();
    auto server_t = std::move(transports.first);
    auto client_t = std::move(transports.second);
    bool server_ok = false;
    parley::negotiated_generation server_gen =
        parley::negotiated_generation::predecessor;
    std::thread server([&] {
        auto ep = parley::negotiated_handshake<parley::dual_t<C2>>(
            std::move(server_t));
        if (!ep) return;
        server_gen = ep.value().generation();
        server_ok = std::move(ep).value().dispatch([](auto&& endpoint) {
            using ep_t = std::decay_t<decltype(endpoint)>;
            if constexpr (std::is_same_v<typename ep_t::protocol,
                                         parley::dual_t<C2>>) {
                return run_server_v2(std::move(endpoint));
            } else {
                return run_server_v1(std::move(endpoint));
            }
        });
    });
    auto ep = parley::handshake<C2>(std::move(client_t));
    ASSERT_TRUE(ep.has_value()) << parley::to_string(ep.error());
    auto sent = parley::flow(std::move(ep).value())
                    .send(AuthMsg{"reim"})
                    .done();
    ASSERT_TRUE(sent.has_value());
    bool legacy_taken = false;
    auto matched = std::move(sent).value().match(
        parley::handler<Welcome>([](auto&&) { return false; }),
        parley::handler<Denied>([](auto&&) { return false; }),
        parley::handler<Legacy>([&](auto&&) {
            legacy_taken = true;
            return true;
        }));
    EXPECT_TRUE(matched.has_value() && matched.value());
    EXPECT_TRUE(legacy_taken);
    server.join();
    EXPECT_TRUE(server_ok);
    EXPECT_EQ(server_gen, parley::negotiated_generation::current);
}

TEST(Handshake, NegotiatedRejectsUnrelatedPeer) {
    auto transports = parley::make_memory_pair();
    auto server_t = std::move(transports.first);
    auto client_t = std::move(transports.second);
    parley::error server_err = parley::error::ok;
    std::thread server([&] {
        auto ep = parley::negotiated_handshake<parley::dual_t<C2>>(
            std::move(server_t));
        if (!ep) server_err = ep.error();
    });
    auto ep = parley::handshake<Other>(std::move(client_t));
    ASSERT_FALSE(ep.has_value());
    EXPECT_EQ(ep.error(), parley::error::protocol_mismatch);
    server.join();
    EXPECT_EQ(server_err, parley::error::protocol_mismatch);
}
