// Shared global protocols for the multiparty subtyping
// compile-fail cases.
#pragma once

#include <parley/parley.hxx>

#include <cstdint>

namespace mp_fail {

struct Client {};
struct Server {};
struct Logger {};
struct Auditor {};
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

using roles3 = parley::roles<Client, Server, Logger>;

using loop_body = parley::gchoice<
    Client,
    parley::gbranch<Query,
                    parley::gseq<parley::gmsg<Client, Server, std::uint32_t>,
                                 parley::gmsg<Server, Logger, std::uint8_t>,
                                 parley::gmsg<Server, Client, std::uint32_t>,
                                 parley::gvar<Loop>>>,
    parley::gbranch<Quit,
                    parley::gseq<parley::gmsg<Client, Server, std::uint32_t>,
                                 parley::gmsg<Server, Logger,
                                              std::uint8_t>>>>;

using g1 = parley::global<
    roles3, parley::gseq<parley::gmsg<Client, Server, Auth>,
                         parley::gmsg<Server, Client, Welcome>,
                         parley::grec<Loop, loop_body>>>;

// Extra Ping branch: a width change.
using g_ping = parley::global<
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
                parley::gbranch<Ping,
                                parley::gseq<parley::gmsg<Server, Logger,
                                                          std::uint8_t>,
                                             parley::gvar<Loop>>>,
                parley::gbranch<Quit,
                                parley::gseq<parley::gmsg<Client, Server,
                                                          std::uint32_t>,
                                             parley::gmsg<Server, Logger,
                                                          std::uint8_t>>>>>>>;

// Choice branches reordered: subtype, not wire-compatible.
using g_reordered = parley::global<
    roles3,
    parley::gseq<
        parley::gmsg<Client, Server, Auth>,
        parley::gmsg<Server, Client, Welcome>,
        parley::grec<
            Loop,
            parley::gchoice<
                Client,
                parley::gbranch<Quit,
                                parley::gseq<parley::gmsg<Client, Server,
                                                          std::uint32_t>,
                                             parley::gmsg<Server, Logger,
                                                          std::uint8_t>>>,
                parley::gbranch<Query,
                                parley::gseq<parley::gmsg<Client, Server,
                                                          std::uint32_t>,
                                             parley::gmsg<Server, Logger,
                                                          std::uint8_t>,
                                             parley::gmsg<Server, Client,
                                                          std::uint32_t>,
                                             parley::gvar<Loop>>>>>>>;

// Extra Logger->Server interaction: mapping change.
using g_extra = parley::global<
    roles3,
    parley::gseq<parley::gmsg<Logger, Server, std::uint32_t>,
                 parley::gmsg<Client, Server, Auth>,
                 parley::gmsg<Server, Client, Welcome>,
                 parley::grec<Loop, loop_body>>>;

// Response and log swapped: per-role role mismatch.
using g_swap = parley::global<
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
                                             parley::gmsg<Server, Client,
                                                          std::uint32_t>,
                                             parley::gmsg<Server, Logger,
                                                          std::uint8_t>,
                                             parley::gvar<Loop>>>,
                parley::gbranch<Quit,
                                parley::gseq<parley::gmsg<Client, Server,
                                                          std::uint32_t>,
                                             parley::gmsg<Server, Logger,
                                                          std::uint8_t>>>>>>>;

// Quit branch drops the Logger interaction: not
// projectable for Logger.
using g_no_quit_log = parley::global<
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
                                             parley::gend>>>>>>;

// A fourth role: roles list mismatch.
using g_roles4 = parley::global<
    parley::roles<Client, Server, Logger, Auditor>,
    parley::gseq<parley::gmsg<Client, Server, Auth>,
                 parley::gmsg<Server, Client, Welcome>,
                 parley::grec<Loop, loop_body>>>;

}  // namespace mp_fail

template <>
struct parley::codec<mp_fail::Auth>
    : parley::struct_codec<mp_fail::Auth, &mp_fail::Auth::id> {};
template <>
struct parley::codec<mp_fail::Welcome>
    : parley::struct_codec<mp_fail::Welcome, &mp_fail::Welcome::id> {};
template <>
struct parley::label_id<mp_fail::Query>
    : std::integral_constant<std::uint64_t, 1> {};
template <>
struct parley::label_id<mp_fail::Quit>
    : std::integral_constant<std::uint64_t, 2> {};
template <>
struct parley::label_id<mp_fail::Ping>
    : std::integral_constant<std::uint64_t, 3> {};
