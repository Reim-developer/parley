// Auth + query loop: a client authenticates, then issues
// queries until it selects Quit. Shows seq composition,
// select/offer choice, recursion, struct codecs, flow
// chains, and a server running on its own thread, driven
// by the O(1)-stack loop driver with a body wrapper.

#include <parley/parley.hxx>

#include <cstdio>
#include <string>
#include <thread>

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
    int served = 0;
    auto r = parley::loop(
        std::move(ep),
        parley::body<int>([&served](auto&& ep) {
            return std::move(ep).match(
                parley::handler<Query>([&served](auto&& e) {
                    return parley::flow(std::move(e))
                        .recv_then([&served](auto&& got) {
                            std::printf("server: query '%s'\n",
                                        got.msg.text.c_str());
                            ++served;
                            return parley::flow(std::move(got.next))
                                .send(Response{"rows for " + got.msg.text})
                                .done();
                        })
                        .transform([](auto&& next) {
                            return parley::again(std::move(next));
                        });
                }),
                parley::handler<Quit>([&served](auto&&) {
                    std::printf("server: client quit\n");
                    return parley::done(served);
                }));
        }));
    return r ? r.value() : -3;
}

}  // namespace

int main() {
    auto [client, server] = parley::make_pair<client_proto>();

    int served = -99;
    std::thread server_thread([server = std::move(server), &served]() mutable {
        auto auth = parley::flow(std::move(server)).recv_then(
            [](auto&& got) {
                std::printf("server: auth from %s\n", got.msg.user.c_str());
                return parley::flow(std::move(got.next))
                    .send(Welcome{42})
                    .done();
            });
        if (!auth) {
            served = -1;
            return;
        }
        served = serve(std::move(auth).value());
    });

    auto welcome = parley::flow(std::move(client)).send(Auth{"reim"}).recv();
    if (!welcome) return 1;
    auto welcomed = std::move(welcome).value();
    std::printf("client: welcome, session %u\n", welcomed.msg.session);

    auto client_ep = std::move(welcomed.next);
    for (const char* q : {"SELECT 1", "SELECT 2"}) {
        auto resp = parley::flow(std::move(client_ep))
                        .select(Query{})
                        .send(Request{q})
                        .recv();
        if (!resp) return 1;
        auto got = std::move(resp).value();
        std::printf("client: response '%s'\n", got.msg.rows.c_str());
        client_ep = std::move(got.next);
    }
    auto quit = parley::flow(std::move(client_ep)).select(Quit{}).done();
    if (!quit) return 1;

    server_thread.join();
    if (served != 2) return 1;
    std::printf("auth_query ok\n");
    return 0;
}
