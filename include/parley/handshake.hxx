#pragma once

// Version handshake.
//
// handshake<P>(transport) exchanges a 22-byte hello with
// the peer before any session byte, verifies protocol
// compatibility, and returns an endpoint<P> on success:
//
//   offset  size  field
//   0       4     magic "PRLY"
//   4       2     protocol version, u16 little-endian
//   6       8     protocol fingerprint, u64 little-endian
//   14      8     compat fingerprint, u64 little-endian
//                 (0 when the protocol declares no
//                 predecessor)
//
// Each side sends its hello, then reads the peer's.
// Acceptance: the peer's fingerprint or compat
// fingerprint equals protocol_fingerprint_v<dual_t<Q>>
// for Q the local protocol or its declared predecessor.
// The older side of a version skew needs no knowledge of
// the newer protocol: the newer side's compat fingerprint
// names the older protocol, and the newer side accepts
// the older peer through its predecessor declaration.
//
// predecessor<P> declares the previous generation of P.
// P must be a subtype of its predecessor; the declaration
// is checked at compile time. protocol_version<P> is
// informational (carried in the hello for diagnostics);
// acceptance is fingerprint-based.
//
// handshake_as<P, Q>(transport) declares Q on the wire
// with P as its compat protocol and returns an
// endpoint<Q>. It requires is_subtype_v<P, Q> and accepts
// peers speaking dual_t<Q> (including newer peers whose
// predecessor is dual_t<Q>). Session-start coercion
// through the handshake needs subtyping only, not wire
// compatibility: every branch index on the wire is Q's
// from the first byte.
//
// A server serving two client generations with
// generation-specific behavior runs the handshake for
// the older server protocol: handshake<dual_t<C1>>
// accepts C1 clients exactly and C2 clients (predecessor
// C1) through their compat fingerprint, speaking
// dual_t<C1> to both. Speaking the newer protocol to
// newer clients while accepting older ones requires
// dispatching on the negotiated generation, which this
// version does not provide.
//
// Failure behavior: a mismatch returns
// error::protocol_mismatch (expected/observed carry the
// low 32 bits of the expected and received fingerprints)
// and produces no endpoint; no session byte is exchanged.
// A peer that closes before the hello completes yields
// peer_closed (no byte received) or truncated_frame
// (expected = 22, observed = bytes received). Bad magic
// yields protocol_mismatch. The synchronous handshake
// requires a transport that does not report would_block
// during the 22-byte hello; would_block is reported as
// transport_error because a partial hello cannot be
// resumed. The async handshake (co_handshake) is the
// non-blocking path.
//
// The hello format is part of parley's wire surface.
// One predecessor deep: multi-generation skew is handled
// by upgrading the oldest side or by declaring the
// oldest supported generation as the predecessor when
// the subtype chain permits (subtyping is transitive).

#include <array>
#include <cstddef>
#include <cstdint>
#include <type_traits>

#include <parley/endpoint.hxx>
#include <parley/fingerprint.hxx>
#include <parley/framing.hxx>
#include <parley/protocol.hxx>
#include <parley/result.hxx>
#include <parley/subtyping.hxx>

namespace parley {

// The generation a negotiated handshake settled on:
// the current protocol, or its declared predecessor
// spoken in full.
enum class negotiated_generation { current, predecessor };

template <class P>
struct protocol_version : std::integral_constant<std::uint16_t, 1> {};

template <class P>
inline constexpr std::uint16_t protocol_version_v =
    protocol_version<P>::value;

template <class P>
struct predecessor {
    using type = void;
};

template <class P>
using predecessor_t = typename predecessor<P>::type;

namespace detail {

inline constexpr std::size_t hello_size = 22;

struct hello {
    std::uint16_t version = 0;
    std::uint64_t fingerprint = 0;
    std::uint64_t compat = 0;
};

inline void store_le16(std::uint8_t* out, std::uint16_t v) {
    out[0] = static_cast<std::uint8_t>(v & 0xff);
    out[1] = static_cast<std::uint8_t>((v >> 8) & 0xff);
}

inline void store_le64(std::uint8_t* out, std::uint64_t v) {
    for (int i = 0; i < 8; ++i) {
        out[i] = static_cast<std::uint8_t>(v & 0xff);
        v >>= 8;
    }
}

inline std::uint16_t load_le16(const std::uint8_t* in) {
    return static_cast<std::uint16_t>(in[0] |
                                      (static_cast<std::uint16_t>(in[1]) << 8));
}

inline std::uint64_t load_le64(const std::uint8_t* in) {
    std::uint64_t v = 0;
    for (int i = 7; i >= 0; --i) {
        v = (v << 8) | in[i];
    }
    return v;
}

inline std::array<std::uint8_t, hello_size> encode_hello(const hello& h) {
    std::array<std::uint8_t, hello_size> out{};
    out[0] = 'P';
    out[1] = 'R';
    out[2] = 'L';
    out[3] = 'Y';
    store_le16(out.data() + 4, h.version);
    store_le64(out.data() + 6, h.fingerprint);
    store_le64(out.data() + 14, h.compat);
    return out;
}

inline bool hello_magic_ok(const std::uint8_t* in) {
    return in[0] == 'P' && in[1] == 'R' && in[2] == 'L' && in[3] == 'Y';
}

inline hello decode_hello(const std::uint8_t* in) {
    hello h;
    h.version = load_le16(in + 4);
    h.fingerprint = load_le64(in + 6);
    h.compat = load_le64(in + 14);
    return h;
}

template <class P>
constexpr void check_predecessor() {
    if constexpr (!std::is_void_v<predecessor_t<P>>) {
        assert_subtype<P, predecessor_t<P>>();
    }
}

template <class P>
constexpr hello hello_for() {
    check_predecessor<P>();
    hello h;
    h.version = protocol_version_v<P>;
    h.fingerprint = protocol_fingerprint_v<P>;
    if constexpr (!std::is_void_v<predecessor_t<P>>) {
        h.compat = protocol_fingerprint_v<predecessor_t<P>>;
    }
    return h;
}

// Accepts a peer hello for local protocol Q whose compat
// generation is Pred (void for none): the peer's
// fingerprint or compat fingerprint must name dual_t<Q>
// or dual_t<Pred>.
template <class Q, class Pred>
constexpr bool accepts_hello(const hello& peer) {
    constexpr std::uint64_t want = protocol_fingerprint_v<dual_t<Q>>;
    if (peer.fingerprint == want || peer.compat == want) return true;
    if constexpr (!std::is_void_v<Pred>) {
        constexpr std::uint64_t want_pred =
            protocol_fingerprint_v<dual_t<Pred>>;
        return peer.fingerprint == want_pred || peer.compat == want_pred;
    } else {
        return false;
    }
}

template <class Q>
constexpr error_info mismatch_info(const hello& peer) {
    constexpr std::uint64_t want = protocol_fingerprint_v<dual_t<Q>>;
    return error_info{error::protocol_mismatch,
                      static_cast<std::uint32_t>(want & 0xffffffffu),
                      static_cast<std::uint32_t>(peer.fingerprint &
                                                 0xffffffffu)};
}

template <class Transport>
result<std::array<std::uint8_t, hello_size>> exchange_hello(
    Transport& transport, const hello& mine) {
    const auto bytes = encode_hello(mine);
    const auto sent = write_all(transport, bytes.data(), bytes.size());
    if (!sent) return sent.error_info();
    std::array<std::uint8_t, hello_size> in{};
    std::size_t got = 0;
    const auto read =
        read_exact(transport, in.data(), in.size(), got, true);
    if (!read) {
        const error_info info = read.error_info();
        if (info.code == error::would_block) {
            return error_info{error::transport_error, 0, 0};
        }
        if (info.code == error::truncated_frame) {
            return error_info{error::truncated_frame,
                              static_cast<std::uint32_t>(hello_size),
                              static_cast<std::uint32_t>(got)};
        }
        return info;
    }
    return in;
}

template <class Q, class Pred>
result<hello> check_peer_hello(
    const std::array<std::uint8_t, hello_size>& in) {
    const hello peer = decode_hello(in.data());
    if (!hello_magic_ok(in.data())) return mismatch_info<Q>(peer);
    if (!accepts_hello<Q, Pred>(peer)) return mismatch_info<Q>(peer);
    return peer;
}

// Handshake implementations dispatch on protocol
// validity so that an invalid protocol reaches the
// handshake diagnostic without instantiating an
// endpoint over the invalid type. The invalid
// specializations name endpoint<end, ...> only as a
// harmless fallback return type.
template <class P, class Transport, std::size_t MaxFrame, bool Valid>
struct handshake_impl;

template <class P, class Transport, std::size_t MaxFrame>
struct handshake_impl<P, Transport, MaxFrame, true> {
    using endpoint_type = endpoint<P, Transport, MaxFrame>;

    static result<endpoint_type> run(Transport transport) {
        check_predecessor<P>();
        Transport& t = transport;
        auto in = exchange_hello(t, hello_for<P>());
        if (!in) return in.error_info();
        auto peer = check_peer_hello<P, predecessor_t<P>>(in.value());
        if (!peer) return peer.error_info();
        return endpoint_type(std::move(t));
    }
};

template <class P, class Transport, std::size_t MaxFrame>
struct handshake_impl<P, Transport, MaxFrame, false> {
    static_assert(is_protocol_v<P>,
                  "parley: handshake<P> requires a protocol type");
    static_assert(vars_bound_v<P>,
                  "parley: protocol has an unbound var; every var<L> "
                  "must appear inside a rec<L, ...>");

    using endpoint_type = endpoint<end, Transport, MaxFrame>;

    static result<endpoint_type> run(Transport) {
        return error_info{error::transport_error, 0, 0};
    }
};

template <class P, class Q, class Transport, std::size_t MaxFrame,
          bool Valid>
struct handshake_as_impl;

template <class P, class Q, class Transport, std::size_t MaxFrame>
struct handshake_as_impl<P, Q, Transport, MaxFrame, true> {
    using endpoint_type = endpoint<Q, Transport, MaxFrame>;

    static result<endpoint_type> run(Transport transport) {
        assert_subtype<P, Q>();
        Transport& t = transport;
        hello mine;
        mine.version = protocol_version_v<Q>;
        mine.fingerprint = protocol_fingerprint_v<Q>;
        mine.compat = protocol_fingerprint_v<P>;
        auto in = exchange_hello(t, mine);
        if (!in) return in.error_info();
        auto peer = check_peer_hello<Q, void>(in.value());
        if (!peer) return peer.error_info();
        return endpoint_type(std::move(t));
    }
};

template <class P, class Q, class Transport, std::size_t MaxFrame>
struct handshake_as_impl<P, Q, Transport, MaxFrame, false> {
    static_assert(is_protocol_v<P> && is_protocol_v<Q>,
                  "parley: handshake_as<P, Q> requires protocol types");
    static_assert(vars_bound_v<Q>,
                  "parley: protocol has an unbound var; every var<L> "
                  "must appear inside a rec<L, ...>");

    using endpoint_type = endpoint<end, Transport, MaxFrame>;

    static result<endpoint_type> run(Transport) {
        return error_info{error::transport_error, 0, 0};
    }
};

}  // namespace detail

template <class P, std::size_t MaxFrame = default_max_frame,
          class Transport>
auto handshake(Transport&& transport) -> result<typename detail::
    handshake_impl<P, std::decay_t<Transport>, MaxFrame,
                   detail::is_protocol_v<P> &&
                       detail::vars_bound_v<P>>::endpoint_type> {
    using impl = detail::handshake_impl<
        P, std::decay_t<Transport>, MaxFrame,
        detail::is_protocol_v<P> && detail::vars_bound_v<P>>;
    return impl::run(std::forward<Transport>(transport));
}

template <class P, class Q, std::size_t MaxFrame = default_max_frame,
          class Transport>
auto handshake_as(Transport&& transport) -> result<typename detail::
    handshake_as_impl<P, Q, std::decay_t<Transport>, MaxFrame,
                      detail::is_protocol_v<P> &&
                          detail::is_protocol_v<Q> &&
                          detail::vars_bound_v<Q>>::endpoint_type> {
    using impl = detail::handshake_as_impl<
        P, Q, std::decay_t<Transport>, MaxFrame,
        detail::is_protocol_v<P> && detail::is_protocol_v<Q> &&
            detail::vars_bound_v<Q>>;
    return impl::run(std::forward<Transport>(transport));
}

}  // namespace parley
