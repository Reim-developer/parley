// Auth + query loop: a client authenticates, then issues
// queries until it selects Quit. Shows seq composition,
// select/offer choice, recursion, custom codecs, and a
// server running on its own thread with a recursive serve
// function whose endpoint type is the loop state.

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
struct parley::codec<Auth> {
    static std::vector<std::uint8_t> encode(const Auth& a) {
        return parley::codec<std::string>::encode(a.user);
    }
    static parley::result<Auth> decode(const std::uint8_t* d, std::size_t n) {
        auto s = parley::codec<std::string>::decode(d, n);
        if (!s) return s.error();
        return Auth{std::move(s).value()};
    }
};

template <>
struct parley::codec<Request> {
    static std::vector<std::uint8_t> encode(const Request& r) {
        return parley::codec<std::string>::encode(r.text);
    }
    static parley::result<Request> decode(const std::uint8_t* d,
                                          std::size_t n) {
        auto s = parley::codec<std::string>::decode(d, n);
        if (!s) return s.error();
        return Request{std::move(s).value()};
    }
};

template <>
struct parley::codec<Response> {
    static std::vector<std::uint8_t> encode(const Response& r) {
        return parley::codec<std::string>::encode(r.rows);
    }
    static parley::result<Response> decode(const std::uint8_t* d,
                                           std::size_t n) {
        auto s = parley::codec<std::string>::decode(d, n);
        if (!s) return s.error();
        return Response{std::move(s).value()};
    }
};

namespace {

using client_proto = parley::seq<
    parley::send<Auth>, parley::recv<Welcome>,
    parley::rec<Loop,
                parley::select<parley::branch<
                                   Query, parley::seq<parley::send<Request>,
                                                      parley::recv<Response>,
                                                      parley::var<Loop>>>,
                               parley::branch<Quit, parley::end>>>>;

// Serves queries until the client selects Quit. The endpoint
// type after each response is the loop state again, so the
// recursion is one template instantiation.
template <class EP>
int serve(EP&& ep) {
    auto r = std::move(ep).match([](auto&& alt) -> int {
        using Alt = std::decay_t<decltype(alt)>;
        if constexpr (std::is_same_v<typename Alt::label, Query>) {
            auto req = std::move(alt.endpoint).recv();
            if (!req) return -1;
            const std::string text = req.value().first.text;
            std::printf("server: query '%s'\n", text.c_str());
            auto resp = std::move(req).value().second.send(
                Response{"rows for " + text});
            if (!resp) return -2;
            const int rest = serve(std::move(resp).value());
            return rest < 0 ? rest : rest + 1;
        } else {
            std::printf("server: client quit\n");
            return 0;
        }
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
