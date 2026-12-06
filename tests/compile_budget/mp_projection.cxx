// Representative TU: multiparty global protocol,
// projection for three roles, and session endpoints.
#include <parley/parley.hxx>

#include <cstdint>

struct Client {};
struct Server {};
struct Logger {};
struct Loop {};
struct Query {};
struct Quit {};

struct Auth {
    std::uint32_t id;
};
struct Welcome {
    std::uint32_t id;
};
struct LogEntry {
    std::uint32_t id;
};

template <>
struct parley::codec<Auth> : parley::struct_codec<Auth, &Auth::id> {};
template <>
struct parley::codec<Welcome>
    : parley::struct_codec<Welcome, &Welcome::id> {};
template <>
struct parley::codec<LogEntry>
    : parley::struct_codec<LogEntry, &LogEntry::id> {};

using proto = parley::global<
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
                                                          Auth>,
                                             parley::gmsg<Server, Logger,
                                                          LogEntry>,
                                             parley::gvar<Loop>>>,
                parley::gbranch<Quit,
                                parley::gseq<parley::gmsg<Client, Server,
                                                          Auth>,
                                             parley::gmsg<Server, Logger,
                                                          LogEntry>>>>>>>;

using client_local = parley::project_t<proto, Client>;
using server_local = parley::project_t<proto, Server>;
using logger_local = parley::project_t<proto, Logger>;

int main() {
    auto session = parley::make_mp_session<proto>();
    auto auth = std::move(std::get<0>(session))
                    .template send_to<Server>(Auth{1});
    if (!auth) return 1;
    auto got = std::move(std::get<1>(session))
                   .template recv_from<Client>();
    if (!got) return 2;
    auto welcome = std::move(got).value().next.template send_to<Client>(
        Welcome{got.value().msg.id});
    if (!welcome) return 3;
    auto welcomed = std::move(auth).value().template recv_from<Server>();
    if (!welcomed) return 4;
    auto quit = std::move(welcomed).value().next.select(Quit{});
    if (!quit) return 5;
    auto bye = std::move(quit).value().template send_to<Server>(Auth{1});
    if (!bye) return 6;
    auto offered = std::move(welcome).value().offer();
    if (!offered) return 7;
    auto entry = std::move(std::get<2>(session))
                     .template recv_from<Server>();
    (void)entry;
    return 0;
}
