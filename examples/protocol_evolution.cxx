// Protocol evolution with negotiated generations. A v2
// server serves v1 and v2 clients from one binary: the
// negotiated handshake settles the session generation
// (the highest generation both sides can speak) and
// dispatch hands the server the endpoint of that
// generation, spoken in full. v2 widens the server's
// select with a Legacy branch, which native
// mixed-generation serving cannot express; negotiation
// serves it exactly. A mismatched peer is rejected with
// protocol_mismatch before any session byte.

#include <parley/parley.hxx>

#include <cstdio>
#include <cstdint>
#include <string>
#include <thread>

namespace {

struct Welcome {};
struct Denied {};
struct Legacy {};
struct Query {};
struct Quit {};
struct Loop {};

struct Auth {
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
struct parley::codec<Auth> : parley::struct_codec<Auth, &Auth::user> {};
template <>
struct parley::codec<Request> : parley::struct_codec<Request, &Request::n> {};
template <>
struct parley::codec<Response>
    : parley::struct_codec<Response, &Response::n> {};

template <>
struct parley::payload_tag<Auth> : parley::field_tags<std::string> {};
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
struct parley::label_id<Legacy> : std::integral_constant<std::uint64_t, 5> {};
template <>
struct parley::label_id<Query> : std::integral_constant<std::uint64_t, 1> {};
template <>
struct parley::label_id<Quit> : std::integral_constant<std::uint64_t, 2> {};

namespace {

using query_loop = parley::rec<
    Loop, parley::select<
              parley::branch<Query, parley::seq<parley::send<Request>,
                                                parley::recv<Response>,
                                                parley::var<Loop>>>,
              parley::branch<Quit, parley::end>>>;

// Client v1.
using client_v1 = parley::send<
    Auth, parley::offer<parley::branch<Welcome, query_loop>,
                        parley::branch<Denied, parley::end>>>;

// Client v2: additionally handles the Legacy branch.
using client_v2 = parley::send<
    Auth, parley::offer<parley::branch<Welcome, query_loop>,
                        parley::branch<Denied, parley::end>,
                        parley::branch<Legacy, parley::end>>>;

using server_v1 = parley::dual_t<client_v1>;
using server_v2 = parley::dual_t<client_v2>;

}  // namespace

template <>
struct parley::predecessor<client_v2> {
    using type = client_v1;
};
template <>
struct parley::predecessor<server_v2> {
    using type = server_v1;
};
template <>
struct parley::protocol_version<client_v2>
    : std::integral_constant<std::uint16_t, 2> {};
template <>
struct parley::protocol_version<server_v2>
    : std::integral_constant<std::uint16_t, 2> {};

namespace {

using server_v1_ep = parley::endpoint<server_v1, parley::memory_transport>;
using server_v2_ep = parley::endpoint<server_v2, parley::memory_transport>;

// The v1 server behavior: authenticate, answer queries.
bool run_server_v1(server_v1_ep ep) {
    auto auth = parley::flow(std::move(ep)).recv();
    if (!auth) return false;
    auto received = std::move(auth).value();
    std::printf("server: auth from %s\n", received.msg.user.c_str());
    auto welcomed =
        parley::flow(std::move(received.next)).select(Welcome{}).done();
    if (!welcomed) return false;
    auto loop_ep = std::move(welcomed).value();
    bool quit = false;
    while (!quit) {
        auto m = std::move(loop_ep).match(
            parley::handler<Query>([&](auto&& qep) {
                auto req = parley::flow(std::move(qep)).recv();
                if (!req) return false;
                auto got = std::move(req).value();
                std::printf("server: query %u\n", got.msg.n);
                auto sent = parley::flow(std::move(got.next))
                                .send(Response{got.msg.n + 1})
                                .done();
                if (!sent) return false;
                loop_ep = std::move(sent).value();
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

// The v2 server behavior: legacy users take the Legacy
// branch, which exists only in v2.
bool run_server_v2(server_v2_ep ep) {
    auto auth = parley::flow(std::move(ep)).recv();
    if (!auth) return false;
    auto received = std::move(auth).value();
    std::printf("server: auth from %s\n", received.msg.user.c_str());
    auto selected =
        parley::flow(std::move(received.next)).select(Legacy{}).done();
    return selected.has_value();
}

// One server binary: negotiate, then dispatch on the
// settled generation.
bool run_server(parley::memory_transport transport) {
    auto ep = parley::negotiated_handshake<server_v2>(std::move(transport));
    if (!ep) {
        std::printf("server: handshake failed: %s\n",
                    parley::to_string(ep.error()));
        return false;
    }
    std::printf("server: negotiated generation %s\n",
                ep.value().generation() ==
                        parley::negotiated_generation::current
                    ? "v2"
                    : "v1");
    return std::move(ep).value().dispatch([](auto&& endpoint) {
        using ep_t = std::decay_t<decltype(endpoint)>;
        if constexpr (std::is_same_v<typename ep_t::protocol, server_v2>) {
            return run_server_v2(std::move(endpoint));
        } else {
            return run_server_v1(std::move(endpoint));
        }
    });
}

bool run_v1_client(parley::memory_transport transport) {
    auto ep = parley::handshake<client_v1>(std::move(transport));
    if (!ep) {
        std::printf("client: handshake failed: %s\n",
                    parley::to_string(ep.error()));
        return false;
    }
    std::printf("client: handshake ok (v1 client)\n");
    auto sent = parley::flow(std::move(ep).value()).send(Auth{"reim"}).done();
    if (!sent) return false;
    auto m = std::move(sent).value().match(
        parley::handler<Welcome>([](auto&& wep) {
            auto step = parley::flow(std::move(wep))
                            .select(Query{})
                            .send(Request{7})
                            .recv();
            if (!step) return false;
            auto got = std::move(step).value();
            std::printf("client: response %u\n", got.msg.n);
            auto done =
                parley::flow(std::move(got.next)).select(Quit{}).done();
            return got.msg.n == 8 && done.has_value();
        }),
        parley::handler<Denied>([](auto&&) { return false; }));
    return m.has_value() && m.value();
}

bool run_v2_client(parley::memory_transport transport) {
    auto ep = parley::handshake<client_v2>(std::move(transport));
    if (!ep) {
        std::printf("client: handshake failed: %s\n",
                    parley::to_string(ep.error()));
        return false;
    }
    std::printf("client: handshake ok (v2 client)\n");
    auto sent = parley::flow(std::move(ep).value()).send(Auth{"reim"}).done();
    if (!sent) return false;
    auto m = std::move(sent).value().match(
        parley::handler<Welcome>([](auto&&) { return false; }),
        parley::handler<Denied>([](auto&&) { return false; }),
        parley::handler<Legacy>([](auto&&) {
            std::printf("client: legacy branch taken\n");
            return true;
        }));
    return m.has_value() && m.value();
}

bool run_mismatched_client(parley::memory_transport transport) {
    using other = parley::send<Request, parley::recv<Response>>;
    auto ep = parley::handshake<other>(std::move(transport));
    if (ep) return false;
    std::printf("mismatched client rejected: %s\n",
                parley::to_string(ep.error()));
    return ep.error() == parley::error::protocol_mismatch;
}

}  // namespace

int main() {
    {
        auto transports = parley::make_memory_pair();
        auto server_t = std::move(transports.first);
        auto client_t = std::move(transports.second);
        bool server_ok = false;
        std::thread server(
            [&] { server_ok = run_server(std::move(server_t)); });
        const bool client_ok = run_v1_client(std::move(client_t));
        server.join();
        if (!client_ok || !server_ok) return 1;
    }
    {
        auto transports = parley::make_memory_pair();
        auto server_t = std::move(transports.first);
        auto client_t = std::move(transports.second);
        bool server_ok = false;
        std::thread server(
            [&] { server_ok = run_server(std::move(server_t)); });
        const bool client_ok = run_v2_client(std::move(client_t));
        server.join();
        if (!client_ok || !server_ok) return 1;
    }
    {
        auto transports = parley::make_memory_pair();
        auto server_t = std::move(transports.first);
        auto client_t = std::move(transports.second);
        std::thread server([&] {
            auto ep = parley::negotiated_handshake<server_v2>(
                std::move(server_t));
            if (ep) {
                std::printf("server: unexpected handshake success\n");
            }
        });
        const bool rejected = run_mismatched_client(std::move(client_t));
        server.join();
        if (!rejected) return 1;
    }
    std::printf("protocol_evolution ok\n");
    return 0;
}
