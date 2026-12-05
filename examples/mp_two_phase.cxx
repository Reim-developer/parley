// Two-phase commit: a Coordinator asks two participants
// to prepare, collects their votes, then selects Commit
// or Abort and notifies both. The participants' local
// protocols merge the two branches without a selection
// frame: the Decision message itself carries the outcome.
// Each role runs on its own thread over the in-memory
// hub, sequenced with mp_flow chains.

#include <parley/parley.hxx>

#include <cstdio>
#include <string>
#include <thread>

namespace {

struct Coordinator {};
struct ParticipantA {};
struct ParticipantB {};

struct Commit {};
struct Abort {};

struct Prepare {
    std::uint32_t txid;
};
struct Vote {
    std::uint32_t txid;
    bool yes;
};
struct Decision {
    std::uint32_t txid;
    bool committed;
};
struct Ack {
    std::uint32_t txid;
};

using two_phase = parley::global<
    parley::roles<Coordinator, ParticipantA, ParticipantB>,
    parley::gseq<
        parley::gmsg<Coordinator, ParticipantA, Prepare>,
        parley::gmsg<Coordinator, ParticipantB, Prepare>,
        parley::gmsg<ParticipantA, Coordinator, Vote>,
        parley::gmsg<ParticipantB, Coordinator, Vote>,
        parley::gchoice<
            Coordinator,
            parley::gbranch<Commit,
                            parley::gseq<parley::gmsg<Coordinator,
                                                      ParticipantA,
                                                      Decision>,
                                         parley::gmsg<Coordinator,
                                                      ParticipantB,
                                                      Decision>,
                                         parley::gmsg<ParticipantA,
                                                      Coordinator, Ack>,
                                         parley::gmsg<ParticipantB,
                                                      Coordinator, Ack>>>,
            parley::gbranch<Abort,
                            parley::gseq<parley::gmsg<Coordinator,
                                                      ParticipantA,
                                                      Decision>,
                                         parley::gmsg<Coordinator,
                                                      ParticipantB,
                                                      Decision>,
                                         parley::gmsg<ParticipantA,
                                                      Coordinator, Ack>,
                                         parley::gmsg<ParticipantB,
                                                      Coordinator, Ack>>>>>>;

using coordinator_ep = parley::mp_endpoint<two_phase, Coordinator>;
using participant_a_ep = parley::mp_endpoint<two_phase, ParticipantA>;
using participant_b_ep = parley::mp_endpoint<two_phase, ParticipantB>;

}  // namespace

template <>
struct parley::codec<Prepare>
    : parley::struct_codec<Prepare, &Prepare::txid> {};

template <>
struct parley::codec<Vote>
    : parley::struct_codec<Vote, &Vote::txid, &Vote::yes> {};

template <>
struct parley::codec<Decision>
    : parley::struct_codec<Decision, &Decision::txid,
                           &Decision::committed> {};

template <>
struct parley::codec<Ack> : parley::struct_codec<Ack, &Ack::txid> {};

namespace {

template <class Ep>
parley::result<int> run_participant(Ep ep, const char* name, bool vote) {
    return parley::mp_flow(std::move(ep))
        .recv_then(Coordinator{}, [name, vote](auto&& got) {
            std::printf("%s: prepare %u, voting %s\n", name, got.msg.txid,
                        vote ? "yes" : "no");
            return parley::mp_flow(std::move(got.next))
                .send_to(Coordinator{}, Vote{got.msg.txid, vote})
                .recv_from(Coordinator{});
        })
        .to_result()
        .and_then([name](auto&& decision) -> parley::result<int> {
            std::printf("%s: decision committed=%d\n", name,
                        decision.msg.committed ? 1 : 0);
            const bool committed = decision.msg.committed;
            return parley::mp_flow(std::move(decision.next))
                .send_to(Coordinator{}, Ack{decision.msg.txid})
                .done()
                .transform([committed](auto&&) {
                    return committed ? 1 : 0;
                });
        });
}

parley::result<int> run_coordinator(coordinator_ep ep) {
    return parley::mp_flow(std::move(ep))
        .send_to(ParticipantA{}, Prepare{5})
        .send_to(ParticipantB{}, Prepare{5})
        .recv_from(ParticipantA{})
        .to_result()
        .and_then([](auto&& v1) -> parley::result<int> {
            return parley::mp_flow(std::move(v1.next))
                .recv_from(ParticipantB{})
                .to_result()
                .and_then([v1_yes = v1.msg.yes](auto&& v2)
                              -> parley::result<int> {
                    std::printf("coordinator: votes %d %d\n",
                                v1_yes ? 1 : 0, v2.msg.yes ? 1 : 0);
                    const bool commit = v1_yes && v2.msg.yes;
                    auto finish = [commit](auto&& sel) {
                        return parley::mp_flow(std::move(sel))
                            .send_to(ParticipantA{}, Decision{5, commit})
                            .send_to(ParticipantB{}, Decision{5, commit})
                            .recv_then(ParticipantA{}, [](auto&& a1) {
                                return parley::mp_flow(std::move(a1.next))
                                    .recv_from(ParticipantB{});
                            })
                            .to_result();
                    };
                    if (commit) {
                        return parley::mp_flow(std::move(v2.next))
                            .select(Commit{})
                            .done()
                            .and_then(finish)
                            .transform([](auto&&) { return 1; });
                    }
                    return parley::mp_flow(std::move(v2.next))
                        .select(Abort{})
                        .done()
                        .and_then(finish)
                        .transform([](auto&&) { return 0; });
                });
        });
}

}  // namespace

int main() {
    auto session = parley::make_mp_session<two_phase>();
    parley::result<int> coord_r = parley::error::invalid_state;
    parley::result<int> a_r = parley::error::invalid_state;
    parley::result<int> b_r = parley::error::invalid_state;
    std::thread t_coord([&] {
        coord_r = run_coordinator(std::move(std::get<0>(session)));
    });
    std::thread t_a([&] {
        a_r = run_participant(std::move(std::get<1>(session)), "A", true);
    });
    std::thread t_b([&] {
        b_r = run_participant(std::move(std::get<2>(session)), "B", true);
    });
    t_coord.join();
    t_a.join();
    t_b.join();
    if (!coord_r || !a_r || !b_r) {
        std::printf("failed: %s %s %s\n", parley::to_string(coord_r.error()),
                    parley::to_string(a_r.error()),
                    parley::to_string(b_r.error()));
        return 1;
    }
    std::printf("done: committed=%d\n", coord_r.value());
    return coord_r.value() == 1 && a_r.value() == 1 && b_r.value() == 1
               ? 0
               : 1;
}
