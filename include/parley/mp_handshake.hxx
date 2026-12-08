#pragma once

// Multiparty version handshake.
//
// mp_handshake<G, Role>(transport) exchanges a 32-byte
// hello with every peer role before any session byte:
//
//   offset  size  field
//   0       4     magic "PRLY"
//   4       2     version, u16 LE; high bit set marks a
//                 multiparty hello
//   6       8     global fingerprint, u64 LE
//   14      8     compat fingerprint, u64 LE (0 when no
//                 predecessor is declared)
//   22      2     sender role index, u16 LE
//   24      8     sender local fingerprint, u64 LE
//
// The first 22 bytes share the binary hello layout. A
// binary endpoint reading this hello compares the global
// fingerprint against its dual fingerprint, mismatches,
// and fails with protocol_mismatch; an MP endpoint
// reading a 22-byte binary hello reports truncated_frame
// (expected 32). Cross-kind confusion fails cleanly in
// both directions.
//
// The role index detects miswired channels (a channel
// bound to the wrong role slot). The local fingerprint
// lets the receiver verify the peer's local protocol
// generation directly.
//
// global_predecessor<G> declares the previous generation
// of G. Native acceptance (mp_handshake) requires
// mp_wire_compatible_v<G, global_predecessor_t<G>>,
// checked at compile time: native mixed-generation
// traffic crosses generations on the wire, so shared
// branch labels must carry identical indices.
// global_protocol_version<G> is informational (carried
// in the hello for diagnostics); acceptance is
// fingerprint-based.
//
// Native acceptance, per peer channel (expected peer
// role P):
//   - magic and MP marker present; role index == P's
//     index in the roles list;
//   - peer global fingerprint == global_fingerprint<G>
//     and peer local fingerprint ==
//     local_fingerprint<project_t<G, P>>; or
//   - peer compat fingerprint == global_fingerprint<G>
//     (peer is newer; its predecessor declaration was
//     checked at its compile time); or
//   - peer global fingerprint ==
//     global_fingerprint<global_predecessor_t<G>> and
//     peer local fingerprint ==
//     local_fingerprint<project_t<Pred, P>> (peer is
//     older; native traffic is index-aligned by the
//     wire-compatibility requirement above).
//
// mp_handshake_as<G2, G, Role> declares G on the wire
// with G2 as compat generation and returns an
// mp_endpoint<G, Role> speaking G. It requires
// mp_is_subtype_v<G2, G>, mirroring the binary
// handshake_as contract.
//
// mp_negotiated_handshake<G, Role> negotiates the
// session generation instead of speaking natively: the
// session generation is the highest generation every
// role can speak (each side speaks its own generation
// and its declared predecessor). The result is an
// mp_negotiated_endpoint whose dispatch(visitor) hands
// the visitor an mp_endpoint of the negotiated
// generation, spoken in full. Negotiated generations
// are the width-evolution path: a predecessor that
// widens a choice is served exactly, with no
// wire-compatibility or subtyping requirement between
// generations. The roles lists of G and its predecessor
// must be identical. A peer set with no common
// generation fails with protocol_mismatch.
//
// Helloes are exchanged in roles-list order, one
// send+read per peer. A mismatch returns
// error::protocol_mismatch (expected/observed carry the
// low 32 bits of the expected and received global
// fingerprints) and produces no endpoint; no session
// byte is exchanged. A peer that closes before the
// hello completes yields peer_closed (no byte received)
// or truncated_frame (expected = 32, observed = bytes
// received). The synchronous handshake requires a
// transport that does not report would_block during the
// hello; would_block is reported as transport_error.
// The async handshake (co_mp_handshake) is the
// non-blocking path.
//
// The hello format is part of parley's wire surface.
// One predecessor deep, as in the binary handshake.

#include <array>
#include <cstddef>
#include <cstdint>
#include <type_traits>
#include <utility>
#include <variant>

#include <parley/fingerprint.hxx>
#include <parley/global.hxx>
#include <parley/handshake.hxx>
#include <parley/local.hxx>
#include <parley/match_machinery.hxx>
#include <parley/mp_endpoint.hxx>
#include <parley/mp_fingerprint.hxx>
#include <parley/mp_subtyping.hxx>
#include <parley/mp_transport.hxx>
#include <parley/projection.hxx>
#include <parley/result.hxx>

namespace parley {

template <class G>
struct global_predecessor {
    using type = void;
};

template <class G>
using global_predecessor_t = typename global_predecessor<G>::type;

template <class G>
struct global_protocol_version
    : std::integral_constant<std::uint16_t, 1> {};

template <class G>
inline constexpr std::uint16_t global_protocol_version_v =
    global_protocol_version<G>::value;

namespace detail {

inline constexpr std::size_t mp_hello_size = 32;
inline constexpr std::uint16_t mp_hello_marker = 0x8000;

struct mp_hello {
    std::uint16_t version = 0;
    std::uint64_t global_fp = 0;
    std::uint64_t compat_fp = 0;
    std::uint16_t role_index = 0;
    std::uint64_t local_fp = 0;
};

inline std::array<std::uint8_t, mp_hello_size> encode_mp_hello(
    const mp_hello& h) {
    std::array<std::uint8_t, mp_hello_size> out{};
    out[0] = 'P';
    out[1] = 'R';
    out[2] = 'L';
    out[3] = 'Y';
    store_le16(out.data() + 4,
               static_cast<std::uint16_t>(h.version | mp_hello_marker));
    store_le64(out.data() + 6, h.global_fp);
    store_le64(out.data() + 14, h.compat_fp);
    store_le16(out.data() + 22, h.role_index);
    store_le64(out.data() + 24, h.local_fp);
    return out;
}

inline mp_hello decode_mp_hello(const std::uint8_t* in) {
    mp_hello h;
    h.version = load_le16(in + 4);
    h.global_fp = load_le64(in + 6);
    h.compat_fp = load_le64(in + 14);
    h.role_index = load_le16(in + 22);
    h.local_fp = load_le64(in + 24);
    return h;
}

// Validity for the handshake dispatch: G is a global
// protocol, Role is in its roles list, and every role
// projects. Evaluated without instantiating project_t
// on an invalid protocol.
template <class G, class Roles>
struct all_roles_projectable;

template <class G, class... Rs>
struct all_roles_projectable<G, roles<Rs...>>
    : std::bool_constant<(
          project_impl<typename G::body, Rs, typename G::roles_list>::ok &&
          ...)> {};

template <class G, class Role, class = void>
struct mp_handshake_valid : std::false_type {};

template <class G, class Role>
struct mp_handshake_valid<
    G, Role,
    std::void_t<typename G::roles_list, typename G::body>>
    : std::bool_constant<
          is_global_body_v<typename G::body> &&
          role_in_v<Role, typename G::roles_list> &&
          all_roles_projectable<G, typename G::roles_list>::value> {};

template <class G, class Role>
inline constexpr bool mp_handshake_valid_v =
    mp_handshake_valid<G, Role>::value;

template <class G>
constexpr void check_global_predecessor() {
    if constexpr (!std::is_void_v<global_predecessor_t<G>>) {
        // Native mixed-generation acceptance requires
        // wire compatibility, not mere subtyping:
        // selection indices cross generations.
        assert_mp_wire_compatible<G, global_predecessor_t<G>>();
    }
}

template <class G, class Role>
constexpr mp_hello mp_hello_for() {
    mp_hello h;
    h.version = global_protocol_version_v<G>;
    h.global_fp = global_fingerprint_v<G>;
    if constexpr (!std::is_void_v<global_predecessor_t<G>>) {
        h.compat_fp = global_fingerprint_v<global_predecessor_t<G>>;
    }
    h.role_index = static_cast<std::uint16_t>(
        role_index_v<Role, typename G::roles_list>);
    h.local_fp =
        local_fingerprint_v<project_t<G, Role>, typename G::roles_list>;
    return h;
}

// Whether a peer hello can speak generation Gen in
// full: it declares Gen as its global protocol with a
// matching local fingerprint, or as its compat
// generation.
template <class Gen, class Peer>
constexpr bool mp_peer_speaks(const mp_hello& peer) {
    constexpr std::uint64_t want_global = global_fingerprint_v<Gen>;
    if (peer.global_fp == want_global) {
        return peer.local_fp ==
               local_fingerprint_v<project_t<Gen, Peer>,
                                   typename Gen::roles_list>;
    }
    return peer.compat_fp == want_global;
}

template <class G, class Peer>
constexpr bool accepts_mp_hello(const mp_hello& peer) {
    constexpr std::size_t want_index =
        role_index_v<Peer, typename G::roles_list>;
    if (peer.role_index != want_index) return false;
    if (mp_peer_speaks<G, Peer>(peer)) return true;
    if constexpr (!std::is_void_v<global_predecessor_t<G>>) {
        return mp_peer_speaks<global_predecessor_t<G>, Peer>(peer);
    } else {
        return false;
    }
}

template <class G>
constexpr error_info mp_mismatch_info(const mp_hello& peer) {
    constexpr std::uint64_t want = global_fingerprint_v<G>;
    return error_info{error::protocol_mismatch,
                      static_cast<std::uint32_t>(want & 0xffffffffu),
                      static_cast<std::uint32_t>(peer.global_fp &
                                                 0xffffffffu)};
}

template <class Transport>
result<std::array<std::uint8_t, mp_hello_size>> mp_exchange_hello(
    Transport& transport, std::size_t peer, const mp_hello& mine) {
    const auto bytes = encode_mp_hello(mine);
    if (!transport.send_to(peer, bytes.data(), bytes.size())) {
        return error_info{error::transport_error, 0, 0};
    }
    std::array<std::uint8_t, mp_hello_size> in{};
    std::size_t got = 0;
    while (got < in.size()) {
        const recv_outcome out =
            transport.recv_from(peer, in.data() + got, in.size() - got);
        if (out.status == recv_status::bytes) {
            if (!valid_byte_count(out.bytes, in.size() - got)) {
                return error_info{error::transport_error, 0, 0};
            }
            got += out.bytes;
            continue;
        }
        if (out.status == recv_status::would_block) {
            return error_info{error::transport_error, 0, 0};
        }
        if (out.status == recv_status::closed) {
            if (got == 0) return error_info{error::peer_closed, 0, 0};
            return error_info{error::truncated_frame,
                              static_cast<std::uint32_t>(mp_hello_size),
                              static_cast<std::uint32_t>(got)};
        }
        return error_info{error::transport_error, 0, 0};
    }
    return in;
}

// Validates the fixed hello fields shared by every
// acceptance mode.
template <class G, class Peer>
constexpr bool mp_hello_framing_ok(
    const std::array<std::uint8_t, mp_hello_size>& in,
    const mp_hello& peer) {
    return hello_magic_ok(in.data()) &&
           (peer.version & mp_hello_marker) != 0 &&
           peer.role_index ==
               role_index_v<Peer, typename G::roles_list>;
}

template <class G, class Role, class Transport, class... Rs>
struct mp_handshake_all;

template <class G, class Role, class Transport>
struct mp_handshake_all<G, Role, Transport> {
    static result<void> run(Transport&, const mp_hello&) { return {}; }
};

template <class G, class Role, class Transport, class R, class... Rest>
struct mp_handshake_all<G, Role, Transport, R, Rest...> {
    static result<void> run(Transport& transport, const mp_hello& mine) {
        if constexpr (!std::is_same_v<R, Role>) {
            constexpr std::size_t peer =
                role_index_v<R, typename G::roles_list>;
            auto in = mp_exchange_hello(transport, peer, mine);
            if (!in) return in.error_info();
            const mp_hello peer_hello = decode_mp_hello(in.value().data());
            if (!mp_hello_framing_ok<G, R>(in.value(), peer_hello) ||
                !accepts_mp_hello<G, R>(peer_hello)) {
                return mp_mismatch_info<G>(peer_hello);
            }
        }
        return mp_handshake_all<G, Role, Transport, Rest...>::run(
            transport, mine);
    }
};

template <class G, class Role, class Transport, class Roles>
struct mp_handshake_roles;

template <class G, class Role, class Transport, class... Rs>
struct mp_handshake_roles<G, Role, Transport, roles<Rs...>> {
    static result<void> run(Transport& transport, const mp_hello& mine) {
        return mp_handshake_all<G, Role, Transport, Rs...>::run(transport,
                                                                mine);
    }
};

// Negotiated exchange: collect every peer hello first,
// then settle the generation. speaks_current /
// speaks_pred accumulate the per-peer verdicts.
struct mp_negotiation {
    bool all_current = true;
    bool all_pred = true;
};

template <class G, class Role, class Transport, class... Rs>
struct mp_negotiate_all;

template <class G, class Role, class Transport>
struct mp_negotiate_all<G, Role, Transport> {
    static result<mp_negotiation> run(Transport&, const mp_hello&,
                                      mp_negotiation acc) {
        return acc;
    }
};

template <class G, class Role, class Transport, class R, class... Rest>
struct mp_negotiate_all<G, Role, Transport, R, Rest...> {
    static result<mp_negotiation> run(Transport& transport,
                                      const mp_hello& mine,
                                      mp_negotiation acc) {
        if constexpr (!std::is_same_v<R, Role>) {
            constexpr std::size_t peer =
                role_index_v<R, typename G::roles_list>;
            auto in = mp_exchange_hello(transport, peer, mine);
            if (!in) return in.error_info();
            const mp_hello peer_hello = decode_mp_hello(in.value().data());
            if (!mp_hello_framing_ok<G, R>(in.value(), peer_hello)) {
                return mp_mismatch_info<G>(peer_hello);
            }
            using pred = global_predecessor_t<G>;
            acc.all_current =
                acc.all_current && mp_peer_speaks<G, R>(peer_hello);
            acc.all_pred =
                acc.all_pred && mp_peer_speaks<pred, R>(peer_hello);
            if (!acc.all_current && !acc.all_pred) {
                return mp_mismatch_info<G>(peer_hello);
            }
        }
        return mp_negotiate_all<G, Role, Transport, Rest...>::run(
            transport, mine, acc);
    }
};

template <class G, class Role, class Transport, class Roles>
struct mp_negotiate_roles;

template <class G, class Role, class Transport, class... Rs>
struct mp_negotiate_roles<G, Role, Transport, roles<Rs...>> {
    static result<mp_negotiation> run(Transport& transport,
                                      const mp_hello& mine) {
        return mp_negotiate_all<G, Role, Transport, Rs...>::run(
            transport, mine, mp_negotiation{});
    }
};

// Handshake implementations dispatch on protocol
// validity so that an invalid protocol reaches the
// handshake diagnostic without instantiating an
// endpoint over the invalid type.
template <class G, class Role, class Transport, std::size_t MaxFrame,
          bool Valid>
struct mp_handshake_impl;

template <class G, class Role, class Transport, std::size_t MaxFrame>
struct mp_handshake_impl<G, Role, Transport, MaxFrame, true> {
    using endpoint_type = mp_endpoint<G, Role, Transport, MaxFrame>;

    static result<endpoint_type> run(Transport transport) {
        check_global_predecessor<G>();
        Transport& t = transport;
        auto checked = mp_handshake_roles<G, Role, Transport,
                                          typename G::roles_list>::run(
            t, mp_hello_for<G, Role>());
        if (!checked) return checked.error_info();
        return endpoint_type(std::move(t));
    }
};

template <class G, class Role, class Transport, std::size_t MaxFrame>
struct mp_handshake_impl<G, Role, Transport, MaxFrame, false> {
    static_assert(
        mp_handshake_valid_v<G, Role>,
        "parley: mp_handshake<G, Role> requires a projectable "
        "global protocol with Role in its roles list");

    using endpoint_type =
        mp_endpoint<global<roles<Role>, gend>, Role, Transport, MaxFrame>;

    static result<endpoint_type> run(Transport) {
        return error_info{error::transport_error, 0, 0};
    }
};

template <class G2, class G, class Role, class Transport,
          std::size_t MaxFrame, bool Valid>
struct mp_handshake_as_impl;

template <class G2, class G, class Role, class Transport,
          std::size_t MaxFrame>
struct mp_handshake_as_impl<G2, G, Role, Transport, MaxFrame, true> {
    using endpoint_type = mp_endpoint<G, Role, Transport, MaxFrame>;

    static result<endpoint_type> run(Transport transport) {
        assert_mp_subtype<G2, G>();
        Transport& t = transport;
        mp_hello mine;
        mine.version = global_protocol_version_v<G>;
        mine.global_fp = global_fingerprint_v<G>;
        mine.compat_fp = global_fingerprint_v<G2>;
        mine.role_index = static_cast<std::uint16_t>(
            role_index_v<Role, typename G::roles_list>);
        mine.local_fp =
            local_fingerprint_v<project_t<G, Role>, typename G::roles_list>;
        auto checked = mp_handshake_roles<G, Role, Transport,
                                          typename G::roles_list>::run(
            t, mine);
        if (!checked) return checked.error_info();
        return endpoint_type(std::move(t));
    }
};

template <class G2, class G, class Role, class Transport,
          std::size_t MaxFrame>
struct mp_handshake_as_impl<G2, G, Role, Transport, MaxFrame, false> {
    static_assert(
        mp_handshake_valid_v<G, Role> && mp_handshake_valid_v<G2, Role>,
        "parley: mp_handshake_as<G2, G, Role> requires projectable "
        "global protocols with Role in their roles lists");

    using endpoint_type =
        mp_endpoint<global<roles<Role>, gend>, Role, Transport, MaxFrame>;

    static result<endpoint_type> run(Transport) {
        return error_info{error::transport_error, 0, 0};
    }
};

}  // namespace detail

// The endpoint produced by a negotiated handshake: an
// mp_endpoint of the negotiated generation. dispatch
// hands the endpoint to a visitor; the visitor must
// return the same type for both generations.
template <class G, class Role, class Transport = mp_channel,
          std::size_t MaxFrame = default_max_frame>
class mp_negotiated_endpoint {
    using pred = global_predecessor_t<G>;

    static_assert(!std::is_void_v<pred>,
                  "parley: mp_negotiated_endpoint requires a "
                  "global_predecessor declaration; use mp_handshake "
                  "for single-generation sessions");
    static_assert(std::is_void_v<pred> ||
                      std::is_same_v<typename G::roles_list,
                                     typename pred::roles_list>,
                  "parley: negotiated generations require identical "
                  "roles lists");

    static constexpr bool usable = !std::is_void_v<pred>;

public:
    using global_protocol = G;
    using predecessor_protocol = pred;
    using role = Role;
    using transport_type = Transport;
    static constexpr std::size_t max_frame = MaxFrame;

    using current_endpoint =
        std::conditional_t<usable,
                           mp_endpoint<G, Role, Transport, MaxFrame>,
                           mp_endpoint<G, Role, Transport, MaxFrame>>;
    using predecessor_endpoint = std::conditional_t<
        usable, mp_endpoint<pred, Role, Transport, MaxFrame>,
        mp_endpoint<G, Role, Transport, MaxFrame>>;

    explicit mp_negotiated_endpoint(current_endpoint ep)
        : state_(std::move(ep)) {}
    explicit mp_negotiated_endpoint(predecessor_endpoint ep)
        : state_(std::move(ep)) {}

    mp_negotiated_endpoint(mp_negotiated_endpoint&&) = default;
    mp_negotiated_endpoint& operator=(mp_negotiated_endpoint&&) = default;
    mp_negotiated_endpoint(const mp_negotiated_endpoint&) = delete;
    mp_negotiated_endpoint& operator=(const mp_negotiated_endpoint&) =
        delete;
    ~mp_negotiated_endpoint() = default;

    negotiated_generation generation() const noexcept {
        return std::holds_alternative<current_endpoint>(state_)
                   ? negotiated_generation::current
                   : negotiated_generation::predecessor;
    }

    bool alive() const noexcept {
        return std::visit(
            [](const auto& ep) { return ep.alive(); }, state_);
    }

    template <class Visitor>
    auto dispatch(Visitor&& visitor) && -> detail::call_result_t<
        Visitor&, current_endpoint&&> {
        using current_result =
            detail::call_result_t<Visitor&, current_endpoint&&>;
        using pred_result =
            detail::call_result_t<Visitor&, predecessor_endpoint&&>;
        static_assert(std::is_same_v<current_result, pred_result>,
                      "parley: negotiated dispatch visitor must "
                      "return the same type for both generations");
        if (std::holds_alternative<current_endpoint>(state_)) {
            return visitor(
                std::move(std::get<current_endpoint>(state_)));
        }
        return visitor(
            std::move(std::get<predecessor_endpoint>(state_)));
    }

private:
    std::variant<current_endpoint, predecessor_endpoint> state_;
};

namespace detail {

template <class G, class Role, class Transport, std::size_t MaxFrame,
          bool Valid>
struct mp_negotiated_impl;

template <class G, class Role, class Transport, std::size_t MaxFrame>
struct mp_negotiated_impl<G, Role, Transport, MaxFrame, true> {
    using endpoint_type =
        mp_negotiated_endpoint<G, Role, Transport, MaxFrame>;

    static result<endpoint_type> run(Transport transport) {
        using pred = global_predecessor_t<G>;
        static_assert(!std::is_void_v<pred>,
                      "parley: mp_negotiated_handshake requires a "
                      "global_predecessor declaration; use "
                      "mp_handshake for single-generation sessions");
        static_assert(std::is_same_v<typename G::roles_list,
                                     typename pred::roles_list>,
                      "parley: negotiated generations require "
                      "identical roles lists");
        Transport& t = transport;
        auto negotiated = mp_negotiate_roles<G, Role, Transport,
                                             typename G::roles_list>::run(
            t, mp_hello_for<G, Role>());
        if (!negotiated) return negotiated.error_info();
        if (negotiated.value().all_current) {
            return endpoint_type(typename endpoint_type::current_endpoint(
                std::move(t)));
        }
        return endpoint_type(
            typename endpoint_type::predecessor_endpoint(std::move(t)));
    }
};

template <class G, class Role, class Transport, std::size_t MaxFrame>
struct mp_negotiated_impl<G, Role, Transport, MaxFrame, false> {
    static_assert(
        mp_handshake_valid_v<G, Role>,
        "parley: mp_negotiated_handshake<G, Role> requires a "
        "projectable global protocol with Role in its roles list");
    static_assert(!mp_handshake_valid_v<G, Role> ||
                      !std::is_void_v<global_predecessor_t<G>>,
                  "parley: mp_negotiated_handshake requires a "
                  "global_predecessor declaration; use "
                  "mp_handshake for single-generation sessions");

    using endpoint_type =
        mp_endpoint<global<roles<Role>, gend>, Role, Transport, MaxFrame>;

    static result<endpoint_type> run(Transport) {
        return error_info{error::transport_error, 0, 0};
    }
};

}  // namespace detail

template <class G, class Role, std::size_t MaxFrame = default_max_frame,
          class Transport>
auto mp_handshake(Transport&& transport) -> result<typename detail::
    mp_handshake_impl<G, Role, std::decay_t<Transport>, MaxFrame,
                      detail::mp_handshake_valid_v<G, Role>>::
        endpoint_type> {
    using impl = detail::mp_handshake_impl<
        G, Role, std::decay_t<Transport>, MaxFrame,
        detail::mp_handshake_valid_v<G, Role>>;
    return impl::run(std::forward<Transport>(transport));
}

template <class G2, class G, class Role,
          std::size_t MaxFrame = default_max_frame, class Transport>
auto mp_handshake_as(Transport&& transport) -> result<typename detail::
    mp_handshake_as_impl<G2, G, Role, std::decay_t<Transport>, MaxFrame,
                         detail::mp_handshake_valid_v<G, Role> &&
                             detail::mp_handshake_valid_v<G2, Role>>::
        endpoint_type> {
    using impl = detail::mp_handshake_as_impl<
        G2, G, Role, std::decay_t<Transport>, MaxFrame,
        detail::mp_handshake_valid_v<G, Role> &&
            detail::mp_handshake_valid_v<G2, Role>>;
    return impl::run(std::forward<Transport>(transport));
}

template <class G, class Role, std::size_t MaxFrame = default_max_frame,
          class Transport>
auto mp_negotiated_handshake(Transport&& transport)
    -> result<typename detail::mp_negotiated_impl<
        G, Role, std::decay_t<Transport>, MaxFrame,
        detail::mp_handshake_valid_v<G, Role> &&
            !std::is_void_v<global_predecessor_t<G>>>::endpoint_type> {
    using impl = detail::mp_negotiated_impl<
        G, Role, std::decay_t<Transport>, MaxFrame,
        detail::mp_handshake_valid_v<G, Role> &&
            !std::is_void_v<global_predecessor_t<G>>>;
    return impl::run(std::forward<Transport>(transport));
}

}  // namespace parley
