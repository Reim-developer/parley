// Projection: global protocols project to hand-written
// expected local protocols, including merge, selection
// insertion, recursion, and vacuous roles.
#include <parley/projection.hxx>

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
struct Bye {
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
using parley::lbranch;
using parley::lend;
using parley::loffer;
using parley::lrec;
using parley::lrecv;
using parley::lselect;
using parley::lsend;
using parley::lseq;
using parley::lvar;
using parley::project_t;
using parley::roles;

// Auth + query loop. The server logs every outcome,
// including the quit, so the logger's branches merge up to
// a selection offer after the log entry.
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
                      gbranch<Quit,
                              gseq<gmsg<Client, Server, Bye>,
                                   gmsg<Server, Logger, LogEntry>>>>>>>;

// Client: selects, notifying both Server and Logger.
using client_expected = lseq<
    lsend<Server, Auth>, lrecv<Server, Welcome>,
    lrec<Loop,
         lselect<roles<Server, Logger>,
                 lbranch<Query, lseq<lsend<Server, Request>,
                                     lrecv<Server, Response>,
                                     lvar<Loop>>>,
                 lbranch<Quit, lsend<Server, Bye>>>>>;
static_assert(std::is_same_v<project_t<auth_log, Client>,
                             client_expected>);

// Server: offers from Client.
using server_expected = lseq<
    lrecv<Client, Auth>, lsend<Client, Welcome>,
    lrec<Loop,
         loffer<Client,
                lbranch<Query, lseq<lrecv<Client, Request>,
                                    lsend<Logger, LogEntry>,
                                    lsend<Client, Response>,
                                    lvar<Loop>>>,
                lbranch<Quit, lseq<lrecv<Client, Bye>,
                                   lsend<Logger, LogEntry>>>>>>;
static_assert(std::is_same_v<project_t<auth_log, Server>,
                             server_expected>);

// Logger: receives a log entry either way; the branches
// merge up to an offer of Client's selection after it.
using logger_expected =
    lrec<Loop, lrecv<Server, LogEntry,
                     loffer<Client, lbranch<Query, lvar<Loop>>,
                            lbranch<Quit, lend>>>>;
static_assert(std::is_same_v<project_t<auth_log, Logger>,
                             logger_expected>);

// Merge without notification: both branches send the same
// message to the same role with merging continuations.
struct Buyer {};
struct Seller {};
struct Offer {
    std::uint32_t price;
};
struct Accept {};
struct Reject {};
struct Receipt {
    std::uint32_t n;
};

using haggle = global<
    roles<Buyer, Seller>,
    gseq<gmsg<Buyer, Seller, Offer>,
         gchoice<Seller,
                 gbranch<Accept, gmsg<Seller, Buyer, Receipt>>,
                 gbranch<Reject, gmsg<Seller, Buyer, Receipt>>>>>;

// Buyer receives a Receipt either way: no selection frame.
static_assert(std::is_same_v<project_t<haggle, Buyer>,
                             lseq<lsend<Seller, Offer>,
                                  lrecv<Seller, Receipt>>>);
// Seller selects; Buyer needs no notification.
using seller_expected = lseq<
    lrecv<Buyer, Offer>,
    lselect<roles<>, lbranch<Accept, lsend<Buyer, Receipt>>,
            lbranch<Reject, lsend<Buyer, Receipt>>>>;
static_assert(std::is_same_v<project_t<haggle, Seller>,
                             seller_expected>);

// Vacuous role: Logger never occurs; its projection ends.
using two_party = global<roles<Client, Server, Logger>,
                         gmsg<Client, Server, Auth>>;
static_assert(std::is_same_v<project_t<two_party, Logger>, lend>);
static_assert(std::is_same_v<project_t<two_party, Client>,
                             lsend<Server, Auth>>);
static_assert(std::is_same_v<project_t<two_party, Server>,
                             lrecv<Client, Auth>>);

// Vacuous recursion: the loop does not involve Logger.
using loop_two = global<
    roles<Client, Server, Logger>,
    grec<Loop, gchoice<Client,
                       gbranch<Query, gseq<gmsg<Client, Server, Request>,
                                           gvar<Loop>>>,
                       gbranch<Quit, gend>>>>;
static_assert(std::is_same_v<project_t<loop_two, Logger>, lend>);
static_assert(std::is_same_v<
              project_t<loop_two, Server>,
              lrec<Loop, loffer<Client,
                                lbranch<Query,
                                        lseq<lrecv<Client, Request>,
                                             lvar<Loop>>>,
                                lbranch<Quit, lend>>>>);

// Offer merging: an uninvolved role whose branches both
// offer from the same selector merges branch-wise.
struct A {};
struct B {};
struct C {};
struct X {};
struct Y {};
struct M {
    std::uint32_t n;
};

using nested = global<
    roles<A, B, C>,
    gchoice<A,
            gbranch<X, gchoice<B, gbranch<X, gmsg<B, C, M>>,
                               gbranch<Y, gend>>>,
            gbranch<Y, gchoice<B, gbranch<X, gmsg<B, C, M>>,
                               gbranch<Y, gend>>>>>;

// C offers from B in both outer branches; the offers merge,
// so C needs no frame from A.
static_assert(std::is_same_v<project_t<nested, C>,
                             loffer<B, lbranch<X, lrecv<B, M>>,
                                    lbranch<Y, lend>>>);

TEST(Projection, TypesAreUsable) { EXPECT_TRUE(true); }

}  // namespace
