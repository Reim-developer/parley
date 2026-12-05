#pragma once

// Multiparty async endpoints and the in-memory async
// hub session.

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <tuple>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>
#include <parley/async_core.hxx>
#include <parley/async_loop.hxx>
#include <parley/codec.hxx>
#include <parley/framing.hxx>
#include <parley/global.hxx>
#include <parley/local.hxx>
#include <parley/mp_endpoint.hxx>
#include <parley/outcome.hxx>
#include <parley/projection.hxx>
#include <parley/result.hxx>
#if PARLEY_DETAIL_ASYNC_AVAILABLE

namespace parley {

// --- multiparty async endpoints ------------------------------
//
// async_mp_endpoint<G, Role, T> mirrors mp_endpoint with
// awaitable operations over a role-addressed async
// transport (async_send_to/async_recv_from; see the
// transport contract at the top of this header).
// Selection frames go to every recipient role, in
// roles-list order, as in the synchronous endpoint.

namespace detail {

template <class Roles, class Recipients>
struct recipient_indices;

template <class Roles, class... Rs>
struct recipient_indices<Roles, roles<Rs...>> {
    static std::vector<std::size_t> get() {
        return {role_index_v<Rs, Roles>...};
    }
};

// Offer variant construction for async multiparty
// endpoints, mirroring the synchronous mp machinery.
template <class Head, class G, class Role, class T, std::size_t MaxFrame>
struct async_mp_offer_variant {
    using type = std::variant<std::monostate>;
};

}  // namespace detail

class async_mp_channel;

template <class G, class Role, class T = async_mp_channel,
          std::size_t MaxFrame = default_max_frame,
          class Local = project_t<G, Role>>
class async_mp_endpoint;

namespace detail {

template <class From, class... B, class G, class Role, class T,
          std::size_t MaxFrame>
struct async_mp_offer_variant<loffer<From, B...>, G, Role, T, MaxFrame> {
    using type = std::variant<mp_offered<
        typename B::label,
        async_mp_endpoint<G, Role, T, MaxFrame, typename B::cont>>...>;
};

template <class P, class G, class Role, class T, std::size_t MaxFrame>
using async_mp_offer_variant_t =
    typename async_mp_offer_variant<lhead_t<P>, G, Role, T, MaxFrame>::type;

template <class Variant, class G, class Role, class T, std::size_t MaxFrame,
          class... B>
struct async_mp_offer_maker;

template <class Variant, class G, class Role, class T, std::size_t MaxFrame,
          class B0, class... Rest>
struct async_mp_offer_maker<Variant, G, Role, T, MaxFrame, B0, Rest...> {
    static Variant make(std::size_t index, mp_channel_adapter<T>&& channel) {
        if (index == 0) {
            return Variant{mp_offered<
                typename B0::label,
                async_mp_endpoint<G, Role, T, MaxFrame, typename B0::cont>>{
                async_mp_endpoint<G, Role, T, MaxFrame,
                                  typename B0::cont>::adopt(
                    std::move(channel))}};
        }
        return async_mp_offer_maker<Variant, G, Role, T, MaxFrame,
                                    Rest...>::make(index - 1,
                                                   std::move(channel));
    }
};

template <class Variant, class G, class Role, class T, std::size_t MaxFrame>
struct async_mp_offer_maker<Variant, G, Role, T, MaxFrame> {
    static Variant make(std::size_t, mp_channel_adapter<T>&&) {
        // Unreachable: co_offer validates the index first.
        std::abort();
    }
};

template <class Head, class G, class Role, class T, std::size_t MaxFrame>
struct async_make_mp_offered {
    using variant_type = std::variant<std::monostate>;
    static variant_type make(std::size_t, mp_channel_adapter<T>&&) {
        // Unreachable: co_offer asserts the head is an offer.
        std::abort();
    }
};

template <class From, class... B, class G, class Role, class T,
          std::size_t MaxFrame>
struct async_make_mp_offered<loffer<From, B...>, G, Role, T, MaxFrame> {
    using variant_type =
        async_mp_offer_variant_t<loffer<From, B...>, G, Role, T, MaxFrame>;
    static variant_type make(std::size_t index,
                             mp_channel_adapter<T>&& channel) {
        return async_mp_offer_maker<variant_type, G, Role, T, MaxFrame,
                                    B...>::make(index, std::move(channel));
    }
};

// co_match traits for multiparty offers, mirroring the
// binary async traits on awaited handler returns.
template <class Visitor, class G, class Role, class T, std::size_t MaxFrame,
          class Local, class... B>
struct async_mp_match_traits {
    using first_branch = typename first_of<B...>::type;
    using first_alt = mp_offered<
        typename first_branch::label,
        async_mp_endpoint<G, Role, T, MaxFrame, typename first_branch::cont>>;
    using return_type =
        awaited_t<safe_invoke_result_t<Visitor&, first_alt&&>>;

    using unify = loop_unify<awaited_t<safe_invoke_result_t<
        Visitor&,
        mp_offered<typename B::label,
                   async_mp_endpoint<G, Role, T, MaxFrame,
                                     typename B::cont>>&&>>...>;
    static constexpr bool loop_unified =
        unify::all_shaped && unify::has_ep && unify::has_r &&
        !unify::ep_conflict && !unify::r_conflict;
    static constexpr bool loop_conflict =
        unify::all_shaped && !unify::ep_conflict && unify::r_conflict;
    using loop_ep =
        std::conditional_t<unify::has_ep, typename unify::ep_type,
                           async_mp_endpoint<G, Role, T, MaxFrame, Local>>;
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
                        async_mp_endpoint<G, Role, T, MaxFrame,
                                          typename B::cont>>&&> &&
         ...);

    static constexpr bool uniform_return =
        !all_invocable ||
        (std::is_same_v<
             return_type,
             awaited_t<safe_invoke_result_t<
                 Visitor&,
                 mp_offered<typename B::label,
                            async_mp_endpoint<G, Role, T, MaxFrame,
                                              typename B::cont>>&&>>> &&
         ...);
};

template <class Visitor, class Head, class G, class Role, class T,
          std::size_t MaxFrame, class Local>
struct async_mp_match_return {
    using return_type = void;
    using value_type = void;
    static constexpr bool flatten = false;
    static constexpr bool all_invocable = true;
    static constexpr bool uniform_return = true;
    static constexpr bool loop_unified = false;
    static constexpr bool loop_conflict = false;
    using loop_ep = async_mp_endpoint<G, Role, T, MaxFrame, Local>;
    using loop_r = void;
};

template <class Visitor, class From, class... B, class G, class Role,
          class T, std::size_t MaxFrame, class Local>
struct async_mp_match_return<Visitor, loffer<From, B...>, G, Role, T,
                             MaxFrame, Local>
    : async_mp_match_traits<Visitor, G, Role, T, MaxFrame, Local, B...> {};

template <class G, class Role, class T, std::size_t MaxFrame, class Local,
          class Visitor>
auto co_mp_match_impl(async_mp_endpoint<G, Role, T, MaxFrame, Local> ep,
                      Visitor visitor, cancellation_token token)
    -> task<result<typename async_mp_match_return<
        std::decay_t<Visitor>, lhead_t<Local>, G, Role, T, MaxFrame,
        Local>::value_type>> {
    using traits = async_mp_match_return<std::decay_t<Visitor>,
                                         lhead_t<Local>, G, Role, T,
                                         MaxFrame, Local>;
    using value_type = typename traits::value_type;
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
    auto offered_r = co_await std::move(ep).co_offer(std::move(token));
    if (!offered_r) co_return offered_r.error_info();
    if constexpr (traits::all_invocable &&
                  (traits::uniform_return || traits::loop_unified) &&
                  !traits::loop_conflict &&
                  lhead_kind_v<Local> == lhead_kind::offer) {
        auto variant = std::move(offered_r).value();
        co_return co_await std::visit(
            [&](auto&& alt) -> task<result<value_type>> {
                if constexpr (std::is_void_v<typename traits::return_type>) {
                    co_await run_handler_void(visitor, std::move(alt));
                    co_return result<value_type>{};
                } else {
                    auto u = visitor(std::move(alt));
                    auto awaited = co_await await_or_value(
                        std::move(u),
                        is_task<std::decay_t<decltype(u)>>{});
                    if constexpr (traits::loop_unified) {
                        co_return to_loop_result<typename traits::loop_ep,
                                                 typename traits::loop_r>(
                            std::move(awaited));
                    } else if constexpr (traits::flatten) {
                        if (!awaited) co_return awaited.error_info();
                        if constexpr (std::is_void_v<value_type>) {
                            co_return result<value_type>{};
                        } else {
                            co_return std::move(awaited).value();
                        }
                    } else {
                        co_return std::move(awaited);
                    }
                }
            },
            std::move(variant));
    } else {
        co_return error::invalid_state;
    }
}

}  // namespace detail

template <class G, class Role, class T, std::size_t MaxFrame, class Local>
class async_mp_endpoint {
    static_assert(detail::is_local_protocol_v<Local>,
                  "parley: local protocol is not built from parley "
                  "local combinators");
    static_assert(detail::lvars_bound_v<Local>,
                  "parley: lvar<...> used outside its lrec<...>");
    static_assert(detail::lchoices_distinct_v<Local>,
                  "parley: duplicate branch label in lselect/loffer");
    static_assert(detail::async_mp_transport_shape_v<T>,
                  "parley: async multiparty transport must provide "
                  "async_send_to(std::size_t, const std::uint8_t*, "
                  "std::size_t, completion) and "
                  "async_recv_from(std::size_t, std::uint8_t*, "
                  "std::size_t, completion)");
    static_assert(sizeof(detail::lhead_t<Local>) > 0,
                  "parley: invalid local protocol");

    using roles_list = typename G::roles_list;
    using channel_type = detail::mp_channel_adapter<T>;
    using state_type = detail::async_op_state<channel_type>;

public:
    using global_protocol = G;
    using role = Role;
    using local_protocol = Local;
    using transport_type = T;
    static constexpr std::size_t role_index =
        detail::role_index_v<Role, roles_list>;
    static constexpr std::size_t max_frame = MaxFrame;

    async_mp_endpoint() = default;

    explicit async_mp_endpoint(T channel)
        : channel_(channel_type{std::move(channel)}) {}

    async_mp_endpoint(async_mp_endpoint&& other) noexcept(
        std::is_nothrow_move_constructible_v<T>)
        : channel_(std::move(other.channel_)), alive_(other.alive_) {
        other.alive_ = false;
    }

    async_mp_endpoint& operator=(async_mp_endpoint&& other) noexcept(
        std::is_nothrow_move_assignable_v<T>) {
        if (this != &other) {
            channel_ = std::move(other.channel_);
            alive_ = other.alive_;
            other.alive_ = false;
        }
        return *this;
    }

    async_mp_endpoint(const async_mp_endpoint&) = delete;
    async_mp_endpoint& operator=(const async_mp_endpoint&) = delete;
    ~async_mp_endpoint() = default;

    static async_mp_endpoint adopt(channel_type&& channel) {
        return async_mp_endpoint(std::move(channel), adopt_tag{});
    }

    bool alive() const noexcept { return alive_; }

    template <class To, class Msg>
    [[nodiscard]] auto co_send_to(To, Msg&& msg,
                                  cancellation_token token = {}) && {
        return std::move(*this).template co_send_to<std::decay_t<To>>(
            std::forward<Msg>(msg), std::move(token));
    }

    template <class To, class Msg>
    [[nodiscard]] auto co_send_to(Msg&& msg,
                                  cancellation_token token = {}) && {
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
        auto st = make_state();
        if (!alive_) {
            st->finish(error_info{error::invalid_state, 0, 0});
        } else if constexpr (detail::has_codec_v<
                                 detail::lhead_msg_t<Local>> &&
                             std::is_same_v<To,
                                            detail::lhead_role_t<Local>> &&
                             std::is_constructible_v<
                                 detail::lhead_msg_t<Local>, Msg&&>) {
            encode_frame(st, std::forward<Msg>(msg));
            st->send_peers = {detail::role_index_v<To, roles_list>};
        }
        alive_ = false;
        using next =
            async_mp_endpoint<G, Role, T, MaxFrame, detail::lnext_t<Local>>;
        auto build = [](channel_type&& ch) -> result<next> {
            return next::adopt(std::move(ch));
        };
        return detail::send_awaitable<channel_type, decltype(build)>{
            st, std::move(token), build};
    }

    template <class From>
    [[nodiscard]] auto co_recv_from(From,
                                    cancellation_token token = {}) && {
        return std::move(*this).template co_recv_from<std::decay_t<From>>(
            std::move(token));
    }

    template <class From>
    [[nodiscard]] auto co_recv_from(cancellation_token token = {}) && {
        detail::assert_lrecv_head<Local>();
        static_assert(
            detail::lhead_kind_v<Local> != detail::lhead_kind::recv ||
                std::is_same_v<From, detail::lhead_role_t<Local>>,
            "parley: protocol expects recv from a different role here");
        detail::assert_message_codec<detail::lhead_msg_t<Local>>();
        auto st = make_state();
        st->max_frame = MaxFrame;
        st->peer = detail::role_index_v<From, roles_list>;
        if (!alive_) {
            st->finish(error_info{error::invalid_state, 0, 0});
        } else if constexpr (!detail::has_codec_v<
                                 detail::lhead_msg_t<Local>> ||
                             !std::is_same_v<
                                 From, detail::lhead_role_t<Local>>) {
            st->finish(error_info{error::decode_failed, 0, 0});
        }
        alive_ = false;
        using msg_type = std::conditional_t<
            detail::lhead_kind_v<Local> == detail::lhead_kind::recv,
            detail::lhead_msg_t<Local>, std::monostate>;
        using next =
            async_mp_endpoint<G, Role, T, MaxFrame, detail::lnext_t<Local>>;
        auto build = [](channel_type&& ch,
                        std::vector<std::uint8_t>&& payload)
            -> result<received<msg_type, next>> {
            if constexpr (detail::has_codec_v<msg_type>) {
                auto decoded =
                    codec<msg_type>::decode(payload.data(), payload.size());
                if (!decoded) {
                    error_info info = decoded.error_info();
                    if (info.observed == 0) {
                        info.observed = detail::context_u32(payload.size());
                    }
                    return info;
                }
                return received<msg_type, next>{
                    std::move(decoded).value(), next::adopt(std::move(ch))};
            } else {
                return error_info{error::decode_failed, 0, 0};
            }
        };
        return detail::recv_awaitable<channel_type, decltype(build)>{
            st, std::move(token), build};
    }

    template <class Label>
    [[nodiscard]] auto co_select(Label,
                                 cancellation_token token = {}) && {
        return std::move(*this).template co_select<std::decay_t<Label>>(
            std::move(token));
    }

    template <class Label>
    [[nodiscard]] auto co_select(cancellation_token token = {}) && {
        detail::assert_lselect_head<Local>();
        static_assert(detail::lhead_kind_v<Local> !=
                              detail::lhead_kind::select ||
                          detail::lbranch_index_v<Local, Label> !=
                              static_cast<std::size_t>(-1),
                      "parley: select label is not a branch of this "
                      "protocol choice");
        auto st = make_state();
        if (!alive_) {
            st->finish(error_info{error::invalid_state, 0, 0});
        } else {
            st->frame.resize(8);
            detail::store_le32(st->frame.data(), 4);
            detail::store_le32(
                st->frame.data() + 4,
                static_cast<std::uint32_t>(
                    detail::lbranch_index_v<Local, Label>));
            st->send_peers = detail::recipient_indices<
                roles_list, detail::lselect_recipients_t<Local>>::get();
        }
        alive_ = false;
        using next = async_mp_endpoint<G, Role, T, MaxFrame,
                                       detail::lbranch_cont_t<Local, Label>>;
        auto build = [](channel_type&& ch) -> result<next> {
            return next::adopt(std::move(ch));
        };
        return detail::send_awaitable<channel_type, decltype(build)>{
            st, std::move(token), build};
    }

    [[nodiscard]] auto co_offer(cancellation_token token = {}) && {
        detail::assert_loffer_head<Local>();
        auto st = make_state();
        st->max_frame = MaxFrame;
        using peer_role = std::conditional_t<
            detail::lhead_kind_v<Local> == detail::lhead_kind::offer,
            detail::lhead_role_t<Local>, detail::first_role_t<roles_list>>;
        st->peer = detail::role_index_v<peer_role, roles_list>;
        if (!alive_) {
            st->finish(error_info{error::invalid_state, 0, 0});
        }
        alive_ = false;
        using variant = detail::async_mp_offer_variant_t<Local, G, Role, T,
                                                         MaxFrame>;
        auto build = [](channel_type&& ch,
                        std::vector<std::uint8_t>&& payload)
            -> result<variant> {
            if (payload.size() != 4) {
                return error_info{error::protocol_violation, 4,
                                  detail::context_u32(payload.size())};
            }
            const std::uint32_t index =
                detail::load_le32(payload.data());
            constexpr std::size_t count = detail::lbranch_count_v<Local>;
            if (index >= count) {
                return error_info{error::protocol_violation,
                                  detail::context_u32(count), index};
            }
            return detail::async_make_mp_offered<detail::lhead_t<Local>, G,
                                                 Role, T, MaxFrame>::make(
                index, std::move(ch));
        };
        return detail::recv_awaitable<channel_type, decltype(build)>{
            st, std::move(token), build};
    }

    template <class Visitor>
    [[nodiscard]] auto co_match(Visitor&& visitor,
                                cancellation_token token = {}) && {
        detail::assert_loffer_head<Local>();
        return detail::co_mp_match_impl<G, Role, T, MaxFrame, Local>(
            std::move(*this), std::forward<Visitor>(visitor),
            std::move(token));
    }

    template <class... Hs,
              std::enable_if_t<
                  std::conjunction_v<detail::is_tagged_handler<
                      std::decay_t<Hs>>...>,
                  int> = 0>
    [[nodiscard]] auto co_match(Hs&&... hs) && {
        return std::move(*this).co_match(
            detail::make_overload_set(std::forward<Hs>(hs)...));
    }

private:
    struct adopt_tag {};

    async_mp_endpoint(channel_type&& channel, adopt_tag)
        : channel_(std::move(channel)) {}

    template <class, class, class, std::size_t, class>
    friend class async_mp_endpoint;

    std::shared_ptr<state_type> make_state() {
        return std::make_shared<state_type>(std::move(channel_));
    }

    template <class Msg>
    void encode_frame(std::shared_ptr<state_type>& st, Msg&& msg) {
        using msg_type = detail::lhead_msg_t<Local>;
        st->frame.resize(4);
        if constexpr (std::is_same_v<std::decay_t<Msg>, msg_type>) {
            detail::encode_into<msg_type>(msg, st->frame);
        } else {
            msg_type converted(std::forward<Msg>(msg));
            detail::encode_into<msg_type>(converted, st->frame);
        }
        const std::size_t payload = st->frame.size() - 4;
        if (payload > MaxFrame) {
            st->finish(error_info{error::frame_too_large,
                                  detail::context_u32(MaxFrame),
                                  detail::context_u32(payload)});
            return;
        }
        detail::store_le32(st->frame.data(),
                           static_cast<std::uint32_t>(payload));
    }

    channel_type channel_;
    bool alive_ = true;
};

// --- in-memory async multiparty hub ---------------------------
//
// Role-addressed channels over per-pair byte queues with
// inline completions, mirroring async_memory_transport:
// sends deliver to the peer pair queue and complete a
// pending receive synchronously; receives complete
// synchronously when bytes are available and stay
// pending otherwise. close() (or destruction) completes
// pending receives from this role with closed; abort()
// completes this channel's pending receives with closed.
// Thread-safe: hub state is mutex-guarded and
// completions run outside the lock.

namespace detail {

struct async_mp_hub_state {
    std::mutex mutex;
    std::vector<std::vector<byte_queue>> queues;  // [from][to]
    std::vector<bool> closed;
    struct pending {
        std::uint8_t* buf = nullptr;
        std::size_t size = 0;
        std::function<void(recv_outcome)> done;
        bool active = false;
    };
    std::vector<std::vector<pending>> pend;  // [to][from]
};

}  // namespace detail

class async_mp_channel {
public:
    async_mp_channel() = default;

    async_mp_channel(const async_mp_channel&) = delete;
    async_mp_channel& operator=(const async_mp_channel&) = delete;

    async_mp_channel(async_mp_channel&& other) noexcept
        : hub_(std::move(other.hub_)), self_(other.self_) {}

    async_mp_channel& operator=(async_mp_channel&& other) noexcept {
        if (this != &other) {
            close();
            hub_ = std::move(other.hub_);
            self_ = other.self_;
        }
        return *this;
    }

    ~async_mp_channel() { close(); }

    template <class F>
    void async_send_to(std::size_t role, const std::uint8_t* data,
                       std::size_t size, F&& done) {
        if (!hub_ || role >= hub_->queues.size()) {
            done(false);
            return;
        }
        std::function<void(recv_outcome)> fire;
        recv_outcome outcome{recv_status::error, 0};
        bool sent = false;
        {
            std::lock_guard<std::mutex> lock(hub_->mutex);
            if (!hub_->closed[self_]) {
                sent = true;
                hub_->queues[self_][role].push(data, size);
                fire = take_pending_locked(role, self_, outcome);
            }
        }
        done(sent);
        if (fire) fire(outcome);
    }

    template <class F>
    void async_recv_from(std::size_t role, std::uint8_t* data,
                         std::size_t size, F&& done) {
        if (!hub_ || role >= hub_->queues.size() || size == 0) {
            done(recv_outcome{recv_status::closed, 0});
            return;
        }
        recv_outcome outcome{recv_status::error, 0};
        bool complete_now = false;
        {
            std::lock_guard<std::mutex> lock(hub_->mutex);
            if (!hub_->queues[role][self_].empty()) {
                const std::size_t n =
                    hub_->queues[role][self_].pop(data, size);
                outcome = recv_outcome{recv_status::bytes, n};
                complete_now = true;
            } else if (hub_->closed[role]) {
                outcome = recv_outcome{recv_status::closed, 0};
                complete_now = true;
            } else {
                auto& p = hub_->pend[self_][role];
                p.buf = data;
                p.size = size;
                p.done = std::forward<F>(done);
                p.active = true;
            }
        }
        if (complete_now) done(outcome);
    }

    void abort() {
        if (!hub_) return;
        std::vector<std::function<void(recv_outcome)>> fires;
        {
            std::lock_guard<std::mutex> lock(hub_->mutex);
            for (auto& p : hub_->pend[self_]) {
                if (p.active) {
                    fires.push_back(std::move(p.done));
                    p.active = false;
                }
            }
        }
        for (auto& fire : fires) {
            fire(recv_outcome{recv_status::closed, 0});
        }
    }

    void close() {
        if (!hub_) return;
        std::vector<std::function<void(recv_outcome)>> fires;
        {
            std::lock_guard<std::mutex> lock(hub_->mutex);
            if (hub_->closed[self_]) return;
            hub_->closed[self_] = true;
            for (std::size_t to = 0; to < hub_->pend.size(); ++to) {
                auto& p = hub_->pend[to][self_];
                if (p.active && hub_->queues[self_][to].empty()) {
                    fires.push_back(std::move(p.done));
                    p.active = false;
                }
            }
        }
        for (auto& fire : fires) {
            fire(recv_outcome{recv_status::closed, 0});
        }
    }

    std::size_t role() const noexcept { return self_; }

private:
    friend class async_mp_memory_hub;

    async_mp_channel(std::shared_ptr<detail::async_mp_hub_state> hub,
                     std::size_t self)
        : hub_(std::move(hub)), self_(self) {}

    // Delivers queued bytes (or closed) to the pending
    // receive of `to` from `from`; returns its completion
    // to run unlocked.
    std::function<void(recv_outcome)> take_pending_locked(
        std::size_t to, std::size_t from, recv_outcome& outcome) {
        auto& p = hub_->pend[to][from];
        if (!p.active) return nullptr;
        if (!hub_->queues[from][to].empty()) {
            const std::size_t n = hub_->queues[from][to].pop(p.buf, p.size);
            outcome = recv_outcome{recv_status::bytes, n};
        } else if (hub_->closed[from]) {
            outcome = recv_outcome{recv_status::closed, 0};
        } else {
            return nullptr;
        }
        p.active = false;
        return std::move(p.done);
    }

    std::shared_ptr<detail::async_mp_hub_state> hub_;
    std::size_t self_ = 0;
};

class async_mp_memory_hub {
public:
    explicit async_mp_memory_hub(std::size_t role_count)
        : state_(std::make_shared<detail::async_mp_hub_state>()) {
        state_->queues.assign(role_count,
                              std::vector<detail::byte_queue>(role_count));
        state_->closed.assign(role_count, false);
        state_->pend.assign(
            role_count,
            std::vector<detail::async_mp_hub_state::pending>(role_count));
    }

    async_mp_channel channel(std::size_t role) {
        return async_mp_channel(state_, role);
    }

    std::size_t role_count() const { return state_->queues.size(); }

private:
    std::shared_ptr<detail::async_mp_hub_state> state_;
};

namespace detail {

template <class G, class... Rs>
auto make_async_mp_session_impl(roles<Rs...>) {
    async_mp_memory_hub hub(sizeof...(Rs));
    auto make_one = [&](auto role_tag) {
        using R = typename decltype(role_tag)::type;
        return async_mp_endpoint<G, R, async_mp_channel>(
            hub.channel(role_index_v<R, roles<Rs...>>));
    };
    return std::tuple<async_mp_endpoint<G, Rs, async_mp_channel>...>{
        make_one(type_tag<Rs>{})...};
}

}  // namespace detail

// A session over an in-memory async hub: one endpoint
// per role, in roles-list order.
template <class G>
auto make_async_mp_session() {
    return detail::make_async_mp_session_impl<G>(typename G::roles_list{});
}

}  // namespace parley

#endif  // PARLEY_DETAIL_ASYNC_AVAILABLE
