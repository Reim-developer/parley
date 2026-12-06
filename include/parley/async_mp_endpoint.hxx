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

}  // namespace detail

class async_mp_channel;

template <class G, class Role, class T = async_mp_channel,
          std::size_t MaxFrame = default_max_frame,
          class Local = project_t<G, Role>>
class async_mp_endpoint;

namespace detail {

// Offer alternatives for async multiparty endpoints.
template <class G, class Role, class T, std::size_t MaxFrame>
struct async_mp_offer_alt {
    template <class B>
    using type = mp_offered<
        typename B::label,
        async_mp_endpoint<G, Role, T, MaxFrame, typename B::cont>>;

    template <class B>
    static type<B> make(mp_channel_adapter<T>&& channel) {
        return type<B>{async_mp_endpoint<G, Role, T, MaxFrame,
                                         typename B::cont>::adopt(
            std::move(channel))};
    }
};

// Offer variant construction for async multiparty
// endpoints.
template <class Head, class G, class Role, class T, std::size_t MaxFrame>
struct async_mp_offer_variant {
    using type = std::variant<std::monostate>;
};

template <class From, class... B, class G, class Role, class T,
          std::size_t MaxFrame>
struct async_mp_offer_variant<loffer<From, B...>, G, Role, T, MaxFrame>
    : offer_variant_of<async_mp_offer_alt<G, Role, T, MaxFrame>, B...> {};

template <class P, class G, class Role, class T, std::size_t MaxFrame>
using async_mp_offer_variant_t =
    typename async_mp_offer_variant<lhead_t<P>, G, Role, T, MaxFrame>::type;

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
        return offer_maker_of<async_mp_offer_alt<G, Role, T, MaxFrame>,
                              variant_type, mp_channel_adapter<T>,
                              B...>::make(index, std::move(channel));
    }
};

// co_match traits for multiparty offers, mirroring the
// binary async traits on awaited handler returns.
template <class Visitor, class Head, class G, class Role, class T,
          std::size_t MaxFrame, class Local>
struct async_mp_match_return
    : match_fallback<async_mp_endpoint<G, Role, T, MaxFrame, Local>,
                     true> {};

template <class Visitor, class From, class... B, class G, class Role,
          class T, std::size_t MaxFrame, class Local>
struct async_mp_match_return<Visitor, loffer<From, B...>, G, Role, T,
                             MaxFrame, Local>
    : match_traits_of<
          Visitor, awaited_return,
          async_mp_endpoint<G, Role, T, MaxFrame, Local>,
          mp_offered<typename B::label,
                     async_mp_endpoint<G, Role, T, MaxFrame,
                                       typename B::cont>>...> {};

}  // namespace detail

template <class G, class Role, class T, std::size_t MaxFrame, class Local>
class async_mp_endpoint {
    static_assert(!detail::lhead_is_branch_v<Local>,
                  "parley: invalid local protocol: lbranch<...> "
                  "may only appear inside lselect/loffer");
    static_assert(detail::lchoices_nonempty_v<Local>,
                  "parley: lselect/loffer must declare at least "
                  "one branch");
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

public:
    using global_protocol = G;
    using role = Role;
    using local_protocol = Local;
    using transport_type = T;
    static constexpr std::size_t role_index =
        detail::role_index_v<Role, roles_list>;
    static constexpr std::size_t max_frame = MaxFrame;

    async_mp_endpoint() : alive_(false) {}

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

    // The owned role channel, for transport-level
    // control the protocol layer does not model. Call
    // only while no operation is in flight: an in-flight
    // operation owns the channel, and the reference is
    // valid only while this endpoint object is alive
    // and idle.
    T& transport() & noexcept { return channel_.transport; }
    const T& transport() const& noexcept { return channel_.transport; }

    // Rewraps this endpoint as global protocol G2 at
    // session start, moving the channel unchanged.
    // Requires mp_is_subtype_v<G, G2> and a session-start
    // endpoint (Local is project_t<G, Role>), as in
    // mp_endpoint::coerce. The alive flag is preserved.
    template <class G2>
    [[nodiscard]] async_mp_endpoint<G2, Role, T, MaxFrame> coerce() && {
        assert_mp_subtype<G, G2>();
        static_assert(
            std::is_same_v<Local, project_t<G, Role>>,
            "parley: coerce requires a session-start endpoint; "
            "use coerce_local for mid-session local replacement");
        async_mp_endpoint<G2, Role, T, MaxFrame> out =
            async_mp_endpoint<G2, Role, T, MaxFrame>::adopt(
                std::move(channel_));
        out.alive_ = alive_;
        alive_ = false;
        return out;
    }

    // Rewraps this endpoint with local protocol NewLocal
    // under the same global protocol. Requires
    // lwire_compatible_v<Local, NewLocal>, as in
    // mp_endpoint::coerce_local. The alive flag is
    // preserved.
    template <class NewLocal>
    [[nodiscard]] async_mp_endpoint<G, Role, T, MaxFrame, NewLocal>
    coerce_local() && {
        assert_lwire_compatible<Local, NewLocal>();
        async_mp_endpoint<G, Role, T, MaxFrame, NewLocal> out =
            async_mp_endpoint<G, Role, T, MaxFrame, NewLocal>::adopt(
                std::move(channel_));
        out.alive_ = alive_;
        alive_ = false;
        return out;
    }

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
        if constexpr (detail::lhead_kind_v<Local> ==
                      detail::lhead_kind::send) {
            detail::assert_message_codec<detail::lhead_msg_t<Local>>();
        }
        auto st = detail::begin_op(std::move(channel_), alive_);
        if (alive_) {
            if constexpr (detail::has_codec_v<
                              detail::lhead_msg_t<Local>> &&
                          std::is_same_v<To,
                                         detail::lhead_role_t<Local>> &&
                          std::is_constructible_v<
                              detail::lhead_msg_t<Local>, Msg&&>) {
                detail::encode_frame_into<detail::lhead_msg_t<Local>,
                                          MaxFrame>(
                    *st, std::forward<Msg>(msg));
                st->send_peers = {detail::role_index_v<To, roles_list>};
            }
        }
        alive_ = false;
        // A sender-side frame-limit failure wrote no
        // byte: reclaim the channel so the endpoint
        // stays alive and the send may be retried with
        // a smaller payload. The awaitable still
        // reports the failure.
        if (st->finished.load(std::memory_order_acquire) &&
            st->err.code == error::frame_too_large) {
            channel_ = std::move(st->channel);
            alive_ = true;
        }
        using next =
            async_mp_endpoint<G, Role, T, MaxFrame, detail::lnext_t<Local>>;
        auto build = detail::adopt_builder<next>();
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
        if constexpr (detail::lhead_kind_v<Local> ==
                      detail::lhead_kind::recv) {
            detail::assert_message_codec<detail::lhead_msg_t<Local>>();
        }
        auto st = detail::begin_op(std::move(channel_), alive_);
        st->max_frame = MaxFrame;
        st->peer = detail::role_index_v<From, roles_list>;
        if (alive_) {
            if constexpr (!detail::has_codec_v<
                              detail::lhead_msg_t<Local>> ||
                          !std::is_same_v<From,
                                          detail::lhead_role_t<Local>>) {
                st->finish(error::decode_failed);
            }
        }
        alive_ = false;
        using msg_type = std::conditional_t<
            detail::lhead_kind_v<Local> == detail::lhead_kind::recv,
            detail::lhead_msg_t<Local>, std::monostate>;
        using next =
            async_mp_endpoint<G, Role, T, MaxFrame, detail::lnext_t<Local>>;
        auto build = detail::decode_builder<msg_type, next>();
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
        auto st = detail::begin_op(std::move(channel_), alive_);
        if (alive_) {
            detail::encode_index_frame(
                *st, static_cast<std::uint32_t>(
                         detail::lbranch_index_v<Local, Label>));
            st->send_peers = detail::recipient_indices<
                roles_list, detail::lselect_recipients_t<Local>>::get();
        }
        alive_ = false;
        using next = async_mp_endpoint<G, Role, T, MaxFrame,
                                       detail::lbranch_cont_t<Local, Label>>;
        auto build = detail::adopt_builder<next>();
        return detail::send_awaitable<channel_type, decltype(build)>{
            st, std::move(token), build};
    }

    [[nodiscard]] auto co_offer(cancellation_token token = {}) && {
        detail::assert_loffer_head<Local>();
        auto st = detail::begin_op(std::move(channel_), alive_);
        st->max_frame = MaxFrame;
        using peer_role = std::conditional_t<
            detail::lhead_kind_v<Local> == detail::lhead_kind::offer,
            detail::lhead_role_t<Local>, detail::first_role_t<roles_list>>;
        st->peer = detail::role_index_v<peer_role, roles_list>;
        alive_ = false;
        using variant = detail::async_mp_offer_variant_t<Local, G, Role, T,
                                                         MaxFrame>;
        auto build = detail::offer_builder<
            variant,
            detail::async_make_mp_offered<detail::lhead_t<Local>, G, Role,
                                          T, MaxFrame>,
            detail::lbranch_count_v<Local>>();
        return detail::recv_awaitable<channel_type, decltype(build)>{
            st, std::move(token), build};
    }

    template <class Visitor>
    [[nodiscard]] auto co_match(Visitor&& visitor,
                                cancellation_token token = {}) && {
        detail::assert_loffer_head<Local>();
        using traits = detail::async_mp_match_return<
            std::decay_t<Visitor>, detail::lhead_t<Local>, G, Role, T,
            MaxFrame, Local>;
        return detail::co_match_run<traits>(
            std::move(*this).co_offer(std::move(token)),
            std::forward<Visitor>(visitor));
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
    std::vector<std::vector<async_mailbox>> boxes;  // [to][from]
    std::vector<bool> closed;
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
        if (!hub_ || role >= hub_->boxes.size()) {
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
                fire = hub_->boxes[role][self_].deliver(data, size,
                                                        outcome);
            }
        }
        done(sent);
        if (fire) fire(outcome);
    }

    template <class F>
    void async_recv_from(std::size_t role, std::uint8_t* data,
                         std::size_t size, F&& done) {
        if (!hub_ || role >= hub_->boxes.size() || size == 0) {
            done(recv_outcome{recv_status::closed, 0});
            return;
        }
        recv_outcome outcome{recv_status::error, 0};
        bool complete_now = false;
        {
            std::lock_guard<std::mutex> lock(hub_->mutex);
            complete_now = hub_->boxes[self_][role].recv(
                data, size, std::forward<F>(done), outcome);
        }
        if (complete_now) done(outcome);
    }

    void abort() {
        if (!hub_) return;
        std::vector<std::function<void(recv_outcome)>> fires;
        {
            std::lock_guard<std::mutex> lock(hub_->mutex);
            for (auto& box : hub_->boxes[self_]) {
                if (auto fire = box.abort_pending()) {
                    fires.push_back(std::move(fire));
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
        std::vector<recv_outcome> outcomes;
        {
            std::lock_guard<std::mutex> lock(hub_->mutex);
            if (hub_->closed[self_]) return;
            hub_->closed[self_] = true;
            for (std::size_t to = 0; to < hub_->boxes.size(); ++to) {
                recv_outcome outcome{recv_status::closed, 0};
                if (auto fire =
                        hub_->boxes[to][self_].close_sender(outcome)) {
                    fires.push_back(std::move(fire));
                    outcomes.push_back(outcome);
                }
            }
        }
        for (std::size_t i = 0; i < fires.size(); ++i) {
            fires[i](outcomes[i]);
        }
    }

    std::size_t role() const noexcept { return self_; }

private:
    friend class async_mp_memory_hub;

    async_mp_channel(std::shared_ptr<detail::async_mp_hub_state> hub,
                     std::size_t self)
        : hub_(std::move(hub)), self_(self) {}

    std::shared_ptr<detail::async_mp_hub_state> hub_;
    std::size_t self_ = 0;
};

class async_mp_memory_hub {
public:
    explicit async_mp_memory_hub(std::size_t role_count)
        : state_(std::make_shared<detail::async_mp_hub_state>()) {
        state_->boxes.assign(
            role_count, std::vector<detail::async_mailbox>(role_count));
        state_->closed.assign(role_count, false);
    }

    async_mp_channel channel(std::size_t role) {
        // An out-of-range role yields a closed channel
        // with no hub, as in mp_memory_hub.
        if (role >= state_->boxes.size()) return async_mp_channel{};
        return async_mp_channel(state_, role);
    }

    std::size_t role_count() const { return state_->boxes.size(); }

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
