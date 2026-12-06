#pragma once

// Async multiparty version handshake (C++20).
//
// co_mp_handshake<G, Role>(transport, token) is the
// async form of mp_handshake: it exchanges the 32-byte
// MP hello with every peer role over a role-addressed
// async transport and returns an async_mp_endpoint on
// success. co_mp_handshake_as and
// co_mp_negotiated_handshake mirror mp_handshake_as and
// mp_negotiated_handshake; the negotiated result is an
// async_mp_negotiated_endpoint whose co_dispatch hands
// the visitor the negotiated generation's endpoint.
//
// The hello format, acceptance rules, and error mapping
// match the synchronous handshake, with two differences:
// would_block never surfaces (the async transport
// contract has no would_block completion), and
// cancellation through the token finishes the handshake
// with error::cancelled and aborts the channel.
//
// Each peer exchange runs through one operation state
// with the same exactly-once completion discipline as
// endpoint operations: a send driver for the outgoing
// hello, then a receive loop accumulating the incoming
// hello. Exchanges run in roles-list order.

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <type_traits>
#include <utility>
#include <variant>

#include <parley/async_core.hxx>
#include <parley/async_mp_endpoint.hxx>
#include <parley/handshake.hxx>
#include <parley/mp_handshake.hxx>
#include <parley/result.hxx>

#if PARLEY_DETAIL_ASYNC_AVAILABLE

namespace parley {

namespace detail {

template <class Channel>
struct mp_hello_op_state
    : std::enable_shared_from_this<mp_hello_op_state<Channel>> {
    Channel channel;
    std::size_t peer = 0;
    std::array<std::uint8_t, mp_hello_size> out;
    std::array<std::uint8_t, mp_hello_size> in{};
    std::size_t got = 0;
    bool sent = false;

    std::coroutine_handle<> handle{};
    error_info err{error::ok, 0, 0};

    std::atomic<bool> finished{false};
    std::atomic<int> phase{0};
    std::atomic<bool> alive{true};
    std::atomic<bool> cancelled{false};

    std::atomic<bool> driving{false};
    bool send_ok = false;
    recv_outcome recv_oc{recv_status::error, 0};
    std::size_t requested = 0;

    mp_hello_op_state(Channel ch, std::size_t p, const mp_hello& mine)
        : channel(std::move(ch)), peer(p), out(encode_mp_hello(mine)) {}

    void finish(error_info e) {
        bool expected = false;
        if (!finished.compare_exchange_strong(
                expected, true, std::memory_order_acq_rel)) {
            return;
        }
        err = e;
        int p = 0;
        if (phase.compare_exchange_strong(p, 2,
                                          std::memory_order_acq_rel)) {
            return;
        }
        if (p == 1 && alive.load(std::memory_order_acquire)) {
            handle.resume();
        }
    }

    void finish(error e) { finish(error_info{e, 0, 0}); }

    void cancel() {
        cancelled.store(true, std::memory_order_release);
        finish(error::cancelled);
        try {
            channel.abort();
        } catch (...) {
            // Best-effort teardown, as in async_op_state.
        }
    }

    void kick() { drive(); }

    std::atomic<int> outcome_state{0};

    bool claim_outcome_slot() {
        int expected = 0;
        return outcome_state.compare_exchange_strong(
            expected, 1, std::memory_order_seq_cst);
    }

    void publish_outcome() {
        outcome_state.store(2, std::memory_order_seq_cst);
    }

    bool outcome_ready() const {
        return outcome_state.load(std::memory_order_seq_cst) == 2;
    }

    void on_send_outcome(bool ok) {
        if (!claim_outcome_slot()) return;
        send_ok = ok;
        publish_outcome();
        drive();
    }

    void on_recv_outcome(recv_outcome o) {
        if (!claim_outcome_slot()) return;
        recv_oc = o;
        publish_outcome();
        drive();
    }

    bool process_outcome() {
        if (!sent) {
            if (!send_ok) {
                finish(error::transport_error);
                return false;
            }
            sent = true;
            return true;
        }
        const recv_outcome o = recv_oc;
        switch (o.status) {
            case recv_status::bytes: {
                if (!valid_byte_count(o.bytes, requested)) {
                    finish(error::transport_error);
                    return false;
                }
                got += o.bytes;
                if (got == mp_hello_size) {
                    finish(error::ok);
                    return false;
                }
                return true;
            }
            case recv_status::closed:
                if (got == 0) {
                    finish(error::peer_closed);
                } else {
                    finish(error_info{
                        error::truncated_frame,
                        static_cast<std::uint32_t>(mp_hello_size),
                        static_cast<std::uint32_t>(got)});
                }
                return false;
            case recv_status::would_block:
            case recv_status::error:
                finish(error::transport_error);
                return false;
        }
        finish(error::transport_error);
        return false;
    }

    void drive() {
        bool expected = false;
        if (!driving.compare_exchange_strong(
                expected, true, std::memory_order_seq_cst)) {
            return;
        }
        while (true) {
            if (finished.load(std::memory_order_seq_cst)) break;
            if (outcome_ready()) {
                int state = 2;
                if (outcome_state.compare_exchange_strong(
                        state, 3, std::memory_order_seq_cst)) {
                    outcome_state.store(0, std::memory_order_seq_cst);
                    if (!process_outcome()) break;
                }
                continue;
            }
            auto self = this->shared_from_this();
            try {
                if (!sent) {
                    channel.send(peer, out.data(), out.size(),
                                 [self](bool ok) {
                                     self->on_send_outcome(ok);
                                 });
                } else {
                    requested = mp_hello_size - got;
                    channel.recv(peer, in.data() + got, requested,
                                 [self](recv_outcome o) {
                                     self->on_recv_outcome(o);
                                 });
                }
            } catch (...) {
                finish(error::transport_error);
                break;
            }
            if (!outcome_ready()) break;
        }
        driving.store(false, std::memory_order_seq_cst);
        if (outcome_ready() &&
            !finished.load(std::memory_order_seq_cst)) {
            drive();
        }
    }
};

template <class Channel>
struct mp_exchange_outcome {
    Channel channel;
    std::array<std::uint8_t, mp_hello_size> in{};
};

template <class Channel>
struct mp_hello_exchange_awaitable {
    std::shared_ptr<mp_hello_op_state<Channel>> st;
    cancellation_token token;
    cancellation_registration registration;

    mp_hello_exchange_awaitable(
        std::shared_ptr<mp_hello_op_state<Channel>> state,
        cancellation_token tok)
        : st(std::move(state)), token(std::move(tok)) {}

    mp_hello_exchange_awaitable(const mp_hello_exchange_awaitable&) =
        delete;
    mp_hello_exchange_awaitable& operator=(
        const mp_hello_exchange_awaitable&) = delete;

    mp_hello_exchange_awaitable(
        mp_hello_exchange_awaitable&& other) noexcept
        : st(std::move(other.st)),
          token(std::move(other.token)),
          registration(std::move(other.registration)) {}

    mp_hello_exchange_awaitable& operator=(
        mp_hello_exchange_awaitable&& other) noexcept {
        if (this != &other) {
            if (st) st->alive.store(false, std::memory_order_release);
            st = std::move(other.st);
            token = std::move(other.token);
            registration = std::move(other.registration);
        }
        return *this;
    }

    ~mp_hello_exchange_awaitable() {
        if (st) st->alive.store(false, std::memory_order_release);
    }

    bool await_ready() const noexcept {
        return !st || st->finished.load(std::memory_order_acquire);
    }

    bool await_suspend(std::coroutine_handle<> h) {
        if (!st) return false;
        st->handle = h;
        if (token.cancelled()) {
            st->finish(error::cancelled);
            return false;
        }
        registration = cancellation_registration(
            token, [state = st] { state->cancel(); });
        st->kick();
        int p = 0;
        return st->phase.compare_exchange_strong(
            p, 1, std::memory_order_acq_rel);
    }

    result<mp_exchange_outcome<Channel>> await_resume() {
        if (!st) {
            return error_info{error::invalid_state, 0, 0};
        }
        if (st->err.code != error::ok) return st->err;
        mp_exchange_outcome<Channel> out{std::move(st->channel), st->in};
        return out;
    }
};

template <class Channel>
task<result<mp_exchange_outcome<Channel>>> mp_co_exchange(
    Channel channel, std::size_t peer, const mp_hello& mine,
    cancellation_token token) {
    auto st = std::make_shared<mp_hello_op_state<Channel>>(
        std::move(channel), peer, mine);
    co_return co_await mp_hello_exchange_awaitable<Channel>{
        std::move(st), std::move(token)};
}

template <class G, class Role, class Channel, class... Rs>
struct mp_co_native_all;

template <class G, class Role, class Channel>
struct mp_co_native_all<G, Role, Channel> {
    static task<result<Channel>> run(Channel channel, const mp_hello&,
                                     cancellation_token) {
        co_return std::move(channel);
    }
};

template <class G, class Role, class Channel, class R, class... Rest>
struct mp_co_native_all<G, Role, Channel, R, Rest...> {
    static task<result<Channel>> run(Channel channel,
                                     const mp_hello& mine,
                                     cancellation_token token) {
        if constexpr (!std::is_same_v<R, Role>) {
            constexpr std::size_t peer =
                role_index_v<R, typename G::roles_list>;
            auto exchanged = co_await mp_co_exchange(
                std::move(channel), peer, mine, token);
            if (!exchanged) co_return exchanged.error_info();
            const mp_hello peer_hello =
                decode_mp_hello(exchanged.value().in.data());
            if (!mp_hello_framing_ok<G, R>(exchanged.value().in,
                                           peer_hello) ||
                !accepts_mp_hello<G, R>(peer_hello)) {
                co_return mp_mismatch_info<G>(peer_hello);
            }
            co_return co_await mp_co_native_all<G, Role, Channel,
                                                Rest...>::run(
                std::move(exchanged).value().channel, mine,
                std::move(token));
        } else {
            co_return co_await mp_co_native_all<G, Role, Channel,
                                                Rest...>::run(
                std::move(channel), mine, std::move(token));
        }
    }
};

template <class G, class Role, class Channel, class Roles>
struct mp_co_native_roles;

template <class G, class Role, class Channel, class... Rs>
struct mp_co_native_roles<G, Role, Channel, roles<Rs...>> {
    static task<result<Channel>> run(Channel channel,
                                     const mp_hello& mine,
                                     cancellation_token token) {
        co_return co_await mp_co_native_all<G, Role, Channel, Rs...>::run(
            std::move(channel), mine, std::move(token));
    }
};

template <class Channel>
struct mp_co_negotiated_outcome {
    Channel channel;
    mp_negotiation negotiation;
};

template <class G, class Role, class Channel, class... Rs>
struct mp_co_negotiate_all;

template <class G, class Role, class Channel>
struct mp_co_negotiate_all<G, Role, Channel> {
    static task<result<mp_co_negotiated_outcome<Channel>>> run(
        Channel channel, const mp_hello&, cancellation_token,
        mp_negotiation acc) {
        co_return mp_co_negotiated_outcome<Channel>{std::move(channel),
                                                    acc};
    }
};

template <class G, class Role, class Channel, class R, class... Rest>
struct mp_co_negotiate_all<G, Role, Channel, R, Rest...> {
    static task<result<mp_co_negotiated_outcome<Channel>>> run(
        Channel channel, const mp_hello& mine, cancellation_token token,
        mp_negotiation acc) {
        if constexpr (!std::is_same_v<R, Role>) {
            constexpr std::size_t peer =
                role_index_v<R, typename G::roles_list>;
            auto exchanged = co_await mp_co_exchange(
                std::move(channel), peer, mine, token);
            if (!exchanged) co_return exchanged.error_info();
            const mp_hello peer_hello =
                decode_mp_hello(exchanged.value().in.data());
            if (!mp_hello_framing_ok<G, R>(exchanged.value().in,
                                           peer_hello)) {
                co_return mp_mismatch_info<G>(peer_hello);
            }
            using pred = global_predecessor_t<G>;
            acc.all_current =
                acc.all_current && mp_peer_speaks<G, R>(peer_hello);
            acc.all_pred =
                acc.all_pred && mp_peer_speaks<pred, R>(peer_hello);
            if (!acc.all_current && !acc.all_pred) {
                co_return mp_mismatch_info<G>(peer_hello);
            }
            co_return co_await mp_co_negotiate_all<G, Role, Channel,
                                                   Rest...>::run(
                std::move(exchanged).value().channel, mine,
                std::move(token), acc);
        } else {
            co_return co_await mp_co_negotiate_all<G, Role, Channel,
                                                   Rest...>::run(
                std::move(channel), mine, std::move(token), acc);
        }
    }
};

template <class G, class Role, class Channel, class Roles>
struct mp_co_negotiate_roles;

template <class G, class Role, class Channel, class... Rs>
struct mp_co_negotiate_roles<G, Role, Channel, roles<Rs...>> {
    static task<result<mp_co_negotiated_outcome<Channel>>> run(
        Channel channel, const mp_hello& mine,
        cancellation_token token) {
        co_return co_await mp_co_negotiate_all<G, Role, Channel,
                                               Rs...>::run(
            std::move(channel), mine, std::move(token),
            mp_negotiation{});
    }
};

template <class G, class Role, class T, std::size_t MaxFrame, bool Valid>
struct co_mp_handshake_impl;

template <class G, class Role, class T, std::size_t MaxFrame>
struct co_mp_handshake_impl<G, Role, T, MaxFrame, true> {
    using endpoint_type = async_mp_endpoint<G, Role, T, MaxFrame>;

    static task<result<endpoint_type>> run(T transport,
                                           cancellation_token token) {
        check_global_predecessor<G>();
        using channel_type = mp_channel_adapter<T>;
        auto checked = co_await mp_co_native_roles<
            G, Role, channel_type, typename G::roles_list>::run(
            channel_type{std::move(transport)}, mp_hello_for<G, Role>(),
            std::move(token));
        if (!checked) co_return checked.error_info();
        co_return endpoint_type::adopt(
            std::move(checked).value());
    }
};

template <class G, class Role, class T, std::size_t MaxFrame>
struct co_mp_handshake_impl<G, Role, T, MaxFrame, false> {
    static_assert(
        mp_handshake_valid_v<G, Role>,
        "parley: co_mp_handshake<G, Role> requires a projectable "
        "global protocol with Role in its roles list");

    using endpoint_type = async_mp_endpoint<
        global<roles<Role>, gend>, Role, T, MaxFrame>;

    static task<result<endpoint_type>> run(T, cancellation_token) {
        co_return error_info{error::transport_error, 0, 0};
    }
};

template <class G2, class G, class Role, class T, std::size_t MaxFrame,
          bool Valid>
struct co_mp_handshake_as_impl;

template <class G2, class G, class Role, class T, std::size_t MaxFrame>
struct co_mp_handshake_as_impl<G2, G, Role, T, MaxFrame, true> {
    using endpoint_type = async_mp_endpoint<G, Role, T, MaxFrame>;

    static task<result<endpoint_type>> run(T transport,
                                           cancellation_token token) {
        assert_mp_subtype<G2, G>();
        using channel_type = mp_channel_adapter<T>;
        mp_hello mine;
        mine.version = global_protocol_version_v<G>;
        mine.global_fp = global_fingerprint_v<G>;
        mine.compat_fp = global_fingerprint_v<G2>;
        mine.role_index = static_cast<std::uint16_t>(
            role_index_v<Role, typename G::roles_list>);
        mine.local_fp =
            local_fingerprint_v<project_t<G, Role>, typename G::roles_list>;
        auto checked = co_await mp_co_native_roles<
            G, Role, channel_type, typename G::roles_list>::run(
            channel_type{std::move(transport)}, mine, std::move(token));
        if (!checked) co_return checked.error_info();
        co_return endpoint_type::adopt(std::move(checked).value());
    }
};

template <class G2, class G, class Role, class T, std::size_t MaxFrame>
struct co_mp_handshake_as_impl<G2, G, Role, T, MaxFrame, false> {
    static_assert(
        mp_handshake_valid_v<G, Role> && mp_handshake_valid_v<G2, Role>,
        "parley: co_mp_handshake_as<G2, G, Role> requires "
        "projectable global protocols with Role in their roles "
        "lists");

    using endpoint_type = async_mp_endpoint<
        global<roles<Role>, gend>, Role, T, MaxFrame>;

    static task<result<endpoint_type>> run(T, cancellation_token) {
        co_return error_info{error::transport_error, 0, 0};
    }
};

}  // namespace detail

// The endpoint produced by a negotiated async
// handshake: an async_mp_endpoint of the negotiated
// generation. co_dispatch hands the endpoint to a
// visitor returning task<result<U>> or result<U>; the
// visitor must produce the same U for both generations.
template <class G, class Role, class T = async_mp_channel,
          std::size_t MaxFrame = default_max_frame>
class async_mp_negotiated_endpoint {
    using pred = global_predecessor_t<G>;

    static_assert(!std::is_void_v<pred>,
                  "parley: async_mp_negotiated_endpoint requires "
                  "a global_predecessor declaration; use "
                  "co_mp_handshake for single-generation sessions");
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
    using transport_type = T;
    static constexpr std::size_t max_frame = MaxFrame;

    using current_endpoint =
        std::conditional_t<usable, async_mp_endpoint<G, Role, T, MaxFrame>,
                           async_mp_endpoint<G, Role, T, MaxFrame>>;
    using predecessor_endpoint = std::conditional_t<
        usable, async_mp_endpoint<pred, Role, T, MaxFrame>,
        async_mp_endpoint<G, Role, T, MaxFrame>>;

    explicit async_mp_negotiated_endpoint(current_endpoint ep)
        : state_(std::move(ep)) {}
    explicit async_mp_negotiated_endpoint(predecessor_endpoint ep)
        : state_(std::move(ep)) {}

    async_mp_negotiated_endpoint(async_mp_negotiated_endpoint&&) =
        default;
    async_mp_negotiated_endpoint& operator=(
        async_mp_negotiated_endpoint&&) = default;
    async_mp_negotiated_endpoint(const async_mp_negotiated_endpoint&) =
        delete;
    async_mp_negotiated_endpoint& operator=(
        const async_mp_negotiated_endpoint&) = delete;
    ~async_mp_negotiated_endpoint() = default;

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
    auto co_dispatch(Visitor&& visitor) && -> task<
        detail::awaited_t<detail::call_result_t<Visitor&,
                                                current_endpoint&&>>> {
        using current_awaited = detail::awaited_t<
            detail::call_result_t<Visitor&, current_endpoint&&>>;
        using pred_awaited = detail::awaited_t<
            detail::call_result_t<Visitor&, predecessor_endpoint&&>>;
        static_assert(std::is_same_v<current_awaited, pred_awaited>,
                      "parley: negotiated dispatch visitor must "
                      "return the same type for both generations");
        if (std::holds_alternative<current_endpoint>(state_)) {
            auto u = visitor(
                std::move(std::get<current_endpoint>(state_)));
            co_return co_await detail::await_or_value(
                std::move(u), detail::is_task<std::decay_t<decltype(u)>>{});
        }
        auto u = visitor(
            std::move(std::get<predecessor_endpoint>(state_)));
        co_return co_await detail::await_or_value(
            std::move(u), detail::is_task<std::decay_t<decltype(u)>>{});
    }

private:
    std::variant<current_endpoint, predecessor_endpoint> state_;
};

namespace detail {

template <class G, class Role, class T, std::size_t MaxFrame, bool Valid>
struct co_mp_negotiated_impl;

template <class G, class Role, class T, std::size_t MaxFrame>
struct co_mp_negotiated_impl<G, Role, T, MaxFrame, true> {
    using endpoint_type =
        async_mp_negotiated_endpoint<G, Role, T, MaxFrame>;

    static task<result<endpoint_type>> run(T transport,
                                           cancellation_token token) {
        using pred = global_predecessor_t<G>;
        static_assert(!std::is_void_v<pred>,
                      "parley: co_mp_negotiated_handshake requires "
                      "a global_predecessor declaration; use "
                      "co_mp_handshake for single-generation "
                      "sessions");
        static_assert(std::is_same_v<typename G::roles_list,
                                     typename pred::roles_list>,
                      "parley: negotiated generations require "
                      "identical roles lists");
        using channel_type = mp_channel_adapter<T>;
        auto negotiated = co_await mp_co_negotiate_roles<
            G, Role, channel_type, typename G::roles_list>::run(
            channel_type{std::move(transport)}, mp_hello_for<G, Role>(),
            std::move(token));
        if (!negotiated) co_return negotiated.error_info();
        if (negotiated.value().negotiation.all_current) {
            using current_ep = typename endpoint_type::current_endpoint;
            co_return endpoint_type(current_ep::adopt(
                std::move(negotiated).value().channel));
        }
        using pred_ep = typename endpoint_type::predecessor_endpoint;
        co_return endpoint_type(
            pred_ep::adopt(std::move(negotiated).value().channel));
    }
};

template <class G, class Role, class T, std::size_t MaxFrame>
struct co_mp_negotiated_impl<G, Role, T, MaxFrame, false> {
    static_assert(
        mp_handshake_valid_v<G, Role>,
        "parley: co_mp_negotiated_handshake<G, Role> requires a "
        "projectable global protocol with Role in its roles list");
    static_assert(!mp_handshake_valid_v<G, Role> ||
                      !std::is_void_v<global_predecessor_t<G>>,
                  "parley: co_mp_negotiated_handshake requires a "
                  "global_predecessor declaration; use "
                  "co_mp_handshake for single-generation sessions");

    using endpoint_type = async_mp_endpoint<
        global<roles<Role>, gend>, Role, T, MaxFrame>;

    static task<result<endpoint_type>> run(T, cancellation_token) {
        co_return error_info{error::transport_error, 0, 0};
    }
};

}  // namespace detail

template <class G, class Role, std::size_t MaxFrame = default_max_frame,
          class T>
auto co_mp_handshake(T&& transport, cancellation_token token = {})
    -> task<result<typename detail::co_mp_handshake_impl<
        G, Role, std::decay_t<T>, MaxFrame,
        detail::mp_handshake_valid_v<G, Role>>::endpoint_type>> {
    using impl = detail::co_mp_handshake_impl<
        G, Role, std::decay_t<T>, MaxFrame,
        detail::mp_handshake_valid_v<G, Role>>;
    return impl::run(std::forward<T>(transport), std::move(token));
}

template <class G2, class G, class Role,
          std::size_t MaxFrame = default_max_frame, class T>
auto co_mp_handshake_as(T&& transport, cancellation_token token = {})
    -> task<result<typename detail::co_mp_handshake_as_impl<
        G2, G, Role, std::decay_t<T>, MaxFrame,
        detail::mp_handshake_valid_v<G, Role> &&
            detail::mp_handshake_valid_v<G2, Role>>::endpoint_type>> {
    using impl = detail::co_mp_handshake_as_impl<
        G2, G, Role, std::decay_t<T>, MaxFrame,
        detail::mp_handshake_valid_v<G, Role> &&
            detail::mp_handshake_valid_v<G2, Role>>;
    return impl::run(std::forward<T>(transport), std::move(token));
}

template <class G, class Role, std::size_t MaxFrame = default_max_frame,
          class T>
auto co_mp_negotiated_handshake(T&& transport,
                                cancellation_token token = {})
    -> task<result<typename detail::co_mp_negotiated_impl<
        G, Role, std::decay_t<T>, MaxFrame,
        detail::mp_handshake_valid_v<G, Role> &&
            !std::is_void_v<global_predecessor_t<G>>>::endpoint_type>> {
    using impl = detail::co_mp_negotiated_impl<
        G, Role, std::decay_t<T>, MaxFrame,
        detail::mp_handshake_valid_v<G, Role> &&
            !std::is_void_v<global_predecessor_t<G>>>;
    return impl::run(std::forward<T>(transport), std::move(token));
}

}  // namespace parley

#endif  // PARLEY_DETAIL_ASYNC_AVAILABLE
