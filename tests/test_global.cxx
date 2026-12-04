// Global protocol algebra: gseq composition, role indices,
// and well-formedness traits.
#include <parley/global.hxx>

#include <cstdint>
#include <type_traits>

#include <gtest/gtest.h>

namespace {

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
    std::uint32_t session;
};
struct Request {
    std::uint32_t n;
};
struct Response {
    std::uint32_t n;
};
struct LogEntry {
    std::uint32_t n;
};

using parley::gbranch;
using parley::gchoice;
using parley::gend;
using parley::global;
using parley::gmsg;
using parley::grec;
using parley::gseq;
using parley::gvar;
using parley::roles;

using auth_log = global<
    roles<Client, Server, Logger>,
    gseq<gmsg<Client, Server, Auth>, gmsg<Server, Client, Welcome>,
         grec<Loop,
              gchoice<Client,
                      gbranch<Query,
                              gseq<gmsg<Client, Server, Request>,
                                   gmsg<Server, Logger, LogEntry>,
                                   gmsg<Server, Client, Response>,
                                   gvar<Loop>>>,
                      gbranch<Quit, gend>>>>>;

// The well-formed protocol instantiates.
static_assert(sizeof(auth_log) > 0);

// gseq splices continuations and distributes over choices.
static_assert(std::is_same_v<gseq<gmsg<Client, Server, Auth>,
                                  gmsg<Server, Client, Welcome>>,
                             gmsg<Client, Server, Auth,
                                  gmsg<Server, Client, Welcome>>>);
static_assert(
    std::is_same_v<
        gseq<gchoice<Client, gbranch<Query, gmsg<Client, Server, Request>>,
                       gbranch<Quit, gend>>,
             gmsg<Server, Logger, LogEntry>>,
        gchoice<Client,
                gbranch<Query, gmsg<Client, Server, Request,
                                    gmsg<Server, Logger, LogEntry>>>,
                gbranch<Quit, gmsg<Server, Logger, LogEntry>>>>);
static_assert(std::is_same_v<gseq<>, gend>);
static_assert(std::is_same_v<gseq<gmsg<Client, Server, Auth>>,
                             gmsg<Client, Server, Auth>>);

// Role indices follow roles-list order.
static_assert(parley::detail::role_index_v<Client,
                                          roles<Client, Server, Logger>> ==
              0);
static_assert(parley::detail::role_index_v<Logger,
                                          roles<Client, Server, Logger>> ==
              2);
static_assert(parley::detail::role_in_v<Server, roles<Client, Server>>);
static_assert(!parley::detail::role_in_v<Logger, roles<Client, Server>>);

// Well-formedness traits on the example protocol.
using body = typename auth_log::body;
static_assert(parley::detail::is_global_body_v<body>);
static_assert(parley::detail::gvars_bound_v<body>);
static_assert(parley::detail::gall_guarded_v<body>);
static_assert(parley::detail::gmsg_not_self_v<body>);
static_assert(parley::detail::gchoices_distinct_v<body>);

TEST(Global, ProtocolTypeIsUsable) {
    auth_log g;
    (void)g;
    EXPECT_TRUE(true);
}

}  // namespace
