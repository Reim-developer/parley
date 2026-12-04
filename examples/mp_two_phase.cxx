// Two-phase commit: a Coordinator asks two participants
// to prepare, collects their votes, then selects Commit
// or Abort and notifies both. The participants' local
// protocols merge the two branches without a selection
// frame: the Decision message itself carries the outcome.
// Each role runs on its own thread over the in-memory
// hub.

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
    auto prepare = std::move(ep).template recv_from<Coordinator>();
    if (!prepare) return prepare.error_info();
    std::printf("%s: prepare %u, voting %s\n", name,
                prepare.value().msg.txid, vote ? "yes" : "no");
    auto voted = std::move(prepare).value().next.template send_to<
        Coordinator>(Vote{prepare.value().msg.txid, vote});
    if (!voted) return voted.error_info();
    auto decision = std::move(voted).value().template recv_from<
        Coordinator>();
    if (!decision) return decision.error_info();
    std::printf("%s: decision committed=%d\n", name,
                decision.value().msg.committed ? 1 : 0);
    auto acked = std::move(decision).value().next.template send_to<
        Coordinator>(Ack{decision.value().msg.txid});
    if (!acked) return acked.error_info();
    return decision.value().msg.committed ? 1 : 0;
}

parley::result<int> run_coordinator(coordinator_ep ep) {
    auto p1 = std::move(ep).send_to<ParticipantA>(Prepare{5});
    if (!p1) return p1.error_info();
    auto p2 = std::move(p1).value().send_to<ParticipantB>(Prepare{5});
    if (!p2) return p2.error_info();
    auto v1 = std::move(p2).value().recv_from<ParticipantA>();
    if (!v1) return v1.error_info();
    auto v2 = std::move(v1).value().next.recv_from<ParticipantB>();
    if (!v2) return v2.error_info();
    std::printf("coordinator: votes %d %d\n", v1.value().msg.yes ? 1 : 0,
                v2.value().msg.yes ? 1 : 0);
    const bool commit = v1.value().msg.yes && v2.value().msg.yes;
    if (commit) {
        auto sel = std::move(v2).value().next.select<Commit>();
        if (!sel) return sel.error_info();
        auto d1 = std::move(sel).value().send_to<ParticipantA>(
            Decision{5, true});
        if (!d1) return d1.error_info();
        auto d2 = std::move(d1).value().send_to<ParticipantB>(
            Decision{5, true});
        if (!d2) return d2.error_info();
        auto a1 = std::move(d2).value().recv_from<ParticipantA>();
        if (!a1) return a1.error_info();
        auto a2 = std::move(a1).value().next.recv_from<ParticipantB>();
        if (!a2) return a2.error_info();
        return 1;
    }
    auto sel = std::move(v2).value().next.select<Abort>();
    if (!sel) return sel.error_info();
    auto d1 = std::move(sel).value().send_to<ParticipantA>(
        Decision{5, false});
    if (!d1) return d1.error_info();
    auto d2 = std::move(d1).value().send_to<ParticipantB>(
        Decision{5, false});
    if (!d2) return d2.error_info();
    auto a1 = std::move(d2).value().recv_from<ParticipantA>();
    if (!a1) return a1.error_info();
    auto a2 = std::move(a1).value().next.recv_from<ParticipantB>();
    if (!a2) return a2.error_info();
    return 0;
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
