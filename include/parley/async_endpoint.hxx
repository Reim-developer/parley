#pragma once

// async_endpoint<P, T> and the in-memory async
// transport pair.

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>
#include <parley/async_core.hxx>
#include <parley/codec.hxx>
#include <parley/endpoint.hxx>
#include <parley/framing.hxx>
#include <parley/protocol.hxx>
#include <parley/result.hxx>
#if PARLEY_DETAIL_ASYNC_AVAILABLE

namespace parley {

template <class P, class T, std::size_t MaxFrame = default_max_frame>
class async_endpoint;

namespace detail {

// Offer variant construction for async endpoints,
// mirroring the synchronous offer machinery.
template <class Head, class T, std::size_t MaxFrame>
struct async_offer_variant {
    using type = std::variant<std::monostate>;
};

template <class... B, class T, std::size_t MaxFrame>
struct async_offer_variant<offer<B...>, T, MaxFrame> {
    using type = std::variant<offered<
        typename B::label, async_endpoint<typename B::cont, T, MaxFrame>>...>;
};

template <class Head, class T, std::size_t MaxFrame>
using async_offer_variant_t =
    typename async_offer_variant<Head, T, MaxFrame>::type;

template <class Variant, class T, std::size_t MaxFrame, class... B>
struct async_offer_maker;

template <class Variant, class T, std::size_t MaxFrame, class B0,
          class... Rest>
struct async_offer_maker<Variant, T, MaxFrame, B0, Rest...> {
    static Variant make(std::size_t index, binary_channel<T>&& channel) {
        if (index == 0) {
            return Variant{offered<typename B0::label,
                                   async_endpoint<typename B0::cont, T,
                                                  MaxFrame>>{
                async_endpoint<typename B0::cont, T, MaxFrame>::adopt(
                    std::move(channel))}};
        }
        return async_offer_maker<Variant, T, MaxFrame, Rest...>::make(
            index - 1, std::move(channel));
    }
};

template <class Variant, class T, std::size_t MaxFrame>
struct async_offer_maker<Variant, T, MaxFrame> {
    static Variant make(std::size_t, binary_channel<T>&&) {
        // Unreachable: co_offer validates the index first.
        std::abort();
    }
};

template <class Head, class T, std::size_t MaxFrame>
struct async_make_offered {
    using variant_type = std::variant<std::monostate>;
    static variant_type make(std::size_t, binary_channel<T>&&) {
        // Unreachable: co_offer asserts the head is an offer.
        std::abort();
    }
};

template <class... B, class T, std::size_t MaxFrame>
struct async_make_offered<offer<B...>, T, MaxFrame> {
    using variant_type = async_offer_variant_t<offer<B...>, T, MaxFrame>;
    static variant_type make(std::size_t index,
                             binary_channel<T>&& channel) {
        return async_offer_maker<variant_type, T, MaxFrame, B...>::make(
            index, std::move(channel));
    }
};

}  // namespace detail
// async_endpoint<P, T>: one side of a session, with
// operations as awaitables. Consumption semantics,
// diagnostics, and runtime-failure discipline mirror
// endpoint<P, T>: a failed operation (including
// cancellation) consumes the endpoint; using a consumed
// endpoint yields error::invalid_state.
template <class P, class T, std::size_t MaxFrame>
class async_endpoint {
    static_assert(detail::is_protocol_v<P>,
                  "parley: endpoint protocol is not built from parley "
                  "combinators (send/recv/select/offer/branch/rec/var/end)");
    static_assert(detail::vars_bound_v<P>,
                  "parley: var<...> used outside its rec<...>");
    static_assert(detail::choices_distinct_v<P>,
                  "parley: duplicate branch label in select/offer");
    static_assert(detail::async_transport_shape_v<T>,
                  "parley: async transport must provide "
                  "async_send(const std::uint8_t*, std::size_t, "
                  "completion) and async_recv(std::uint8_t*, "
                  "std::size_t, completion)");
    static_assert(sizeof(detail::head_t<P>) > 0,
                  "parley: invalid protocol");

    using channel_type = detail::binary_channel<T>;
    using state_type = detail::async_op_state<channel_type>;

public:
    using protocol = P;
    using transport_type = T;
    static constexpr std::size_t max_frame = MaxFrame;

    explicit async_endpoint(T transport)
        : channel_(channel_type{std::move(transport)}) {}

    async_endpoint(const async_endpoint&) = delete;
    async_endpoint& operator=(const async_endpoint&) = delete;

    async_endpoint(async_endpoint&& other) noexcept(
        std::is_nothrow_move_constructible_v<T>)
        : channel_(std::move(other.channel_)), alive_(other.alive_) {
        other.alive_ = false;
    }

    async_endpoint& operator=(async_endpoint&& other) noexcept(
        std::is_nothrow_move_assignable_v<T>) {
        if (this != &other) {
            channel_ = std::move(other.channel_);
            alive_ = other.alive_;
            other.alive_ = false;
        }
        return *this;
    }

    ~async_endpoint() = default;

    // Constructs an endpoint adopting the channel of a
    // consumed endpoint. Used by the offer machinery.
    static async_endpoint adopt(channel_type&& channel) {
        return async_endpoint(std::move(channel), adopt_tag{});
    }

    bool alive() const noexcept { return alive_; }

    template <class Msg>
    [[nodiscard]] auto co_send(Msg&& msg,
                               cancellation_token token = {}) && {
        detail::assert_send_head<P>();
        static_assert(
            detail::head_kind_v<P> != detail::head_kind::send ||
                std::is_constructible_v<detail::head_msg_t<P>, Msg&&>,
            "parley: wrong message type for send; the protocol's next "
            "send carries a different type");
        detail::assert_message_codec<detail::head_msg_t<P>>();
        auto st = make_state();
        if (!alive_) {
            st->finish(error_info{error::invalid_state, 0, 0});
        } else if constexpr (detail::has_codec_v<detail::head_msg_t<P>> &&
                             std::is_constructible_v<
                                 detail::head_msg_t<P>, Msg&&>) {
            encode_frame(st, std::forward<Msg>(msg));
        }
        alive_ = false;
        using next = async_endpoint<detail::next_t<P>, T, MaxFrame>;
        auto build = [](channel_type&& ch) -> result<next> {
            return next::adopt(std::move(ch));
        };
        return detail::send_awaitable<channel_type, decltype(build)>{
            st, std::move(token), build};
    }

    [[nodiscard]] auto co_recv(cancellation_token token = {}) && {
        detail::assert_recv_head<P>();
        detail::assert_message_codec<detail::head_msg_t<P>>();
        auto st = make_state();
        st->max_frame = MaxFrame;
        if (!alive_) {
            st->finish(error_info{error::invalid_state, 0, 0});
        } else if constexpr (!detail::has_codec_v<detail::head_msg_t<P>>) {
            st->finish(error_info{error::decode_failed, 0, 0});
        }
        alive_ = false;
        using msg_type = std::conditional_t<
            detail::head_kind_v<P> == detail::head_kind::recv,
            detail::head_msg_t<P>, std::monostate>;
        using next = async_endpoint<detail::next_t<P>, T, MaxFrame>;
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
        detail::assert_select_head<P>();
        static_assert(detail::head_kind_v<P> != detail::head_kind::select ||
                          detail::branch_index_v<P, Label> !=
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
                    detail::branch_index_v<P, Label>));
            st->send_peers = {0};
        }
        alive_ = false;
        using next = async_endpoint<detail::branch_cont_t<P, Label>, T,
                                    MaxFrame>;
        auto build = [](channel_type&& ch) -> result<next> {
            return next::adopt(std::move(ch));
        };
        return detail::send_awaitable<channel_type, decltype(build)>{
            st, std::move(token), build};
    }

    [[nodiscard]] auto co_offer(cancellation_token token = {}) && {
        detail::assert_offer_head<P>();
        auto st = make_state();
        st->max_frame = MaxFrame;
        if (!alive_) {
            st->finish(error_info{error::invalid_state, 0, 0});
        }
        alive_ = false;
        using variant = detail::async_offer_variant_t<detail::head_t<P>, T,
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
            constexpr std::size_t count = detail::branch_count_v<P>;
            if (index >= count) {
                return error_info{error::protocol_violation,
                                  detail::context_u32(count), index};
            }
            return detail::async_make_offered<detail::head_t<P>, T,
                                              MaxFrame>::make(
                index, std::move(ch));
        };
        return detail::recv_awaitable<channel_type, decltype(build)>{
            st, std::move(token), build};
    }

    template <class Visitor>
    [[nodiscard]] auto co_match(Visitor&& visitor,
                                cancellation_token token = {}) &&;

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

    async_endpoint(channel_type&& channel, adopt_tag)
        : channel_(std::move(channel)) {}

    template <class, class, std::size_t>
    friend class async_endpoint;

    std::shared_ptr<state_type> make_state() {
        return std::make_shared<state_type>(std::move(channel_));
    }

    template <class Msg>
    void encode_frame(std::shared_ptr<state_type>& st, Msg&& msg) {
        using msg_type = detail::head_msg_t<P>;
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
        st->send_peers = {0};
    }

    channel_type channel_;
    bool alive_ = true;
};

// --- in-memory async transport ------------------------------
//
// Two ends connected by byte queues. Completions run
// inline: async_send delivers to the peer's inbox and
// completes a pending peer receive synchronously;
// async_recv completes synchronously when bytes are
// available and stays pending otherwise. close() (or
// destruction) completes the peer's pending receive with
// closed once its inbox is drained; abort() completes
// this end's pending receive with closed. Thread-safe:
// state is mutex-guarded and completions run outside
// the lock.

class async_memory_transport {
public:
    async_memory_transport() = default;

    async_memory_transport(const async_memory_transport&) = delete;
    async_memory_transport& operator=(const async_memory_transport&) =
        delete;

    async_memory_transport(async_memory_transport&& other) noexcept
        : state_(std::move(other.state_)), side_(other.side_) {}

    async_memory_transport& operator=(
        async_memory_transport&& other) noexcept {
        if (this != &other) {
            close();
            state_ = std::move(other.state_);
            side_ = other.side_;
        }
        return *this;
    }

    ~async_memory_transport() { close(); }

    template <class F>
    void async_send(const std::uint8_t* data, std::size_t size, F&& done) {
        if (!state_) {
            done(false);
            return;
        }
        std::function<void(recv_outcome)> fire;
        recv_outcome outcome{recv_status::error, 0};
        bool sent = false;
        {
            std::lock_guard<std::mutex> lock(state_->mutex);
            if (!state_->closed[side_]) {
                sent = true;
                state_->inbox[1 - side_].push(data, size);
                fire = take_pending_locked(1 - side_, outcome);
            }
        }
        done(sent);
        if (fire) fire(outcome);
    }

    template <class F>
    void async_recv(std::uint8_t* data, std::size_t size, F&& done) {
        if (!state_ || size == 0) {
            done(recv_outcome{recv_status::closed, 0});
            return;
        }
        recv_outcome outcome{recv_status::error, 0};
        bool complete_now = false;
        {
            std::lock_guard<std::mutex> lock(state_->mutex);
            if (!state_->inbox[side_].empty()) {
                const std::size_t n =
                    state_->inbox[side_].pop(data, size);
                outcome = recv_outcome{recv_status::bytes, n};
                complete_now = true;
            } else if (state_->closed[1 - side_]) {
                outcome = recv_outcome{recv_status::closed, 0};
                complete_now = true;
            } else {
                state_->pending[side_].buf = data;
                state_->pending[side_].size = size;
                state_->pending[side_].done = std::forward<F>(done);
                state_->pending[side_].active = true;
            }
        }
        if (complete_now) done(outcome);
    }

    void abort() {
        if (!state_) return;
        std::function<void(recv_outcome)> fire;
        {
            std::lock_guard<std::mutex> lock(state_->mutex);
            if (state_->pending[side_].active) {
                fire = std::move(state_->pending[side_].done);
                state_->pending[side_].active = false;
            }
        }
        if (fire) fire(recv_outcome{recv_status::closed, 0});
    }

    void close() {
        if (!state_) return;
        std::function<void(recv_outcome)> fire;
        recv_outcome outcome{recv_status::closed, 0};
        {
            std::lock_guard<std::mutex> lock(state_->mutex);
            if (state_->closed[side_]) return;
            state_->closed[side_] = true;
            if (state_->inbox[1 - side_].empty()) {
                fire = take_pending_locked(1 - side_, outcome);
            }
        }
        if (fire) fire(outcome);
    }

private:
    struct pending_recv {
        std::uint8_t* buf = nullptr;
        std::size_t size = 0;
        std::function<void(recv_outcome)> done;
        bool active = false;
    };

    struct state {
        std::mutex mutex;
        detail::byte_queue inbox[2];
        bool closed[2] = {false, false};
        pending_recv pending[2];
    };

    // Delivers queued bytes (or closed) to side's pending
    // receive; returns its completion to run unlocked.
    std::function<void(recv_outcome)> take_pending_locked(
        int side, recv_outcome& outcome) {
        pending_recv& p = state_->pending[side];
        if (!p.active) return nullptr;
        if (!state_->inbox[side].empty()) {
            const std::size_t n = state_->inbox[side].pop(p.buf, p.size);
            outcome = recv_outcome{recv_status::bytes, n};
        } else if (state_->closed[1 - side]) {
            outcome = recv_outcome{recv_status::closed, 0};
        } else {
            return nullptr;
        }
        p.active = false;
        return std::move(p.done);
    }

    async_memory_transport(std::shared_ptr<state> s, int side)
        : state_(std::move(s)), side_(side) {}

    std::shared_ptr<state> state_;
    int side_ = 0;

    friend std::pair<async_memory_transport, async_memory_transport>
    make_async_memory_pair();
};

inline std::pair<async_memory_transport, async_memory_transport>
make_async_memory_pair() {
    auto s = std::make_shared<async_memory_transport::state>();
    return {async_memory_transport(s, 0), async_memory_transport(s, 1)};
}

// A connected pair of dual async endpoints over
// async_memory_transport: the dual endpoint first, then
// the endpoint for P.
template <class P>
auto async_memory_pair()
    -> std::pair<async_endpoint<dual_t<P>, async_memory_transport>,
                 async_endpoint<P, async_memory_transport>> {
    auto transports = make_async_memory_pair();
    return {async_endpoint<dual_t<P>, async_memory_transport>(
                std::move(transports.first)),
            async_endpoint<P, async_memory_transport>(
                std::move(transports.second))};
}

}  // namespace parley

#endif  // PARLEY_DETAIL_ASYNC_AVAILABLE
