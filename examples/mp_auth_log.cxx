// Multiparty auth + query loop: a Client authenticates to
// a Server, then issues queries until it selects Quit.
// The Server reports every request and the quit to a
// Logger. Shows a global protocol over three roles, its
// projection to local protocols, role-addressed send/recv,
// selection notification to branching roles, and the
// O(1)-stack loop driver. Each role runs on its own
// thread over the in-memory hub.

#include <parley/parley.hxx>

#include <cstdio>
#include <string>
#include <thread>

namespace {

struct Client {};
struct Server {};
struct Logger {};

struct Loop {};
struct Auth {
    std::string user;
};
struct Welcome {
    std::uint32_t session;
};
struct Query {};
struct Quit {};
struct Request {
    std::string text;
};
struct Response {
    std::string rows;
};
struct Bye {
    std::uint32_t queries;
};
struct LogEntry {
    std::string text;
};

// The global protocol, written once for all three roles.
using auth_log = parley::global<
    parley::roles<Client, Server, Logger>,
    parley::gseq<
        parley::gmsg<Client, Server, Auth>,
        parley::gmsg<Server, Client, Welcome>,
        parley::grec<
            Loop,
            parley::gchoice<
                Client,
                parley::gbranch<Query,
                                parley::gseq<parley::gmsg<Client, Server,
                                                          Request>,
                                             parley::gmsg<Server, Logger,
                                                          LogEntry>,
                                             parley::gmsg<Server, Client,
                                                          Response>,
                                             parley::gvar<Loop>>>,
                parley::gbranch<Quit,
                                parley::gseq<parley::gmsg<Client, Server,
                                                          Bye>,
                                             parley::gmsg<Server, Logger,
                                                          LogEntry>>>>>>>;

using client_ep = parley::mp_endpoint<auth_log, Client>;
using server_ep = parley::mp_endpoint<auth_log, Server>;
using logger_ep = parley::mp_endpoint<auth_log, Logger>;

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

template <>
struct parley::codec<Bye> : parley::struct_codec<Bye, &Bye::queries> {};

template <>
struct parley::codec<LogEntry>
    : parley::struct_codec<LogEntry, &LogEntry::text> {};

namespace {

parley::result<int> run_client(client_ep ep) {
    auto sent = std::move(ep).send_to<Server>(Auth{"ada"});
    if (!sent) return sent.error_info();
    auto welcomed = std::move(sent).value().recv_from<Server>();
    if (!welcomed) return welcomed.error_info();
    std::printf("client: session %u\n", welcomed.value().msg.session);
    int queries = 0;
    return parley::loop(
        std::move(welcomed).value().next,
        [&queries](auto&& at_select)
            -> parley::result<
                parley::loop_outcome<std::decay_t<decltype(at_select)>,
                                     int>> {
            using ep_t = std::decay_t<decltype(at_select)>;
            if (queries == 3) {
                auto q = std::move(at_select).template select<Quit>();
                if (!q) return q.error_info();
                auto bye = std::move(q).value().template send_to<Server>(
                    Bye{static_cast<std::uint32_t>(queries)});
                if (!bye) return bye.error_info();
                return parley::done(queries);
            }
            ++queries;
            auto q = std::move(at_select).template select<Query>();
            if (!q) return q.error_info();
            auto req = std::move(q).value().template send_to<Server>(
                Request{"select " + std::to_string(queries)});
            if (!req) return req.error_info();
            auto resp = std::move(req).value().template recv_from<Server>();
            if (!resp) return resp.error_info();
            std::printf("client: %s -> %s\n",
                        ("select " + std::to_string(queries)).c_str(),
                        resp.value().msg.rows.c_str());
            return parley::again<ep_t>(std::move(resp).value().next);
        });
}

parley::result<int> run_server(server_ep ep) {
    auto auth = std::move(ep).recv_from<Client>();
    if (!auth) return auth.error_info();
    std::printf("server: auth from %s\n", auth.value().msg.user.c_str());
    auto welcomed = std::move(auth).value().next.send_to<Client>(
        Welcome{42});
    if (!welcomed) return welcomed.error_info();
    int served = 0;
    return parley::loop(
        std::move(welcomed).value(),
        [&served](auto&& at_offer)
            -> parley::result<
                parley::loop_outcome<std::decay_t<decltype(at_offer)>,
                                     int>> {
            using ep_t = std::decay_t<decltype(at_offer)>;
            return std::move(at_offer).match(
                parley::handler<Query>([&](auto&& ep)
                                           -> parley::result<
                                               parley::loop_outcome<ep_t,
                                                                    int>> {
                    auto req = std::move(ep).template recv_from<Client>();
                    if (!req) return req.error_info();
                    ++served;
                    auto logged = std::move(req)
                                      .value()
                                      .next.template send_to<Logger>(
                                          LogEntry{req.value().msg.text});
                    if (!logged) return logged.error_info();
                    auto resp = std::move(logged)
                                    .value()
                                    .template send_to<Client>(
                                        Response{"rows for " +
                                                 req.value().msg.text});
                    if (!resp) return resp.error_info();
                    return parley::again<ep_t>(std::move(resp).value());
                }),
                parley::handler<Quit>([&](auto&& ep)
                                          -> parley::result<
                                              parley::loop_outcome<ep_t,
                                                                   int>> {
                    auto bye = std::move(ep).template recv_from<Client>();
                    if (!bye) return bye.error_info();
                    auto logged = std::move(bye)
                                      .value()
                                      .next.template send_to<Logger>(
                                          LogEntry{"quit after " +
                                                   std::to_string(
                                                       bye.value().msg
                                                           .queries)});
                    if (!logged) return logged.error_info();
                    return parley::done(served);
                }));
        });
}

parley::result<int> run_logger(logger_ep ep) {
    int entries = 0;
    return parley::loop(
        std::move(ep),
        [&entries](auto&& at_recv)
            -> parley::result<
                parley::loop_outcome<std::decay_t<decltype(at_recv)>,
                                     int>> {
            using ep_t = std::decay_t<decltype(at_recv)>;
            auto entry = std::move(at_recv).template recv_from<Server>();
            if (!entry) return entry.error_info();
            ++entries;
            std::printf("logger: %s\n", entry.value().msg.text.c_str());
            return std::move(entry).value().next.match(
                parley::handler<Query>(
                    [&](auto&& ep)
                        -> parley::result<
                            parley::loop_outcome<ep_t, int>> {
                        return parley::again<ep_t>(std::move(ep));
                    }),
                parley::handler<Quit>(
                    [&](auto&&)
                        -> parley::result<
                            parley::loop_outcome<ep_t, int>> {
                        return parley::done(entries);
                    }));
        });
}

}  // namespace

int main() {
    auto session = parley::make_mp_session<auth_log>();
    parley::result<int> client_r = parley::error::invalid_state;
    parley::result<int> server_r = parley::error::invalid_state;
    parley::result<int> logger_r = parley::error::invalid_state;
    std::thread t_client(
        [&] { client_r = run_client(std::move(std::get<0>(session))); });
    std::thread t_server(
        [&] { server_r = run_server(std::move(std::get<1>(session))); });
    std::thread t_logger(
        [&] { logger_r = run_logger(std::move(std::get<2>(session))); });
    t_client.join();
    t_server.join();
    t_logger.join();
    if (!client_r || !server_r || !logger_r) {
        std::printf("failed: %s %s %s\n",
                    parley::to_string(client_r.error()),
                    parley::to_string(server_r.error()),
                    parley::to_string(logger_r.error()));
        return 1;
    }
    std::printf("done: %d queries, %d served, %d logged\n",
                client_r.value(), server_r.value(), logger_r.value());
    return client_r.value() == 3 && server_r.value() == 3 &&
                   logger_r.value() == 4
               ? 0
               : 1;
}
