// Regression 015: projection merge of offers produced a
// malformed local type.
//
// Bug: merging two offers branch-wise (a role that cannot
// observe an outer choice before an inner one) built the
// per-label continuation lists with a nested type_list
// instead of expanding them. The merge then fell into the
// selection-insertion path with the nested lists and
// produced an loffer whose branch label was a type_list.
// Projection accepted the protocol; the endpoint validity
// check rejected the malformed local type late, at
// endpoint construction, instead of projection producing
// the merged local protocol.
//
// Failing behavior: constructing mp_endpoint over the
// protocol below fails to compile with "local protocol is
// not built from parley local combinators", although the
// global protocol is projectable: the Logger's inner
// offers have identical label sequences and merge
// branch-wise.
//
// Fix: the per-label continuation lists expand correctly,
// offers merge by label, and offers whose label sequences
// differ do not merge (the choice is then not projectable
// unless the role is informed by the outer selector).
#include <parley/parley.hxx>

#include <cstdint>
#include <thread>

#include <gtest/gtest.h>

namespace {

struct Client {};
struct Server {};
struct Logger {};
struct OuterA {};
struct OuterB {};
struct InnerX {};
struct InnerY {};

using roles3 = parley::roles<Client, Server, Logger>;

// Logger cannot observe Client's outer choice before
// Server's inner choice. The inner offers have identical
// label sequences {InnerX, InnerY}; their continuations
// differ per outer branch, so projection must merge them
// branch-wise and notify Logger of the outer selection
// where the merged continuations diverge.
using inner_a = parley::gchoice<
    Server,
    parley::gbranch<InnerX, parley::gmsg<Server, Logger, std::uint8_t>>,
    parley::gbranch<InnerY,
                    parley::gseq<parley::gmsg<Server, Logger, std::uint8_t>,
                                 parley::gmsg<Server, Logger, std::uint8_t>>>>;

using inner_b = parley::gchoice<
    Server,
    parley::gbranch<InnerX,
                    parley::gseq<parley::gmsg<Server, Logger, std::uint8_t>,
                                 parley::gmsg<Server, Logger, std::uint8_t>>>,
    parley::gbranch<InnerY, parley::gmsg<Server, Logger, std::uint8_t>>>;

using g_merge = parley::global<
    roles3,
    parley::gchoice<
        Client,
        parley::gbranch<OuterA,
                        parley::gseq<parley::gmsg<Client, Server,
                                                  std::uint32_t>,
                                     inner_a>>,
        parley::gbranch<OuterB,
                        parley::gseq<parley::gmsg<Client, Server,
                                                  std::uint32_t>,
                                     inner_b>>>>;

static_assert(
    parley::detail::is_local_protocol_v<parley::project_t<g_merge, Logger>>,
    "merged Logger projection is a valid local protocol");

bool run_client(parley::mp_endpoint<g_merge, Client> ep) {
    auto sel = std::move(ep).select(OuterB{});
    if (!sel) return false;
    auto sent = std::move(sel).value().send_to(Server{}, std::uint32_t{1});
    return sent.has_value();
}

bool run_server(parley::mp_endpoint<g_merge, Server> ep) {
    auto m = std::move(ep).match(
        parley::handler<OuterA>([](auto&& branch_ep) {
            auto got =
                std::move(branch_ep).template recv_from<Client>();
            if (!got) return false;
            auto sel = std::move(got).value().next.select(InnerX{});
            if (!sel) return false;
            auto sent = std::move(sel).value().send_to(
                Logger{}, std::uint8_t{10});
            return sent.has_value();
        }),
        parley::handler<OuterB>([](auto&& branch_ep) {
            auto got =
                std::move(branch_ep).template recv_from<Client>();
            if (!got) return false;
            auto sel = std::move(got).value().next.select(InnerX{});
            if (!sel) return false;
            auto first = std::move(sel).value().send_to(
                Logger{}, std::uint8_t{20});
            if (!first) return false;
            auto second = std::move(first).value().send_to(
                Logger{}, std::uint8_t{21});
            return second.has_value();
        }));
    return m.has_value() && m.value();
}

bool run_logger(parley::mp_endpoint<g_merge, Logger> ep) {
    auto m = std::move(ep).match(
        parley::handler<InnerX>([](auto&& branch_ep) {
            auto first =
                std::move(branch_ep).template recv_from<Server>();
            if (!first) return false;
            auto outer = std::move(first).value().next.match(
                parley::handler<OuterA>([](auto&&) { return false; }),
                parley::handler<OuterB>([](auto&& outer_ep) {
                    auto second = std::move(outer_ep)
                                      .template recv_from<Server>();
                    return second.has_value() &&
                           second.value().msg == std::uint8_t{21};
                }));
            return outer.has_value() && outer.value();
        }),
        parley::handler<InnerY>([](auto&&) { return false; }));
    return m.has_value() && m.value();
}

}  // namespace

TEST(Regression015, MergedOfferSessionRuns) {
    auto session = parley::make_mp_session<g_merge>();
    bool server_ok = false;
    bool logger_ok = false;
    std::thread server_thread([&] {
        server_ok = run_server(std::move(std::get<1>(session)));
    });
    std::thread logger_thread([&] {
        logger_ok = run_logger(std::move(std::get<2>(session)));
    });
    const bool client_ok = run_client(std::move(std::get<0>(session)));
    server_thread.join();
    logger_thread.join();
    EXPECT_TRUE(client_ok);
    EXPECT_TRUE(server_ok);
    EXPECT_TRUE(logger_ok);
}
