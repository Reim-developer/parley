#pragma once

// Multiparty transport: role-addressed byte channels.
//
// A multiparty transport is any user type with:
//
//     bool send_to(std::size_t role, const std::uint8_t* data,
//                  std::size_t size);
//     parley::recv_outcome recv_from(std::size_t role,
//                                    std::uint8_t* data,
//                                    std::size_t size);
//
// `role` is the peer's index in the global protocol's
// roles list. send_to writes all bytes or fails. recv_from
// follows the receive contract of framing.hxx: bytes,
// closed, would_block, or error. Frames are per ordered
// pair: bytes from one role arrive in send order, and
// channels between different pairs are independent.
//
// mp_memory_hub is an in-memory hub for tests and examples:
// one channel per role over per-pair byte queues. Channels
// block by default; set_blocking(false) makes recv_from
// report would_block instead of waiting, so a single thread
// can poll several roles.

#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <mutex>
#include <utility>
#include <vector>

#include <parley/framing.hxx>

namespace parley {

namespace detail {

struct mp_hub_state {
    std::mutex mutex;
    std::condition_variable cv;
    // queues[from][to]
    std::vector<std::vector<byte_queue>> queues;
    std::vector<bool> closed;
};

}  // namespace detail

class mp_channel {
public:
    mp_channel() = default;

    mp_channel(const mp_channel&) = delete;
    mp_channel& operator=(const mp_channel&) = delete;

    mp_channel(mp_channel&& other) noexcept
        : hub_(std::move(other.hub_)),
          self_(other.self_),
          blocking_(other.blocking_) {}

    mp_channel& operator=(mp_channel&& other) noexcept {
        if (this != &other) {
            close();
            hub_ = std::move(other.hub_);
            self_ = other.self_;
            blocking_ = other.blocking_;
        }
        return *this;
    }

    ~mp_channel() { close(); }

    bool send_to(std::size_t role, const std::uint8_t* data,
                 std::size_t size) {
        if (!hub_ || role >= hub_->queues.size()) return false;
        {
            std::lock_guard<std::mutex> lock(hub_->mutex);
            if (hub_->closed[self_]) return false;
            hub_->queues[self_][role].push(data, size);
        }
        hub_->cv.notify_all();
        return true;
    }

    recv_outcome recv_from(std::size_t role, std::uint8_t* data,
                           std::size_t size) {
        if (!hub_ || role >= hub_->queues.size() || size == 0) {
            return {recv_status::closed, 0};
        }
        std::unique_lock<std::mutex> lock(hub_->mutex);
        auto ready = [&] {
            return !hub_->queues[role][self_].empty() || hub_->closed[role];
        };
        if (blocking_) {
            hub_->cv.wait(lock, ready);
        } else if (!ready()) {
            return {recv_status::would_block, 0};
        }
        const std::size_t n = hub_->queues[role][self_].pop(data, size);
        if (n == 0) return {recv_status::closed, 0};
        return {recv_status::bytes, n};
    }

    // Non-blocking channels report would_block from
    // recv_from when no byte is available.
    void set_blocking(bool blocking) noexcept { blocking_ = blocking; }
    bool blocking() const noexcept { return blocking_; }

    std::size_t role() const noexcept { return self_; }

    void close() {
        if (!hub_) return;
        {
            std::lock_guard<std::mutex> lock(hub_->mutex);
            hub_->closed[self_] = true;
        }
        hub_->cv.notify_all();
    }

private:
    friend class mp_memory_hub;

    mp_channel(std::shared_ptr<detail::mp_hub_state> hub, std::size_t self)
        : hub_(std::move(hub)), self_(self) {}

    std::shared_ptr<detail::mp_hub_state> hub_;
    std::size_t self_ = 0;
    bool blocking_ = true;
};

class mp_memory_hub {
public:
    explicit mp_memory_hub(std::size_t role_count)
        : state_(std::make_shared<detail::mp_hub_state>()) {
        state_->queues.assign(role_count,
                              std::vector<detail::byte_queue>(role_count));
        state_->closed.assign(role_count, false);
    }

    mp_channel channel(std::size_t role) {
        // An out-of-range role yields a closed channel
        // with no hub: sends fail and receives report
        // closed instead of indexing hub state out of
        // bounds.
        if (role >= state_->queues.size()) return mp_channel{};
        return mp_channel(state_, role);
    }

    std::size_t role_count() const { return state_->queues.size(); }

private:
    std::shared_ptr<detail::mp_hub_state> state_;
};

namespace detail {

// Adapts a role-addressed channel to the binary transport
// shape for one peer, so the shared runtime core (framing,
// frame assembly, would_block resume) drives multiparty
// operations unchanged.
template <class Transport>
struct mp_peer_transport {
    Transport* channel = nullptr;
    std::size_t peer = 0;

    bool send_bytes(const std::uint8_t* data, std::size_t size) {
        return channel != nullptr && channel->send_to(peer, data, size);
    }

    recv_outcome recv_bytes(std::uint8_t* data, std::size_t size) {
        if (channel == nullptr) return {recv_status::closed, 0};
        return channel->recv_from(peer, data, size);
    }
};

// Multiparty transport shape detection.
template <class T, class = void>
struct mp_transport_shape : std::false_type {};

template <class T>
struct mp_transport_shape<
    T, std::void_t<decltype(std::declval<T&>().send_to(
                       std::declval<std::size_t>(),
                       std::declval<const std::uint8_t*>(),
                       std::declval<std::size_t>())),
                   decltype(std::declval<T&>().recv_from(
                       std::declval<std::size_t>(),
                       std::declval<std::uint8_t*>(),
                       std::declval<std::size_t>()))>>
    : std::bool_constant<
          std::is_convertible_v<decltype(std::declval<T&>().send_to(
                                    std::declval<std::size_t>(),
                                    std::declval<const std::uint8_t*>(),
                                    std::declval<std::size_t>())),
                                bool> &&
          std::is_convertible_v<decltype(std::declval<T&>().recv_from(
                                    std::declval<std::size_t>(),
                                    std::declval<std::uint8_t*>(),
                                    std::declval<std::size_t>())),
                                recv_outcome>> {};

template <class T>
inline constexpr bool mp_transport_shape_v = mp_transport_shape<T>::value;

}  // namespace detail

}  // namespace parley
