#pragma once

// In-memory transport pair for tests and examples: two
// endpoints connected by byte queues. recv_bytes blocks
// until at least one byte is available or the peer closes.
// set_blocking(false) makes recv_bytes report would_block
// instead of waiting, so a single thread can poll both
// ends. Closing one side (including destruction) makes
// the peer's receives report closed once its queued bytes
// are drained.

#include <condition_variable>
#include <cstdint>
#include <cstring>
#include <memory>
#include <mutex>
#include <utility>
#include <vector>

#include <parley/endpoint.hxx>
#include <parley/framing.hxx>

namespace parley {

namespace detail {

}  // namespace detail

class memory_transport {
public:
    memory_transport() = default;

    memory_transport(const memory_transport&) = delete;
    memory_transport& operator=(const memory_transport&) = delete;

    memory_transport(memory_transport&& other) noexcept
        : state_(std::move(other.state_)),
          side_(other.side_),
          blocking_(other.blocking_) {}

    memory_transport& operator=(memory_transport&& other) noexcept {
        if (this != &other) {
            close();
            state_ = std::move(other.state_);
            side_ = other.side_;
            blocking_ = other.blocking_;
        }
        return *this;
    }

    // Non-blocking receives report would_block when no
    // byte is available and the peer is still open.
    void set_blocking(bool blocking) noexcept { blocking_ = blocking; }
    bool blocking() const noexcept { return blocking_; }

    ~memory_transport() { close(); }

    bool send_bytes(const std::uint8_t* data, std::size_t size) {
        if (!state_) return false;
        {
            std::lock_guard<std::mutex> lock(state_->mutex);
            if (state_->closed[side_]) return false;
            state_->inbox[1 - side_].push(data, size);
        }
        state_->cv.notify_all();
        return true;
    }

    recv_outcome recv_bytes(std::uint8_t* data, std::size_t size) {
        if (!state_ || size == 0) return {recv_status::closed, 0};
        std::unique_lock<std::mutex> lock(state_->mutex);
        if (blocking_) {
            state_->cv.wait(lock, [&] {
                return !state_->inbox[side_].empty() ||
                       state_->closed[1 - side_];
            });
        } else if (state_->inbox[side_].empty() &&
                   !state_->closed[1 - side_]) {
            return {recv_status::would_block, 0};
        }
        const std::size_t n = state_->inbox[side_].pop(data, size);
        if (n == 0) return {recv_status::closed, 0};
        return {recv_status::bytes, n};
    }

    void close() {
        if (!state_) return;
        {
            std::lock_guard<std::mutex> lock(state_->mutex);
            state_->closed[side_] = true;
        }
        state_->cv.notify_all();
    }

private:
    struct state {
        std::mutex mutex;
        std::condition_variable cv;
        detail::byte_queue inbox[2];
        bool closed[2] = {false, false};
    };

    memory_transport(std::shared_ptr<state> s, int side)
        : state_(std::move(s)), side_(side) {}

    std::shared_ptr<state> state_;
    int side_ = 0;
    bool blocking_ = true;

    friend std::pair<memory_transport, memory_transport>
    make_memory_pair();
};

inline std::pair<memory_transport, memory_transport> make_memory_pair() {
    auto s = std::make_shared<memory_transport::state>();
    return {memory_transport(s, 0), memory_transport(s, 1)};
}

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

}  // namespace parley
