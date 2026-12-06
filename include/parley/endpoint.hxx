#pragma once

// endpoint<P, Transport>: one side of a session.
//
// The endpoint's type is its protocol state. Every operation
// consumes the endpoint (it is move-only and its operations
// are &&-qualified) and returns the endpoint in the next
// state:
//
//     auto r1 = std::move(ep).send(Auth{"reim"});
//     if (!r1) { /* runtime failure: r1.error() */ }
//     auto ep2 = std::move(r1).value();
//
// Operations the protocol does not allow at the current
// state do not compile, with a diagnostic naming the
// expected operation. Runtime failures (broken transport,
// truncated frame, peer speaking another protocol) return
// parley::result with an error value; a failed operation
// consumes the endpoint, because the byte stream's state is
// no longer known. Using a consumed endpoint again returns
// error::invalid_state at runtime, never undefined behavior.
//
// One exception: when a non-blocking transport reports
// would_block during recv/offer, the operation returns
// error::would_block and the endpoint is NOT consumed —
// no byte was lost and the protocol state is unchanged, so
// the same operation may be retried on the same endpoint
// object. Partial frame data is retained across the retry.
// A sender-side frame-limit failure (error::frame_too_large
// from send/send_to, where the encoded payload exceeds
// MaxFrame) is likewise non-consuming: the check fires
// before any byte is written, so the send may be retried
// with a smaller payload. A frame_too_large reported for
// a received frame remains consuming.
//
// Transport requirements (checked at compile time):
//     bool send_bytes(const std::uint8_t*, std::size_t);
//     parley::recv_outcome recv_bytes(std::uint8_t*, std::size_t);
// See transport.hxx for the exact contract and framing.

#include <cstddef>
#include <cstdint>
#include <type_traits>
#include <utility>
#include <variant>

#include <parley/codec.hxx>
#include <parley/protocol.hxx>
#include <parley/subtyping.hxx>
#include <parley/outcome.hxx>
#include <parley/result.hxx>
#include <parley/framing.hxx>
#include <parley/match_machinery.hxx>

namespace parley {

template <class P, class Transport,
          std::size_t MaxFrame = default_max_frame>
class endpoint;

// One alternative of an offer: the branch the peer chose,
// carrying the endpoint continued as that branch.
template <class Label, class Endpoint>
struct offered {
    using label = Label;
    Endpoint endpoint;
};

// The value of a successful recv: the message and the
// endpoint in the next protocol state. Structured bindings
// work: auto [msg, next] = std::move(r).value();
template <class Msg, class Endpoint>
struct received {
    Msg msg;
    Endpoint next;
};

// A branch handler for match(), tagged with its label:
//
//     ep.match(parley::handler<Query>([](auto&& ep) { ... }),
//              parley::handler<Quit>([](auto&& ep) { ... }));
//
// The function receives the branch endpoint directly.
// Coverage is checked at compile time exactly as with a
// single visitor.
namespace detail {

// The handler's return type, formed only when the label
// matches: forming invoke_result_t for a non-matching
// branch would instantiate the handler body with the wrong
// branch endpoint.
template <class F, class Offered, bool Match>
struct handler_result {
    using type = void;
};

template <class F, class Offered>
struct handler_result<F, Offered, true> {
    using type = detail::call_result_t<
        F&, decltype(std::move(std::declval<Offered&&>().endpoint))>;
};

}  // namespace detail

template <class Label, class F>
struct tagged_handler {
    F fn;

    // Accepts the offer alternative whose label matches,
    // for both binary (offered) and multiparty
    // (mp_offered) endpoints.
    template <class Offered>
    auto operator()(Offered&& alt) -> std::enable_if_t<
        std::is_same_v<typename std::decay_t<Offered>::label, Label>,
        typename detail::handler_result<
            F, Offered,
            std::is_same_v<typename std::decay_t<Offered>::label,
                           Label>>::type> {
        return fn(std::move(alt.endpoint));
    }
};

template <class Label, class F>
tagged_handler<Label, std::decay_t<F>> handler(F&& f) {
    return tagged_handler<Label, std::decay_t<F>>{std::forward<F>(f)};
}

namespace detail {

// Transport shape detection (C++17-friendly; the C++20
// concept below mirrors it).
template <class T, class = void>
struct transport_shape : std::false_type {};

template <class T>
struct transport_shape<
    T, std::void_t<decltype(std::declval<T&>().send_bytes(
                       std::declval<const std::uint8_t*>(),
                       std::declval<std::size_t>())),
                   decltype(std::declval<T&>().recv_bytes(
                       std::declval<std::uint8_t*>(),
                       std::declval<std::size_t>()))>>
    : std::bool_constant<
          std::is_convertible_v<decltype(std::declval<T&>().send_bytes(
                                    std::declval<const std::uint8_t*>(),
                                    std::declval<std::size_t>())),
                                bool> &&
          std::is_convertible_v<decltype(std::declval<T&>().recv_bytes(
                                    std::declval<std::uint8_t*>(),
                                    std::declval<std::size_t>())),
                                recv_outcome>> {};

template <class T>
inline constexpr bool transport_shape_v = transport_shape<T>::value;

// Per-operation diagnostic asserts. Each wrong-head case gets
// its own message naming the operation the protocol expects.
template <class P>
constexpr void assert_send_head() {
    static_assert(head_kind_v<P> != head_kind::recv,
                  "parley: protocol expects recv here, not send");
    static_assert(head_kind_v<P> != head_kind::select,
                  "parley: protocol expects select here, not send");
    static_assert(head_kind_v<P> != head_kind::offer,
                  "parley: protocol expects offer here, not send");
    static_assert(head_kind_v<P> != head_kind::end,
                  "parley: protocol has ended; send is not allowed here");
}

template <class P>
constexpr void assert_recv_head() {
    static_assert(head_kind_v<P> != head_kind::send,
                  "parley: protocol expects send here, not recv");
    static_assert(head_kind_v<P> != head_kind::select,
                  "parley: protocol expects select here, not recv");
    static_assert(head_kind_v<P> != head_kind::offer,
                  "parley: protocol expects offer here, not recv");
    static_assert(head_kind_v<P> != head_kind::end,
                  "parley: protocol has ended; recv is not allowed here");
}

template <class P>
constexpr void assert_select_head() {
    static_assert(head_kind_v<P> != head_kind::send,
                  "parley: protocol expects send here, not select");
    static_assert(head_kind_v<P> != head_kind::recv,
                  "parley: protocol expects recv here, not select");
    static_assert(head_kind_v<P> != head_kind::offer,
                  "parley: protocol expects offer here, not select");
    static_assert(head_kind_v<P> != head_kind::end,
                  "parley: protocol has ended; select is not allowed here");
}

template <class P>
constexpr void assert_offer_head() {
    static_assert(head_kind_v<P> != head_kind::send,
                  "parley: protocol expects send here, not offer");
    static_assert(head_kind_v<P> != head_kind::recv,
                  "parley: protocol expects recv here, not offer");
    static_assert(head_kind_v<P> != head_kind::select,
                  "parley: protocol expects select here, not offer");
    static_assert(head_kind_v<P> != head_kind::end,
                  "parley: protocol has ended; offer is not allowed here");
}

// Shared per-session runtime state (defined with the
// runtime core below); declared here for the offer maker.
template <class Transport>
struct endpoint_state;

// Offer alternatives for binary endpoints: the branch
// label and the endpoint continued as that branch.
template <class Transport, std::size_t MaxFrame>
struct endpoint_offer_alt {
    template <class B>
    using type = offered<typename B::label,
                         endpoint<typename B::cont, Transport, MaxFrame>>;

    template <class B>
    static type<B> make(endpoint_state<Transport>&& state) {
        return type<B>{endpoint<typename B::cont, Transport,
                                MaxFrame>::adopt(std::move(state))};
    }
};

// Variant of offered<...> alternatives for an offer head.
// The primary template is a harmless fallback so that the
// offer-head static_assert fires before any type error.
template <class Head, class Transport, std::size_t MaxFrame>
struct offer_variant {
    using type = std::variant<std::monostate>;
};

template <class... B, class Transport, std::size_t MaxFrame>
struct offer_variant<offer<B...>, Transport, MaxFrame>
    : offer_variant_of<endpoint_offer_alt<Transport, MaxFrame>, B...> {};

template <class Head, class Transport, std::size_t MaxFrame>
using offer_variant_t =
    typename offer_variant<Head, Transport, MaxFrame>::type;

template <class Head, class Transport, std::size_t MaxFrame>
struct make_offered {
    using variant_type = std::variant<std::monostate>;
    static variant_type make(std::size_t, endpoint_state<Transport>&&) {
        // Unreachable: offer() asserts the head is an offer.
        std::abort();
    }
};

template <class... B, class Transport, std::size_t MaxFrame>
struct make_offered<offer<B...>, Transport, MaxFrame> {
    using variant_type = offer_variant_t<offer<B...>, Transport, MaxFrame>;
    static variant_type make(std::size_t index,
                             endpoint_state<Transport>&& state) {
        return offer_maker_of<endpoint_offer_alt<Transport, MaxFrame>,
                              variant_type, endpoint_state<Transport>,
                              B...>::make(index, std::move(state));
    }
};

// Overload set over tagged handlers for the variadic match.
template <class... Fs>
struct overload_set : Fs... {
    using Fs::operator()...;
};

template <class... Fs>
overload_set<std::decay_t<Fs>...> make_overload_set(Fs&&... fs) {
    return overload_set<std::decay_t<Fs>...>{std::forward<Fs>(fs)...};
}

template <class T>
struct is_tagged_handler : std::false_type {};

template <class Label, class F>
struct is_tagged_handler<tagged_handler<Label, F>> : std::true_type {};

template <class Visitor, class P, class Head, class Transport,
          std::size_t MaxFrame>
struct match_return
    : match_fallback<endpoint<P, Transport, MaxFrame>, false> {};

template <class Visitor, class P, class... B, class Transport,
          std::size_t MaxFrame>
struct match_return<Visitor, P, offer<B...>, Transport, MaxFrame>
    : match_traits_of<
          Visitor, invoke_return, endpoint<P, Transport, MaxFrame>,
          offered<typename B::label,
                  endpoint<typename B::cont, Transport, MaxFrame>>...> {};

// --- runtime core ---------------------------------------------------
//
// Endpoint operations delegate to core functions templated
// on (Transport, message type) only, never on the protocol
// state. A protocol with N states therefore instantiates
// one core body per message type instead of one per state;
// the per-state endpoint methods are thin shells that check
// the state, call the core, and wrap the result. This keeps
// code generation cost from scaling with protocol length.
// The core functions are noinline: without it the optimizer
// inlines them back into every shell and the sharing is
// lost.

template <class Transport>
struct endpoint_state {
    Transport transport;
    std::vector<std::uint8_t> encode_buf;
    std::vector<std::uint8_t> frame_buf;
    frame_progress progress;
    bool alive = true;

    endpoint_state() = default;
    explicit endpoint_state(Transport t) : transport(std::move(t)) {}

    endpoint_state(endpoint_state&& other) noexcept(
        std::is_nothrow_move_constructible_v<Transport>)
        : transport(std::move(other.transport)),
          encode_buf(std::move(other.encode_buf)),
          frame_buf(std::move(other.frame_buf)),
          progress(other.progress),
          alive(other.alive) {
        other.alive = false;
    }

    endpoint_state& operator=(endpoint_state&& other) noexcept(
        std::is_nothrow_move_assignable_v<Transport>) {
        if (this != &other) {
            transport = std::move(other.transport);
            encode_buf = std::move(other.encode_buf);
            frame_buf = std::move(other.frame_buf);
            progress = other.progress;
            alive = other.alive;
            other.alive = false;
        }
        return *this;
    }

    endpoint_state(const endpoint_state&) = delete;
    endpoint_state& operator=(const endpoint_state&) = delete;
};

template <class Transport, class Msg, std::size_t MaxFrame>
PARLEY_DETAIL_NOINLINE result<void> core_send(endpoint_state<Transport>& state, const Msg& msg) {
    if constexpr (codec_is_fixed_v<Msg> && codec_fixed_size_v<Msg> <= 128) {
        if (auto r = check_frame_length(codec_fixed_size_v<Msg>,
                                        MaxFrame);
            !r) {
            return r.error_info();
        } else {
            std::uint8_t stack_buf[4 + 128];
            store_le32(stack_buf,
                       static_cast<std::uint32_t>(codec_fixed_size_v<Msg>));
            codec<Msg>::encode_fixed(msg, stack_buf + 4);
            return write_all(state.transport, stack_buf,
                             4 + codec_fixed_size_v<Msg>);
        }
    } else {
        // Reserve the 4-byte header, encode the payload
        // after it, then write the whole frame in one call.
        state.encode_buf.clear();
        state.encode_buf.resize(4);
        encode_into<Msg>(msg, state.encode_buf);
        const std::size_t payload = state.encode_buf.size() - 4;
        if (auto r = check_frame_length(payload, MaxFrame); !r) {
            return r.error_info();
        }
        store_le32(state.encode_buf.data(),
                   static_cast<std::uint32_t>(payload));
        return write_all(state.transport, state.encode_buf.data(),
                         state.encode_buf.size());
    }
}

template <class Transport, class Msg, std::size_t MaxFrame>
PARLEY_DETAIL_NOINLINE result<Msg> core_recv(endpoint_state<Transport>& state) {
    if (auto r = read_frame_into(state.transport, MaxFrame, state.frame_buf,
                        state.progress);
        !r) {
        return r.error_info();
    }
    auto decoded = codec<Msg>::decode(state.frame_buf.data(),
                                      state.frame_buf.size());
    if (!decoded) {
        return decode_failed_info(decoded.error_info(),
                                  state.frame_buf.size());
    }
    return decoded;
}

template <class Transport>
PARLEY_DETAIL_NOINLINE result<void> core_send_index(endpoint_state<Transport>& state,
                             std::uint32_t index) {
    std::uint8_t frame[8];
    store_le32(frame, 4);
    store_le32(frame + 4, index);
    return write_all(state.transport, frame, 8);
}

template <class Transport, std::size_t MaxFrame>
PARLEY_DETAIL_NOINLINE result<std::uint32_t> core_recv_index(endpoint_state<Transport>& state,
                                      std::size_t branch_count) {
    if (auto r = read_frame_into(state.transport, MaxFrame, state.frame_buf,
                        state.progress);
        !r) {
        return r.error_info();
    }
    return validate_index_frame(state.frame_buf.data(),
                                state.frame_buf.size(), branch_count);
}

}  // namespace detail

template <class P, class Transport, std::size_t MaxFrame>
class endpoint {
    static_assert(!detail::head_is_branch_v<P>,
                  "parley: invalid protocol: branch<...> may only "
                  "appear inside select/offer");
    static_assert(detail::choices_nonempty_v<P>,
                  "parley: select/offer must declare at least "
                  "one branch");
    static_assert(detail::is_protocol_v<P>,
                  "parley: endpoint protocol is not built from parley "
                  "combinators (send/recv/select/offer/branch/rec/var/end)");
    static_assert(detail::vars_bound_v<P>,
                  "parley: var<...> used outside its rec<...>");
    static_assert(detail::choices_distinct_v<P>,
                  "parley: duplicate branch label in select/offer");
    static_assert(detail::transport_shape_v<Transport>,
                  "parley: transport must provide "
                  "bool send_bytes(const std::uint8_t*, std::size_t) and "
                  "parley::recv_outcome recv_bytes(std::uint8_t*, "
                  "std::size_t)");
    // Instantiating the head forces the unguarded-recursion check.
    static_assert(sizeof(detail::head_t<P>) > 0, "parley: invalid protocol");

public:
    using protocol = P;
    using transport_type = Transport;
    static constexpr std::size_t max_frame = MaxFrame;

    explicit endpoint(Transport transport)
        : state_(std::move(transport)) {}

    endpoint(const endpoint&) = delete;
    endpoint& operator=(const endpoint&) = delete;

    endpoint(endpoint&&) noexcept(
        std::is_nothrow_move_constructible_v<Transport>) = default;

    endpoint& operator=(endpoint&&) noexcept(
        std::is_nothrow_move_assignable_v<Transport>) = default;

    // Constructs an endpoint adopting the session state of
    // a consumed endpoint. Used by the offer machinery to
    // continue a session in a branch state.
    static endpoint adopt(detail::endpoint_state<Transport>&& state) {
        return endpoint(std::move(state));
    }

    ~endpoint() = default;

    // True until this endpoint is consumed by an operation or
    // moved from. Operations on a consumed endpoint return
    // error::invalid_state.
    bool alive() const noexcept { return state_.alive; }

    // The owned transport, for transport-level control
    // the protocol layer does not model (socket options,
    // shutdown from another thread, deadlines). The
    // reference is valid while this endpoint object is
    // alive; operations move the transport into the
    // next-state endpoint, so do not store the reference
    // across an operation.
    Transport& transport() & noexcept { return state_.transport; }
    const Transport& transport() const& noexcept {
        return state_.transport;
    }

    // Rewraps this endpoint as protocol Q, moving the
    // session state unchanged. Requires
    // wire_compatible_v<P, Q>: P must be a subtype of Q
    // with aligned branch indices, because traffic
    // already exchanged under P used P's indices. The
    // alive flag is preserved: coercing a consumed
    // endpoint yields a consumed endpoint. Coercion
    // performs no transport I/O and allocates nothing.
    // Session-start coercion without index alignment is
    // available through the handshake (handshake_as),
    // where every index on the wire is Q's from the
    // first byte.
    template <class Q>
    [[nodiscard]] endpoint<Q, Transport, MaxFrame> coerce() && {
        assert_wire_compatible<P, Q>();
        const bool was_alive = state_.alive;
        endpoint<Q, Transport, MaxFrame> out(std::move(state_));
        out.state_.alive = was_alive;
        state_.alive = false;
        return out;
    }

    template <class Msg>
    [[nodiscard]] PARLEY_DETAIL_NOINLINE auto send(Msg&& msg) && -> result<endpoint<detail::next_t<P>, Transport, MaxFrame>> {
        detail::assert_send_head<P>();
        // Guarded by the head kind so that exactly one
        // curated diagnostic fires: on a non-send head the
        // assert_send_head message carries it, on a send
        // head with an unsuitable type this one does.
        // Unguarded, some compilers report the type mismatch
        // on an ended protocol instead of "protocol has
        // ended". The argument may be any type constructible
        // to the protocol's message type (e.g. a string
        // literal for send<std::string>).
        static_assert(
            detail::head_kind_v<P> != detail::head_kind::send ||
                std::is_constructible_v<detail::head_msg_t<P>, Msg&&>,
            "parley: wrong message type for send; the protocol's next "
            "send carries a different type");
        if constexpr (detail::head_kind_v<P> ==
                      detail::head_kind::send) {
            detail::assert_message_codec<detail::head_msg_t<P>>();
        }
        if (!state_.alive) return error::invalid_state;
        state_.alive = false;
        // The if constexpr keeps a mismatched Msg from
        // cascading into encode() conversion errors after
        // the curated asserts above have fired.
        if constexpr (detail::has_codec_v<detail::head_msg_t<P>> &&
                      std::is_constructible_v<detail::head_msg_t<P>,
                                              Msg&&>) {
            result<void> sent;
            if constexpr (std::is_same_v<std::decay_t<Msg>,
                                         detail::head_msg_t<P>>) {
                sent = detail::core_send<Transport,
                                         detail::head_msg_t<P>,
                                         MaxFrame>(state_, msg);
            } else {
                detail::head_msg_t<P> converted(std::forward<Msg>(msg));
                sent = detail::core_send<Transport,
                                         detail::head_msg_t<P>,
                                         MaxFrame>(state_, converted);
            }
            if (!sent) {
                // A sender-side frame-limit failure wrote
                // no byte: the endpoint stays alive and
                // the send may be retried with a smaller
                // payload.
                if (sent.error() == error::frame_too_large) {
                    state_.alive = true;
                }
                return sent.error_info();
            }
        }
        return take_next<detail::next_t<P>>();
    }

    [[nodiscard]] PARLEY_DETAIL_NOINLINE auto recv() && -> result<received<
        std::conditional_t<detail::head_kind_v<P> == detail::head_kind::recv,
                           detail::head_msg_t<P>, std::monostate>,
        endpoint<detail::next_t<P>, Transport, MaxFrame>>> {
        return std::move(*this).recv_impl(std::integral_constant<
            bool, detail::head_kind_v<P> == detail::head_kind::recv &&
                      detail::has_codec_v<detail::head_msg_t<P>>>{});
    }

   private:
    // The dispatch keeps an ill-formed recv (wrong head
    // or missing codec) on a path containing only the
    // curated diagnostic asserts, so no compiler reports
    // a conversion error from the success construction
    // instead of the protocol diagnostic.
    auto recv_impl(std::false_type) && -> result<received<
        std::conditional_t<detail::head_kind_v<P> == detail::head_kind::recv,
                           detail::head_msg_t<P>, std::monostate>,
        endpoint<detail::next_t<P>, Transport, MaxFrame>>> {
        detail::assert_recv_head<P>();
        if constexpr (detail::head_kind_v<P> ==
                      detail::head_kind::recv) {
            detail::assert_message_codec<detail::head_msg_t<P>>();
        }
        return error::decode_failed;
    }

    auto recv_impl(std::true_type) && -> result<received<
        std::conditional_t<detail::head_kind_v<P> == detail::head_kind::recv,
                           detail::head_msg_t<P>, std::monostate>,
        endpoint<detail::next_t<P>, Transport, MaxFrame>>> {
        detail::assert_recv_head<P>();
        if constexpr (detail::head_kind_v<P> ==
                      detail::head_kind::recv) {
            detail::assert_message_codec<detail::head_msg_t<P>>();
        }
        if (!state_.alive) return error::invalid_state;
        state_.alive = false;
        auto decoded =
            detail::core_recv<Transport, detail::head_msg_t<P>,
                              MaxFrame>(state_);
        if (!decoded) {
            // would_block is not a failure: the endpoint
            // stays alive and the recv may be retried.
            if (decoded.error() == error::would_block) {
                state_.alive = true;
            }
            return decoded.error_info();
        }
        return received<
            std::conditional_t<detail::head_kind_v<P> ==
                                   detail::head_kind::recv,
                               detail::head_msg_t<P>, std::monostate>,
            endpoint<detail::next_t<P>, Transport, MaxFrame>>{
            std::move(decoded).value(),
            take_next<detail::next_t<P>>()};
    }

   public:

    // Chooses a branch of a select. The label is a tag type;
    // pass an instance (select(Quit{})) so the label is
    // deduced, or name it explicitly (select<Quit>()).
    template <class Label>
    [[nodiscard]] auto select(Label) && -> result<endpoint<detail::branch_cont_t<P, std::decay_t<Label>>, Transport, MaxFrame>> {
        return std::move(*this).template select<std::decay_t<Label>>();
    }

    template <class Label>
    [[nodiscard]] PARLEY_DETAIL_NOINLINE auto select() && -> result<endpoint<detail::branch_cont_t<P, Label>, Transport, MaxFrame>> {
        detail::assert_select_head<P>();
        static_assert(detail::head_kind_v<P> != detail::head_kind::select ||
                          detail::branch_index_v<P, Label> !=
                              static_cast<std::size_t>(-1),
                      "parley: select label is not a branch of this "
                      "protocol choice");
        if (!state_.alive) return error::invalid_state;
        state_.alive = false;
        if (auto r = detail::core_send_index(
                state_,
                static_cast<std::uint32_t>(
                    detail::branch_index_v<P, Label>));
            !r) {
            return r.error_info();
        }
        return take_next<detail::branch_cont_t<P, Label>>();
    }

    [[nodiscard]] PARLEY_DETAIL_NOINLINE auto offer() && -> result<detail::offer_variant_t<detail::head_t<P>, Transport, MaxFrame>> {
        detail::assert_offer_head<P>();
        if (!state_.alive) return error::invalid_state;
        state_.alive = false;
        auto index = detail::core_recv_index<Transport, MaxFrame>(
            state_, detail::branch_count_v<P>);
        if (!index) {
            if (index.error() == error::would_block) {
                state_.alive = true;
            }
            return index.error_info();
        }
        return detail::make_offered<detail::head_t<P>, Transport,
                                    MaxFrame>::make(index.value(),
                                                    std::move(state_));
    }

    // offer() + visit in one step, with a compile-time check
    // that the visitor handles every branch. All handlers
    // must return the same type (or all return void).
    // Handlers returning result<U> are flattened: match
    // returns result<U> and handler errors propagate.
    template <class Visitor>
    [[nodiscard]] auto match(Visitor&& visitor) && -> result<typename detail::match_return<
        std::decay_t<Visitor>, P, detail::head_t<P>, Transport,
        MaxFrame>::value_type> {
        detail::assert_offer_head<P>();
        using traits = detail::match_return<std::decay_t<Visitor>, P,
                                            detail::head_t<P>, Transport,
                                            MaxFrame>;
        return detail::match_run<traits>(std::move(*this).offer(),
                                         visitor);
    }

    // match() with one tagged handler per branch:
    // match(handler<Query>(fn), handler<Quit>(fn)). Each
    // function receives its branch endpoint.
    template <class... Hs,
              std::enable_if_t<
                  std::conjunction_v<detail::is_tagged_handler<
                      std::decay_t<Hs>>...>,
                  int> = 0>
    [[nodiscard]] auto match(Hs&&... hs) && {
        return std::move(*this).match(
            detail::make_overload_set(std::forward<Hs>(hs)...));
    }

private:
    template <class, class, std::size_t>
    friend class endpoint;

    // Next-state construction from the session state. The
    // operation that produced this state succeeded, so the
    // adopted state is live again.
    explicit endpoint(detail::endpoint_state<Transport>&& state)
        : state_(std::move(state)) {
        state_.alive = true;
    }

    template <class Next>
    endpoint<Next, Transport, MaxFrame> take_next() {
        return endpoint<Next, Transport, MaxFrame>(std::move(state_));
    }

    detail::endpoint_state<Transport> state_;
};

// Overload set builder for match()/std::visit, mirroring the
// usual C++17 idiom.
template <class... Fs>
struct overloaded : Fs... {
    using Fs::operator()...;
};

template <class... Fs>
overloaded(Fs...) -> overloaded<Fs...>;

#if defined(__cpp_concepts) && __cpp_concepts >= 201907L
// C++20 enhancement layer: named constraints mirroring the
// static_assert checks, for use in user signatures. The
// curated static_assert diagnostics remain the primary error
// surface on every standard.
template <class P>
concept protocol = detail::is_protocol_v<P> && detail::vars_bound_v<P> &&
                   detail::choices_distinct_v<P>;

template <class T>
concept transport = detail::transport_shape_v<T>;
#endif

}  // namespace parley
