// Auth + query loop: a client authenticates, then issues
// queries until it selects Quit. Shows seq composition,
// select/offer choice, recursion, struct codecs, and a
// server running on its own thread, driven by the O(1)-stack
// loop driver.

#include <parley/parley.hxx>

#include <cstdio>
#include <string>
#include <thread>
#include <type_traits>

namespace {

struct Loop {};
struct Auth { std::string user; };
struct Welcome { std::uint32_t session; };
struct Query {};
struct Quit {};
struct Request { std::string text; };
struct Response { std::string rows; };

}  // namespace

template <>
struct parley::codec<Auth> : parley::struct_codec<Auth, &Auth::user> {};

template <>
struct parley::codec<Welcome>
    : parley::struct_codec<Welcome, &Welcome::session> {};

template <>
struct parley::codec<Request>
    : parley::struct_codec<Request, &Request::text> {};

template <>
struct parley::codec<Response>
    : parley::struct_codec<Response, &Response::rows> {};

namespace {

using client_proto = parley::seq<
    parley::send<Auth>, parley::recv<Welcome>,
    parley::rec<Loop,
                parley::select<parley::branch<
                                   Query, parley::seq<parley::send<Request>,
                                                      parley::recv<Response>,
                                                      parley::var<Loop>>>,
                               parley::branch<Quit, parley::end>>>>;

// Serves queries until the client selects Quit. The loop
// driver runs each round in O(1) stack: again() continues
// with the endpoint back in the loop state, done() exits
// with the query count.
template <class EP>
int serve(EP&& ep) {
    using outcome = parley::loop_outcome<std::decay_t<EP>, int>;
    int served = 0;
    auto r = parley::loop(
        std::move(ep),
        [&served](auto&& ep) -> parley::result<outcome> {
            return std::move(ep).match(
                [&served](auto&& alt) -> parley::result<outcome> {
                    using Alt = std::decay_t<decltype(alt)>;
                    if constexpr (std::is_same_v<typename Alt::label,
                                                 Query>) {
                        auto req = std::move(alt.endpoint).recv();
                        if (!req) return req.error_info();
                        const std::string text = req.value().first.text;
                        std::printf("server: query '%s'\n", text.c_str());
                        auto resp = std::move(req).value().second.send(
                            Response{"rows for " + text});
                        if (!resp) return resp.error_info();
                        ++served;
                        return parley::again(std::move(resp).value());
                    } else {
                        std::printf("server: client quit\n");
                        return parley::done(served);
                    }
                });
        });
    return r ? r.value() : -3;
}

bool check(bool ok, const char* what) {
    if (!ok) std::printf("auth_query: %s failed\n", what);
    return ok;
}

}  // namespace

int main() {
    auto [client, server] = parley::make_pair<client_proto>();

    int served = -99;
    std::thread server_thread([server = std::move(server), &served]() mutable {
        auto auth = std::move(server).recv();
        if (!auth) {
            served = -1;
            return;
        }
        std::printf("server: auth from %s\n", auth.value().first.user.c_str());
        auto welcomed = std::move(auth).value().second.send(Welcome{42});
        if (!welcomed) {
            served = -2;
            return;
        }
        served = serve(std::move(welcomed).value());
    });

    auto c1 = std::move(client).send(Auth{"reim"});
    if (!check(c1.has_value(), "send Auth")) return 1;
    auto c2 = std::move(c1).value().recv();
    if (!check(c2.has_value(), "recv Welcome")) return 1;
    std::printf("client: welcome, session %u\n", c2.value().first.session);

    auto client_ep = std::move(c2).value().second;
    for (const char* q : {"SELECT 1", "SELECT 2"}) {
        auto sel = std::move(client_ep).select(Query{});
        if (!check(sel.has_value(), "select Query")) return 1;
        auto sent = std::move(sel).value().send(Request{q});
        if (!check(sent.has_value(), "send Request")) return 1;
        auto resp = std::move(sent).value().recv();
        if (!check(resp.has_value(), "recv Response")) return 1;
        std::printf("client: response '%s'\n", resp.value().first.rows.c_str());
        client_ep = std::move(resp).value().second;
    }
    auto quit = std::move(client_ep).select(Quit{});
    if (!check(quit.has_value(), "select Quit")) return 1;

    server_thread.join();
    if (!check(served == 2, "server served 2 queries")) return 1;
    std::printf("auth_query ok\n");
    return 0;
}
