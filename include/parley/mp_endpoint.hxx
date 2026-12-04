#pragma once

// mp_endpoint<G, Role, Transport>: one role's endpoint in a
// multiparty session. The endpoint's local protocol is
// project_t<G, Role>; operations mirror the binary endpoint:
//
//   send_to<To>(msg)     send to role To
//   recv_from<From>()    receive from role From
//   select(label)        choose a branch; the selection
//                        frame goes to every role whose
//                        local protocol branches on it
//   offer() / match()    handle the selector's branch
//
// Operations consume the endpoint and return the next
// state, with the same runtime-failure discipline as the
// binary endpoint, including the would_block exception:
// a would_block receive does not consume the endpoint.
// Wrong role, wrong message type, unknown label, and
// unhandled branches fail to compile with curated
// diagnostics.
//
// Framing is identical to the binary endpoint (4-byte
// little-endian length prefix; selections are branch-index
// frames), per ordered role pair.

#include <cstddef>
#include <cstdint>
#include <type_traits>
#include <utility>
#include <variant>

#include <parley/codec.hxx>
#include <parley/endpoint.hxx>
#include <parley/global.hxx>
#include <parley/loop.hxx>
#include <parley/local.hxx>
#include <parley/outcome.hxx>
#include <parley/mp_transport.hxx>
#include <parley/projection.hxx>
#include <parley/result.hxx>

namespace parley {

template <class G, class Role, class Transport = mp_channel,
          std::size_t MaxFrame = default_max_frame,
          class Local = project_t<G, Role>>
class mp_endpoint;

// One alternative of an mp offer.
template <class Label, class Endpoint>
struct mp_offered {
    using label = Label;
    Endpoint endpoint;
};

namespace detail {

template <class T>
struct type_tag {
    using type = T;
};

template <class T0, class... Rest>
struct first_of {
    using type = T0;
};

template <class List>
struct first_role;

template <class R, class... Rest>
struct first_role<roles<R, Rest...>> {
    using type = R;
};

template <class List>
using first_role_t = typename first_role<List>::type;

// Session state: the role channel plus the shared binary
// runtime core bound to it through the peer adapter.
template <class Transport>
struct mp_endpoint_state {
    Transport channel;
    endpoint_state<mp_peer_transport<Transport>> core;

    mp_endpoint_state() { bind(); }
    explicit mp_endpoint_state(Transport t) : channel(std::move(t)) {
        bind();
    }

    mp_endpoint_state(mp_endpoint_state&& other) noexcept(
        std::is_nothrow_move_constructible_v<Transport>)
        : channel(std::move(other.channel)), core(std::move(other.core)) {
        bind();
    }

    mp_endpoint_state& operator=(mp_endpoint_state&& other) noexcept(
        std::is_nothrow_move_assignable_v<Transport>) {
        if (this != &other) {
            channel = std::move(other.channel);
            core = std::move(other.core);
            bind();
        }
        return *this;
    }

    mp_endpoint_state(const mp_endpoint_state&) = delete;
    mp_endpoint_state& operator=(const mp_endpoint_state&) = delete;

    bool alive() const noexcept { return core.alive; }

private:
    void bind() { core.transport.channel = &channel; }
};

template <class Transport, class Msg, std::size_t MaxFrame>
result<void> mp_core_send(mp_endpoint_state<Transport>& state,
                          std::size_t peer, const Msg& msg) {
    state.core.transport.peer = peer;
    return core_send<mp_peer_transport<Transport>, Msg, MaxFrame>(state.core, msg);
}

template <class Transport, class Msg, std::size_t MaxFrame>
result<Msg> mp_core_recv(mp_endpoint_state<Transport>& state,
                         std::size_t peer) {
    state.core.transport.peer = peer;
    return core_recv<mp_peer_transport<Transport>, Msg, MaxFrame>(state.core);
}

template <class Transport>
result<void> mp_core_send_index(mp_endpoint_state<Transport>& state,
                                std::size_t peer, std::uint32_t index) {
    state.core.transport.peer = peer;
    return core_send_index(state.core, index);
}

template <class Transport, std::size_t MaxFrame>
result<std::uint32_t> mp_core_recv_index(
    mp_endpoint_state<Transport>& state, std::size_t peer,
    std::size_t branch_count) {
    state.core.transport.peer = peer;
    return core_recv_index<mp_peer_transport<Transport>, MaxFrame>(state.core,
                                                        branch_count);
}

// Sends the selection frame to every recipient role, in
// roles-list order. A failure partway leaves earlier
// recipients notified; the endpoint is consumed either way.
template <class Transport, class Roles, class Recipients>
struct send_index_to_all;

template <class Transport, class Roles, class... Rs>
struct send_index_to_all<Transport, Roles, roles<Rs...>> {
    static result<void> run(mp_endpoint_state<Transport>& state,
                            std::uint32_t index) {
        result<void> r;
        bool ok = true;
        [[maybe_unused]] auto one = [&](auto role_tag) {
            using R = typename decltype(role_tag)::type;
            if (!ok) return;
            r = mp_core_send_index(state, role_index_v<R, Roles>, index);
            ok = r.has_value();
        };
        (one(type_tag<Rs>{}), ...);
        return r;
    }
};

// Per-operation diagnostic asserts.
template <class P>
constexpr void assert_lsend_head() {
    static_assert(lhead_kind_v<P> != lhead_kind::recv,
                  "parley: protocol expects recv_from here, not send_to");
    static_assert(lhead_kind_v<P> != lhead_kind::select,
                  "parley: protocol expects select here, not send_to");
    static_assert(lhead_kind_v<P> != lhead_kind::offer,
                  "parley: protocol expects offer here, not send_to");
    static_assert(lhead_kind_v<P> != lhead_kind::end,
                  "parley: protocol has ended; send_to is not allowed "
                  "here");
}

template <class P>
constexpr void assert_lrecv_head() {
    static_assert(lhead_kind_v<P> != lhead_kind::send,
                  "parley: protocol expects send_to here, not recv_from");
    static_assert(lhead_kind_v<P> != lhead_kind::select,
                  "parley: protocol expects select here, not recv_from");
    static_assert(lhead_kind_v<P> != lhead_kind::offer,
                  "parley: protocol expects offer here, not recv_from");
    static_assert(lhead_kind_v<P> != lhead_kind::end,
                  "parley: protocol has ended; recv_from is not "
                  "allowed here");
}

template <class P>
constexpr void assert_lselect_head() {
    static_assert(lhead_kind_v<P> != lhead_kind::send,
                  "parley: protocol expects send_to here, not select");
    static_assert(lhead_kind_v<P> != lhead_kind::recv,
                  "parley: protocol expects recv_from here, not select");
    static_assert(lhead_kind_v<P> != lhead_kind::offer,
                  "parley: protocol expects offer here, not select");
    static_assert(lhead_kind_v<P> != lhead_kind::end,
                  "parley: protocol has ended; select is not allowed "
                  "here");
}

template <class P>
constexpr void assert_loffer_head() {
    static_assert(lhead_kind_v<P> != lhead_kind::send,
                  "parley: protocol expects send_to here, not offer");
    static_assert(lhead_kind_v<P> != lhead_kind::recv,
                  "parley: protocol expects recv_from here, not offer");
    static_assert(lhead_kind_v<P> != lhead_kind::select,
                  "parley: protocol expects select here, not offer");
    static_assert(lhead_kind_v<P> != lhead_kind::end,
                  "parley: protocol has ended; offer is not allowed "
                  "here");
}

// Offer variant construction.
template <class Head, class G, class Role, class Transport,
          std::size_t MaxFrame>
struct mp_offer_variant {
    // Fallback for non-offer heads; offer() asserts first.
    using type = std::variant<std::monostate>;
};

template <class From, class... B, class G, class Role, class Transport,
          std::size_t MaxFrame>
struct mp_offer_variant<loffer<From, B...>, G, Role, Transport, MaxFrame> {
    using type = std::variant<mp_offered<
        typename B::label,
        mp_endpoint<G, Role, Transport, MaxFrame, typename B::cont>>...>;
};

template <class P, class G, class Role, class Transport, std::size_t MaxFrame>
using mp_offer_variant_t =
    typename mp_offer_variant<lhead_t<P>, G, Role, Transport, MaxFrame>::type;

template <class Variant, class G, class Role, class Transport,
          std::size_t MaxFrame, class... B>
struct mp_offer_maker;

template <class Variant, class G, class Role, class Transport,
          std::size_t MaxFrame, class B0, class... Rest>
struct mp_offer_maker<Variant, G, Role, Transport, MaxFrame, B0, Rest...> {
    static Variant make(std::size_t index,
                        mp_endpoint_state<Transport>&& state) {
        if (index == 0) {
            return Variant{mp_offered<
                typename B0::label,
                mp_endpoint<G, Role, Transport, MaxFrame,
                            typename B0::cont>>{
                mp_endpoint<G, Role, Transport, MaxFrame,
                            typename B0::cont>::adopt(std::move(state))}};
        }
        return mp_offer_maker<Variant, G, Role, Transport, MaxFrame,
                              Rest...>::make(index - 1, std::move(state));
    }
};

template <class Variant, class G, class Role, class Transport,
          std::size_t MaxFrame>
struct mp_offer_maker<Variant, G, Role, Transport, MaxFrame> {
    static Variant make(std::size_t, mp_endpoint_state<Transport>&&) {
        // Unreachable: offer() validates the index first.
        std::abort();
    }
};

template <class Head, class G, class Role, class Transport,
          std::size_t MaxFrame>
struct make_mp_offered {
    using variant_type = std::variant<std::monostate>;
    static variant_type make(std::size_t, mp_endpoint_state<Transport>&&) {
        // Unreachable: offer() asserts the head is an offer.
        std::abort();
    }
};

template <class From, class... B, class G, class Role, class Transport,
          std::size_t MaxFrame>
struct make_mp_offered<loffer<From, B...>, G, Role, Transport, MaxFrame> {
    using variant_type =
        mp_offer_variant_t<loffer<From, B...>, G, Role, Transport, MaxFrame>;
    static variant_type make(std::size_t index,
                             mp_endpoint_state<Transport>&& state) {
        return mp_offer_maker<variant_type, G, Role, Transport, MaxFrame,
                              B...>::make(index, std::move(state));
    }
};

// match() traits for mp offers, mirroring the binary ones.
template <class Visitor, class G, class Role, class Transport,
          std::size_t MaxFrame, class Local, class... B>
struct mp_match_traits {
    using first_branch = typename first_of<B...>::type;
    using first_alt = mp_offered<
        typename first_branch::label,
        mp_endpoint<G, Role, Transport, MaxFrame,
                    typename first_branch::cont>>;
    using return_type = safe_invoke_result_t<Visitor&, first_alt&&>;

    using unify = loop_unify<
        safe_invoke_result_t<
            Visitor&,
            mp_offered<typename B::label,
                       mp_endpoint<G, Role, Transport, MaxFrame,
                                   typename B::cont>>&&>...>;
    static constexpr bool loop_unified =
        unify::all_shaped && unify::has_ep && unify::has_r &&
        !unify::ep_conflict && !unify::r_conflict;
    static constexpr bool loop_conflict =
        unify::all_shaped && !unify::ep_conflict && unify::r_conflict;
    using loop_ep = std::conditional_t<unify::has_ep,
                                       typename unify::ep_type, mp_endpoint<G, Role, Transport, MaxFrame, Local>>;
    using loop_r = typename unify::r_type;

    using value_type = std::conditional_t<
        loop_unified || loop_conflict, loop_outcome<loop_ep, loop_r>,
        typename result_value<return_type>::type>;
    static constexpr bool flatten =
        loop_unified || result_value<return_type>::is_result;

    static constexpr bool all_invocable =
        (std::is_invocable_v<
             Visitor&,
             mp_offered<typename B::label,
                        mp_endpoint<G, Role, Transport, MaxFrame,
                                    typename B::cont>>&&> &&
         ...);

    static constexpr bool uniform_return =
        !all_invocable ||
        (std::is_same_v<
             return_type,
             safe_invoke_result_t<
                 Visitor&,
                 mp_offered<typename B::label,
                            mp_endpoint<G, Role, Transport, MaxFrame,
                                        typename B::cont>>&&>> &&
         ...);
};

template <class Visitor, class Head, class G, class Role, class Transport,
          std::size_t MaxFrame, class Local>
struct mp_match_return {
    using return_type = void;
    using value_type = void;
    static constexpr bool flatten = false;
    // True so only the head-kind assert fires on misuse.
    static constexpr bool all_invocable = true;
    static constexpr bool uniform_return = true;
    static constexpr bool loop_unified = false;
    static constexpr bool loop_conflict = false;
    using loop_ep = mp_endpoint<G, Role, Transport, MaxFrame, Local>;
    using loop_r = void;
};

template <class Visitor, class From, class... B, class G, class Role,
          class Transport, std::size_t MaxFrame, class Local>
struct mp_match_return<Visitor, loffer<From, B...>, G, Role, Transport,
                       MaxFrame, Local>
    : mp_match_traits<Visitor, G, Role, Transport, MaxFrame, Local, B...> {
};

}  // namespace detail

template <class G, class Role, class Transport, std::size_t MaxFrame,
          class Local>
class mp_endpoint {
    static_assert(detail::is_local_protocol_v<Local>,
                  "parley: local protocol is not built from parley "
                  "local combinators");
    static_assert(detail::lvars_bound_v<Local>,
                  "parley: lvar<...> used outside its lrec<...>");
    static_assert(detail::lchoices_distinct_v<Local>,
                  "parley: duplicate branch label in lselect/loffer");
    static_assert(detail::mp_transport_shape_v<Transport>,
                  "parley: multiparty transport must provide "
                  "bool send_to(std::size_t, const std::uint8_t*, "
                  "std::size_t) and parley::recv_outcome "
                  "recv_from(std::size_t, std::uint8_t*, std::size_t)");
    // Instantiating the head forces the unguarded-recursion check.
    static_assert(sizeof(detail::lhead_t<Local>) > 0,
                  "parley: invalid local protocol");

    using roles_list = typename G::roles_list;

public:
    using global_protocol = G;
    using role = Role;
    using local_protocol = Local;
    static constexpr std::size_t role_index =
        detail::role_index_v<Role, roles_list>;

    mp_endpoint() = default;
    explicit mp_endpoint(Transport channel)
        : state_(std::move(channel)) {}

    mp_endpoint(mp_endpoint&&) = default;
    mp_endpoint& operator=(mp_endpoint&&) = default;
    mp_endpoint(const mp_endpoint&) = delete;
    mp_endpoint& operator=(const mp_endpoint&) = delete;
    ~mp_endpoint() = default;

    static mp_endpoint adopt(detail::mp_endpoint_state<Transport>&& state) {
        return mp_endpoint(std::move(state));
    }

    bool alive() const noexcept { return state_.alive(); }

    // Value form: pass a role instance (send_to(Server{}, msg))
    // so the role is deduced; equivalent to send_to<Server>(msg).
    template <class To, class Msg>
    [[nodiscard]] auto send_to(To, Msg&& msg) && -> result<
        mp_endpoint<G, Role, Transport, MaxFrame, detail::lnext_t<Local>>> {
        return std::move(*this).template send_to<std::decay_t<To>>(
            std::forward<Msg>(msg));
    }

    template <class To, class Msg>
    [[nodiscard]] PARLEY_DETAIL_NOINLINE auto send_to(Msg&& msg) && -> result<
        mp_endpoint<G, Role, Transport, MaxFrame, detail::lnext_t<Local>>> {
        detail::assert_lsend_head<Local>();
        static_assert(
            detail::lhead_kind_v<Local> != detail::lhead_kind::send ||
                std::is_same_v<To, detail::lhead_role_t<Local>>,
            "parley: protocol expects send to a different role here");
        static_assert(
            detail::lhead_kind_v<Local> != detail::lhead_kind::send ||
                !std::is_same_v<To, detail::lhead_role_t<Local>> ||
                std::is_constructible_v<detail::lhead_msg_t<Local>, Msg&&>,
            "parley: wrong message type for send_to; the protocol's "
            "next send to this role carries a different type");
        detail::assert_message_codec<detail::lhead_msg_t<Local>>();
        if (!state_.core.alive) return error::invalid_state;
        state_.core.alive = false;
        if constexpr (detail::has_codec_v<detail::lhead_msg_t<Local>> &&
                      std::is_same_v<To, detail::lhead_role_t<Local>> &&
                      std::is_constructible_v<detail::lhead_msg_t<Local>,
                                              Msg&&>) {
            constexpr std::size_t peer =
                detail::role_index_v<To, roles_list>;
            if constexpr (std::is_same_v<std::decay_t<Msg>,
                                         detail::lhead_msg_t<Local>>) {
                if (auto r = detail::mp_core_send<Transport,
                                                  detail::lhead_msg_t<Local>,
                                                  MaxFrame>(state_, peer,
                                                            msg);
                    !r) {
                    return r.error_info();
                }
            } else {
                detail::lhead_msg_t<Local> converted(
                    std::forward<Msg>(msg));
                if (auto r = detail::mp_core_send<Transport,
                                                  detail::lhead_msg_t<Local>,
                                                  MaxFrame>(state_, peer,
                                                            converted);
                    !r) {
                    return r.error_info();
                }
            }
        }
        return take_next<detail::lnext_t<Local>>();
    }

    // Value form: pass a role instance (recv_from(Server{}))
    // so the role is deduced; equivalent to recv_from<Server>().
    template <class From>
    [[nodiscard]] auto recv_from(From) && -> result<received<
        std::conditional_t<detail::lhead_kind_v<Local> ==
                               detail::lhead_kind::recv,
                           detail::lhead_msg_t<Local>, std::monostate>,
        mp_endpoint<G, Role, Transport, MaxFrame, detail::lnext_t<Local>>>> {
        return std::move(*this).template recv_from<std::decay_t<From>>();
    }

    template <class From>
    [[nodiscard]] PARLEY_DETAIL_NOINLINE auto recv_from() && -> result<received<
        std::conditional_t<detail::lhead_kind_v<Local> ==
                               detail::lhead_kind::recv,
                           detail::lhead_msg_t<Local>, std::monostate>,
        mp_endpoint<G, Role, Transport, MaxFrame, detail::lnext_t<Local>>>> {
        detail::assert_lrecv_head<Local>();
        static_assert(
            detail::lhead_kind_v<Local> != detail::lhead_kind::recv ||
                std::is_same_v<From, detail::lhead_role_t<Local>>,
            "parley: protocol expects recv from a different role here");
        detail::assert_message_codec<detail::lhead_msg_t<Local>>();
        if (!state_.core.alive) return error::invalid_state;
        state_.core.alive = false;
        if constexpr (detail::has_codec_v<detail::lhead_msg_t<Local>> &&
                      std::is_same_v<From, detail::lhead_role_t<Local>>) {
            constexpr std::size_t peer =
                detail::role_index_v<From, roles_list>;
            auto decoded = detail::mp_core_recv<Transport,
                                                detail::lhead_msg_t<Local>,
                                                MaxFrame>(state_, peer);
            if (!decoded) {
                if (decoded.error() == error::would_block) {
                    state_.core.alive = true;
                }
                return decoded.error_info();
            }
            return received<
                std::conditional_t<detail::lhead_kind_v<Local> ==
                                       detail::lhead_kind::recv,
                                   detail::lhead_msg_t<Local>,
                                   std::monostate>,
                mp_endpoint<G, Role, Transport, MaxFrame,
                            detail::lnext_t<Local>>>{
                std::move(decoded).value(),
                take_next<detail::lnext_t<Local>>()};
        } else {
            return error::decode_failed;
        }
    }

    template <class Label>
    [[nodiscard]] auto select(Label) && -> result<mp_endpoint<
        G, Role, Transport, MaxFrame,
        detail::lbranch_cont_t<Local, std::decay_t<Label>>>> {
        return std::move(*this).template select<std::decay_t<Label>>();
    }

    template <class Label>
    [[nodiscard]] PARLEY_DETAIL_NOINLINE auto select() && -> result<mp_endpoint<
        G, Role, Transport, MaxFrame,
        detail::lbranch_cont_t<Local, Label>>> {
        detail::assert_lselect_head<Local>();
        static_assert(detail::lhead_kind_v<Local> !=
                              detail::lhead_kind::select ||
                          detail::lbranch_index_v<Local, Label> !=
                              static_cast<std::size_t>(-1),
                      "parley: select label is not a branch of this "
                      "protocol choice");
        if (!state_.core.alive) return error::invalid_state;
        state_.core.alive = false;
        if (auto r = detail::send_index_to_all<
                Transport, roles_list,
                detail::lselect_recipients_t<Local>>::run(
                state_,
                static_cast<std::uint32_t>(
                    detail::lbranch_index_v<Local, Label>));
            !r) {
            return r.error_info();
        }
        return take_next<detail::lbranch_cont_t<Local, Label>>();
    }

    [[nodiscard]] PARLEY_DETAIL_NOINLINE auto offer() && -> result<
        detail::mp_offer_variant_t<Local, G, Role, Transport, MaxFrame>> {
        detail::assert_loffer_head<Local>();
        if (!state_.core.alive) return error::invalid_state;
        state_.core.alive = false;
        using peer_role = std::conditional_t<
            detail::lhead_kind_v<Local> == detail::lhead_kind::offer,
            detail::lhead_role_t<Local>, detail::first_role_t<roles_list>>;
        constexpr std::size_t peer =
            detail::role_index_v<peer_role, roles_list>;
        auto index = detail::mp_core_recv_index<Transport, MaxFrame>(
            state_, peer, detail::lbranch_count_v<Local>);
        if (!index) {
            if (index.error() == error::would_block) {
                state_.core.alive = true;
            }
            return index.error_info();
        }
        return detail::make_mp_offered<detail::lhead_t<Local>, G, Role,
                                       Transport, MaxFrame>::make(
            index.value(), std::move(state_));
    }

    template <class Visitor>
    [[nodiscard]] auto match(Visitor&& visitor) && -> result<
        typename detail::mp_match_return<std::decay_t<Visitor>,
                                         detail::lhead_t<Local>, G, Role,
                                         Transport, MaxFrame,
                                         Local>::value_type> {
        detail::assert_loffer_head<Local>();
        using traits = detail::mp_match_return<std::decay_t<Visitor>,
                                               detail::lhead_t<Local>, G,
                                               Role, Transport, MaxFrame,
                                               Local>;
        static_assert(traits::all_invocable,
                      "parley: offer handler missing: the visitor must "
                      "be callable with every branch of this offer");
        static_assert(!traits::loop_conflict,
                      "parley: loop outcome handlers disagree on the "
                      "loop result type");
        static_assert(traits::uniform_return || traits::loop_unified ||
                          traits::loop_conflict,
                      "parley: offer handlers must all return the same "
                      "type");
        auto offered_r = std::move(*this).offer();
        if (!offered_r) return offered_r.error_info();
        if constexpr (traits::all_invocable &&
                      (traits::uniform_return || traits::loop_unified) &&
                      !traits::loop_conflict &&
                      detail::lhead_kind_v<Local> ==
                          detail::lhead_kind::offer) {
            if constexpr (traits::loop_unified) {
                return std::visit(
                    [&](auto&& alt) {
                        return detail::to_loop_result<
                            typename traits::loop_ep,
                            typename traits::loop_r>(
                            visitor(std::move(alt)));
                    },
                    std::move(offered_r).value());
            } else
            if constexpr (std::is_void_v<typename traits::return_type>) {
                std::visit(
                    [&](auto&& alt) { visitor(std::move(alt)); },
                    std::move(offered_r).value());
                return {};
            } else if constexpr (traits::flatten) {
                auto inner = std::visit(
                    [&](auto&& alt) { return visitor(std::move(alt)); },
                    std::move(offered_r).value());
                if (!inner) return inner.error_info();
                if constexpr (std::is_void_v<typename traits::value_type>) {
                    return {};
                } else {
                    return std::move(inner).value();
                }
            } else {
                return std::visit(
                    [&](auto&& alt) { return visitor(std::move(alt)); },
                    std::move(offered_r).value());
            }
        } else {
            return error::invalid_state;
        }
    }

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
    template <class, class, class, std::size_t, class>
    friend class mp_endpoint;

    explicit mp_endpoint(detail::mp_endpoint_state<Transport>&& state)
        : state_(std::move(state)) {
        state_.core.alive = true;
    }

    template <class Next>
    mp_endpoint<G, Role, Transport, MaxFrame, Next> take_next() {
        return mp_endpoint<G, Role, Transport, MaxFrame, Next>(
            std::move(state_));
    }

    detail::mp_endpoint_state<Transport> state_;
};

// Tag for make_mp_session: channels report would_block
// instead of waiting, for single-threaded polling drivers.
inline constexpr struct nonblocking_t {
} nonblocking;

namespace detail {

template <class G, class... Rs>
auto make_mp_session_impl(roles<Rs...>, bool blocking) {
    mp_memory_hub hub(sizeof...(Rs));
    auto make_one = [&](auto role_tag) {
        using R = typename decltype(role_tag)::type;
        mp_channel channel = hub.channel(role_index_v<R, roles<Rs...>>);
        channel.set_blocking(blocking);
        return mp_endpoint<G, R>(std::move(channel));
    };
    return std::tuple<mp_endpoint<G, Rs>...>{
        make_one(type_tag<Rs>{})...};
}

}  // namespace detail

// A session over an in-memory hub: one endpoint per role,
// in roles-list order.
template <class G>
auto make_mp_session() {
    return detail::make_mp_session_impl<G>(typename G::roles_list{}, true);
}

template <class G>
auto make_mp_session(nonblocking_t) {
    return detail::make_mp_session_impl<G>(typename G::roles_list{}, false);
}

}  // namespace parley
