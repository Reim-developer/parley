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
// Transport requirements (checked at compile time):
//     bool send_bytes(const std::uint8_t*, std::size_t);
//     std::size_t recv_bytes(std::uint8_t*, std::size_t);
// See transport.hxx for the exact contract and framing.

#include <cstddef>
#include <cstdint>
#include <type_traits>
#include <utility>
#include <variant>

#include <parley/codec.hxx>
#include <parley/protocol.hxx>
#include <parley/result.hxx>
#include <parley/transport.hxx>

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
                                std::size_t>> {};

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

// Variant of offered<...> alternatives for an offer head.
// The primary template is a harmless fallback so that the
// offer-head static_assert fires before any type error.
template <class Head, class Transport, std::size_t MaxFrame>
struct offer_variant {
    using type = std::variant<std::monostate>;
};

template <class... B, class Transport, std::size_t MaxFrame>
struct offer_variant<offer<B...>, Transport, MaxFrame> {
    using type = std::variant<offered<
        typename B::label, endpoint<typename B::cont, Transport, MaxFrame>>...>;
};

template <class Head, class Transport, std::size_t MaxFrame>
using offer_variant_t =
    typename offer_variant<Head, Transport, MaxFrame>::type;

template <class Variant, class Transport, std::size_t MaxFrame, class... B>
struct offer_maker;

template <class Variant, class Transport, std::size_t MaxFrame, class B0,
          class... Rest>
struct offer_maker<Variant, Transport, MaxFrame, B0, Rest...> {
    static Variant make(std::size_t index, Transport&& t,
                        std::vector<std::uint8_t>&& encode_buf,
                        std::vector<std::uint8_t>&& frame_buf) {
        if (index == 0) {
            return Variant{offered<typename B0::label,
                                   endpoint<typename B0::cont, Transport,
                                            MaxFrame>>{
                endpoint<typename B0::cont, Transport, MaxFrame>::adopt(
                    std::move(t), std::move(encode_buf),
                    std::move(frame_buf))}};
        }
        return offer_maker<Variant, Transport, MaxFrame, Rest...>::make(
            index - 1, std::move(t), std::move(encode_buf),
            std::move(frame_buf));
    }
};

template <class Variant, class Transport, std::size_t MaxFrame>
struct offer_maker<Variant, Transport, MaxFrame> {
    static Variant make(std::size_t, Transport&&,
                        std::vector<std::uint8_t>&&,
                        std::vector<std::uint8_t>&&) {
        // Unreachable: offer() validates the index first.
        std::abort();
    }
};

template <class Head, class Transport, std::size_t MaxFrame>
struct make_offered {
    using variant_type = std::variant<std::monostate>;
    static variant_type make(std::size_t, Transport&&,
                             std::vector<std::uint8_t>&&,
                             std::vector<std::uint8_t>&&) {
        // Unreachable: offer() asserts the head is an offer.
        std::abort();
    }
};

template <class... B, class Transport, std::size_t MaxFrame>
struct make_offered<offer<B...>, Transport, MaxFrame> {
    using variant_type = offer_variant_t<offer<B...>, Transport, MaxFrame>;
    static variant_type make(std::size_t index, Transport&& t,
                             std::vector<std::uint8_t>&& encode_buf,
                             std::vector<std::uint8_t>&& frame_buf) {
        return offer_maker<variant_type, Transport, MaxFrame, B...>::make(
            index, std::move(t), std::move(encode_buf),
            std::move(frame_buf));
    }
};

// match() support: every branch must be handled, all handlers
// must agree on the return type. invoke_result_t on a
// non-callable branch is a hard error on some compilers,
// which would bury the curated static_asserts in match();
// safe_invoke_result yields void instead so the asserts
// are the diagnostic.
template <class V, class A, class = void>
struct safe_invoke_result {
    using type = void;
};

template <class V, class A>
struct safe_invoke_result<V, A, std::void_t<std::invoke_result_t<V, A>>> {
    using type = std::invoke_result_t<V, A>;
};

template <class V, class A>
using safe_invoke_result_t = typename safe_invoke_result<V, A>::type;

template <class Visitor, class Transport, std::size_t MaxFrame, class... B>
struct match_traits;

template <class Visitor, class Transport, std::size_t MaxFrame, class B0,
          class... Rest>
struct match_traits<Visitor, Transport, MaxFrame, B0, Rest...> {
    using first_alt =
        offered<typename B0::label,
                endpoint<typename B0::cont, Transport, MaxFrame>>;
    using return_type = safe_invoke_result_t<Visitor&, first_alt&&>;

    static constexpr bool all_invocable =
        std::is_invocable_v<Visitor&, first_alt&&> &&
        (std::is_invocable_v<
             Visitor&,
             offered<typename Rest::label,
                     endpoint<typename Rest::cont, Transport, MaxFrame>>&&> &&
         ...);

    static constexpr bool uniform_return =
        !all_invocable ||
        (std::is_same_v<
             return_type,
             safe_invoke_result_t<
                 Visitor&,
                 offered<typename Rest::label,
                         endpoint<typename Rest::cont, Transport,
                                  MaxFrame>>&&>> &&
         ...);
};

template <class Visitor, class Head, class Transport, std::size_t MaxFrame>
struct match_return {
    using return_type = void;
    static constexpr bool all_invocable = false;
    static constexpr bool uniform_return = true;
};

template <class Visitor, class... B, class Transport, std::size_t MaxFrame>
struct match_return<Visitor, offer<B...>, Transport, MaxFrame>
    : match_traits<Visitor, Transport, MaxFrame, B...> {};

}  // namespace detail

template <class P, class Transport, std::size_t MaxFrame>
class endpoint {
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
                  "std::size_t recv_bytes(std::uint8_t*, std::size_t)");
    // Instantiating the head forces the unguarded-recursion check.
    static_assert(sizeof(detail::head_t<P>) > 0, "parley: invalid protocol");

public:
    using protocol = P;
    using transport_type = Transport;
    static constexpr std::size_t max_frame = MaxFrame;

    explicit endpoint(Transport transport)
        : transport_(std::move(transport)) {}

    endpoint(const endpoint&) = delete;
    endpoint& operator=(const endpoint&) = delete;

    endpoint(endpoint&& other) noexcept(
        std::is_nothrow_move_constructible_v<Transport>)
        : transport_(std::move(other.transport_)),
          encode_buf_(std::move(other.encode_buf_)),
          frame_buf_(std::move(other.frame_buf_)),
          alive_(other.alive_) {
        other.alive_ = false;
    }

    endpoint& operator=(endpoint&& other) noexcept(
        std::is_nothrow_move_assignable_v<Transport>) {
        if (this != &other) {
            transport_ = std::move(other.transport_);
            encode_buf_ = std::move(other.encode_buf_);
            frame_buf_ = std::move(other.frame_buf_);
            alive_ = other.alive_;
            other.alive_ = false;
        }
        return *this;
    }

    // Constructs an endpoint adopting a transport and the
    // reusable buffers of a consumed endpoint. Used by the
    // offer machinery to continue a session in a branch
    // state without losing buffer capacity.
    static endpoint adopt(Transport&& transport,
                          std::vector<std::uint8_t>&& encode_buf,
                          std::vector<std::uint8_t>&& frame_buf) {
        return endpoint(std::move(transport), std::move(encode_buf),
                        std::move(frame_buf));
    }

    ~endpoint() = default;

    // True until this endpoint is consumed by an operation or
    // moved from. Operations on a consumed endpoint return
    // error::invalid_state.
    bool alive() const noexcept { return alive_; }

    template <class Msg>
    auto send(Msg&& msg) && -> result<endpoint<detail::next_t<P>, Transport, MaxFrame>> {
        detail::assert_send_head<P>();
        // Guarded by the head kind so that exactly one
        // curated diagnostic fires: on a non-send head the
        // assert_send_head message carries it, on a send
        // head with the wrong type this one does. Unguarded,
        // some compilers report the type mismatch on an
        // ended protocol instead of "protocol has ended".
        static_assert(
            detail::head_kind_v<P> != detail::head_kind::send ||
                std::is_same_v<std::decay_t<Msg>, detail::head_msg_t<P>>,
            "parley: wrong message type for send; the protocol's next "
            "send carries a different type");
        if (!alive_) return error::invalid_state;
        alive_ = false;
        // The if constexpr keeps a mismatched Msg from
        // cascading into encode() conversion errors after
        // the curated asserts above have fired.
        if constexpr (std::is_same_v<std::decay_t<Msg>,
                                     detail::head_msg_t<P>>) {
            using MsgT = detail::head_msg_t<P>;
            result<void> written;
            if constexpr (detail::codec_is_fixed_v<MsgT> &&
                          detail::codec_fixed_size_v<MsgT> <= 128) {
                std::uint8_t stack_buf[128];
                codec<MsgT>::encode_fixed(msg, stack_buf);
                written = detail::write_frame(
                    transport_, stack_buf,
                    detail::codec_fixed_size_v<MsgT>);
            } else {
                encode_buf_.clear();
                detail::encode_into<MsgT>(msg, encode_buf_);
                written = detail::write_frame(transport_,
                                              encode_buf_.data(),
                                              encode_buf_.size());
            }
            if (!written) return written.error_info();
        }
        return take_next<detail::next_t<P>>();
    }

    auto recv() && -> result<std::pair<detail::head_msg_t<P>,
                                       endpoint<detail::next_t<P>, Transport, MaxFrame>>> {
        detail::assert_recv_head<P>();
        if (!alive_) return error::invalid_state;
        alive_ = false;
        if (auto r = detail::read_frame_into(transport_, MaxFrame,
                                             frame_buf_);
            !r) {
            return r.error_info();
        }
        auto decoded = codec<detail::head_msg_t<P>>::decode(
            frame_buf_.data(), frame_buf_.size());
        if (!decoded) {
            error_info info = decoded.error_info();
            if (info.observed == 0) {
                info.observed = detail::context_u32(frame_buf_.size());
            }
            return info;
        }
        return std::pair<detail::head_msg_t<P>,
                         endpoint<detail::next_t<P>, Transport, MaxFrame>>(
            std::move(decoded).value(), take_next<detail::next_t<P>>());
    }

    // Chooses a branch of a select. The label is a tag type;
    // pass an instance (select(Quit{})) so the label is
    // deduced, or name it explicitly (select<Quit>()).
    template <class Label>
    auto select(Label) && -> result<endpoint<detail::branch_cont_t<P, std::decay_t<Label>>, Transport, MaxFrame>> {
        return std::move(*this).template select<std::decay_t<Label>>();
    }

    template <class Label>
    auto select() && -> result<endpoint<detail::branch_cont_t<P, Label>, Transport, MaxFrame>> {
        detail::assert_select_head<P>();
        static_assert(detail::head_kind_v<P> != detail::head_kind::select ||
                          detail::branch_index_v<P, Label> !=
                              static_cast<std::size_t>(-1),
                      "parley: select label is not a branch of this "
                      "protocol choice");
        if (!alive_) return error::invalid_state;
        alive_ = false;
        std::uint8_t payload[4];
        detail::store_le32(
            payload,
            static_cast<std::uint32_t>(detail::branch_index_v<P, Label>));
        if (auto r = detail::write_frame(transport_, payload, 4); !r) {
            return r.error_info();
        }
        return take_next<detail::branch_cont_t<P, Label>>();
    }

    auto offer() && -> result<detail::offer_variant_t<detail::head_t<P>, Transport, MaxFrame>> {
        detail::assert_offer_head<P>();
        if (!alive_) return error::invalid_state;
        alive_ = false;
        if (auto r = detail::read_frame_into(transport_, MaxFrame,
                                             frame_buf_);
            !r) {
            return r.error_info();
        }
        if (frame_buf_.size() != 4) {
            return error_info{error::protocol_violation, 4,
                              detail::context_u32(frame_buf_.size())};
        }
        const std::uint32_t index = detail::load_le32(frame_buf_.data());
        if (index >= detail::branch_count_v<P>) {
            return error_info{
                error::protocol_violation,
                detail::context_u32(detail::branch_count_v<P>), index};
        }
        return detail::make_offered<detail::head_t<P>, Transport,
                                    MaxFrame>::make(
            index, std::move(transport_), std::move(encode_buf_),
            std::move(frame_buf_));
    }

    // offer() + visit in one step, with a compile-time check
    // that the visitor handles every branch. All handlers
    // must return the same type (or all return void).
    template <class Visitor>
    auto match(Visitor&& visitor) && -> result<typename detail::match_return<
        std::decay_t<Visitor>, detail::head_t<P>, Transport,
        MaxFrame>::return_type> {
        detail::assert_offer_head<P>();
        using traits = detail::match_return<std::decay_t<Visitor>,
                                            detail::head_t<P>, Transport,
                                            MaxFrame>;
        static_assert(traits::all_invocable,
                      "parley: offer handler missing: the visitor must be "
                      "callable with every branch of this offer");
        static_assert(traits::uniform_return,
                      "parley: offer handlers must all return the same "
                      "type");
        auto offered_r = std::move(*this).offer();
        if (!offered_r) return offered_r.error_info();
        // Guarded so a missing or non-uniform handler
        // reports only the curated asserts above, without
        // cascading into std::visit instantiation errors.
        if constexpr (traits::all_invocable && traits::uniform_return) {
            if constexpr (std::is_void_v<typename traits::return_type>) {
                std::visit(
                    [&](auto&& alt) { visitor(std::move(alt)); },
                    std::move(offered_r).value());
                return {};
            } else {
                return std::visit(
                    [&](auto&& alt) { return visitor(std::move(alt)); },
                    std::move(offered_r).value());
            }
        } else {
            return error::invalid_state;
        }
    }

private:
    template <class, class, std::size_t>
    friend class endpoint;

    // Next-state construction: carries the transport and the
    // reusable buffers over so steady-state operations do
    // not allocate.
    endpoint(Transport&& transport, std::vector<std::uint8_t>&& encode_buf,
             std::vector<std::uint8_t>&& frame_buf)
        : transport_(std::move(transport)),
          encode_buf_(std::move(encode_buf)),
          frame_buf_(std::move(frame_buf)) {}

    template <class Next>
    endpoint<Next, Transport, MaxFrame> take_next() {
        return endpoint<Next, Transport, MaxFrame>(
            std::move(transport_), std::move(encode_buf_),
            std::move(frame_buf_));
    }

    Transport transport_;
    std::vector<std::uint8_t> encode_buf_;
    std::vector<std::uint8_t> frame_buf_;
    bool alive_ = true;
};

// A connected pair of dual endpoints over memory_transport.
// make_pair<P>() derives the peer's protocol as dual_t<P>.
// make_pair<P, Q>() checks explicitly that Q is P's dual.
template <class P>
auto make_pair() -> std::pair<endpoint<P, memory_transport>,
                              endpoint<dual_t<P>, memory_transport>> {
    auto transports = make_memory_pair();
    return {endpoint<P, memory_transport>(std::move(transports.first)),
            endpoint<dual_t<P>, memory_transport>(
                std::move(transports.second))};
}

template <class P, class Q>
auto make_pair() -> std::pair<endpoint<P, memory_transport>,
                              endpoint<Q, memory_transport>> {
    static_assert(std::is_same_v<Q, dual_t<P>>,
                  "parley: endpoints are not duals: the peer protocol "
                  "must be dual_t<P> (send/recv and select/offer swapped)");
    auto transports = make_memory_pair();
    return {endpoint<P, memory_transport>(std::move(transports.first)),
            endpoint<Q, memory_transport>(std::move(transports.second))};
}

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
