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
    int queries = 0;
    return parley::mp_flow(std::move(ep))
        .send_to(Server{}, Auth{"reim"})
        .recv_from(Server{})
        .to_result()
        .and_then([&queries](auto&& welcome) -> parley::result<int> {
            std::printf("client: session %u\n", welcome.msg.session);
            return parley::loop(
                std::move(welcome.next),
        parley::body<int>([&queries](auto&& at_select) {
            using loop_ep = std::decay_t<decltype(at_select)>;
            using outcome = parley::loop_outcome<loop_ep, int>;
            if (queries == 3) {
                return parley::mp_flow(std::move(at_select))
                    .select(Quit{})
                    .send_to(Server{},
                             Bye{static_cast<std::uint32_t>(queries)})
                    .done()
                    .transform([queries](auto&&) {
                        return outcome{parley::done(queries)};
                    });
            }
            ++queries;
            return parley::mp_flow(std::move(at_select))
                .select(Query{})
                .send_to(Server{},
                         Request{"select " + std::to_string(queries)})
                .recv_then(Server{}, [queries](auto&& resp) {
                    std::printf("client: %s -> %s\n",
                                ("select " + std::to_string(queries)).c_str(),
                                resp.msg.rows.c_str());
                    return parley::mp_flow(std::move(resp.next)).done();
                })
                .transform([](auto&& next) {
                    return outcome{parley::again(std::move(next))};
                })
                .to_result();
                }));
        });
}

parley::result<int> run_server(server_ep ep) {
    int served = 0;
    return parley::mp_flow(std::move(ep))
        .recv_then(Client{}, [](auto&& auth) {
            std::printf("server: auth from %s\n", auth.msg.user.c_str());
            return parley::mp_flow(std::move(auth.next))
                .send_to(Client{}, Welcome{42})
                .done();
        })
        .to_result()
        .and_then([&served](auto&& welcomed) -> parley::result<int> {
            return parley::loop(
                std::move(welcomed),
                parley::body<int>([&served](auto&& at_offer) {
            return std::move(at_offer).match(
                parley::handler<Query>([&served](auto&& ep) {
                    return parley::mp_flow(std::move(ep))
                        .recv_then(Client{}, [&served](auto&& req) {
                            ++served;
                            return parley::mp_flow(std::move(req.next))
                                .send_to(Logger{}, LogEntry{req.msg.text})
                                .send_to(Client{},
                                         Response{"rows for " + req.msg.text})
                                .done();
                        })
                        .transform([](auto&& next) {
                            return parley::again(std::move(next));
                        });
                }),
                parley::handler<Quit>([&served](auto&& ep) {
                    return parley::mp_flow(std::move(ep))
                        .recv_then(Client{}, [&served](auto&& bye) {
                            return parley::mp_flow(std::move(bye.next))
                                .send_to(Logger{},
                                         LogEntry{"quit after " +
                                                  std::to_string(
                                                      bye.msg.queries)})
                                .done()
                                .transform([served](auto&&) {
                                    return parley::done(served);
                                });
                        });
                }));
                }));
        });
}

parley::result<int> run_logger(logger_ep ep) {
    int entries = 0;
    return parley::loop(
        std::move(ep),
        parley::body<int>([&entries](auto&& at_recv) {
            return parley::mp_flow(std::move(at_recv))
                .recv_then(Server{}, [&entries](auto&& entry) {
                    ++entries;
                    std::printf("logger: %s\n", entry.msg.text.c_str());
                    return parley::mp_flow(std::move(entry.next)).done();
                })
                .transform([&entries](auto&& next) {
                    return std::move(next).match(
                        parley::handler<Query>([](auto&& ep) {
                            return parley::again(std::move(ep));
                        }),
                        parley::handler<Quit>(
                            [&entries](auto&&) {
                                return parley::done(entries);
                            }));
                });
        }));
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
