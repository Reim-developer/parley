// Representative TU: binary protocol with recursion,
// choice, codecs, and a full session run.
#include <parley/parley.hxx>

#include <cstdint>
#include <string>
#include <vector>

struct Req {
    std::uint32_t id;
    std::string text;
    std::vector<std::uint16_t> items;
};
struct Resp {
    std::uint32_t id;
    std::string text;
};
struct Loop {};
struct Query {};
struct Quit {};

template <>
struct parley::codec<Req>
    : parley::struct_codec<Req, &Req::id, &Req::text, &Req::items> {};
template <>
struct parley::codec<Resp>
    : parley::struct_codec<Resp, &Resp::id, &Resp::text> {};

using proto = parley::rec<
    Loop, parley::select<
              parley::branch<Query, parley::seq<parley::send<Req>,
                                                parley::recv<Resp>,
                                                parley::var<Loop>>>,
              parley::branch<Quit, parley::end>>>;

int run_client() {
    auto [client, server] = parley::make_pair<proto>();
    (void)server;
    auto sel = std::move(client).select(Query{});
    if (!sel) return 1;
    auto sent = std::move(sel).value().send(Req{1, "hello", {1, 2, 3}});
    if (!sent) return 2;
    auto resp = std::move(sent).value().recv();
    if (!resp) return 3;
    auto quit = std::move(resp).value().next.select(Quit{});
    return quit ? 0 : 4;
}

int run_server() {
    auto [client, server] = parley::make_pair<proto>();
    (void)client;
    auto r = std::move(server).match(
        parley::handler<Query>([](auto&& ep) {
            auto req = std::move(ep).recv();
            if (!req) return 1;
            auto sent = std::move(req).value().next.send(
                Resp{req.value().msg.id, "ok"});
            return sent ? 0 : 2;
        }),
        parley::handler<Quit>([](auto&&) { return 0; }));
    return r ? r.value() : 5;
}

int main() { return run_client() + run_server(); }
