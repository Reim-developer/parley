#pragma once

// In-memory transport pair for tests and examples: two
// endpoints connected by byte queues. recv_bytes blocks
// until at least one byte is available or the peer closes;
// it never reports would_block. Closing one side (including
// destruction) makes the peer's receives report closed once
// its queued bytes are drained.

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

// Byte queue over a reusable buffer: capacity grows to the
// high-water mark and is retained, so steady-state push/pop
// does not allocate.
struct byte_queue {
    std::vector<std::uint8_t> buf;
    std::size_t head = 0;
    std::size_t tail = 0;

    bool empty() const { return head == tail; }
    std::size_t size() const { return tail - head; }

    void push(const std::uint8_t* data, std::size_t n) {
        if (tail + n > buf.size()) {
            const std::size_t live = size();
            if (live + n <= buf.size()) {
                if (live > 0) {
                    std::memmove(buf.data(), buf.data() + head, live);
                }
            } else {
                std::size_t cap = buf.empty() ? 256 : buf.size() * 2;
                while (cap < live + n) cap *= 2;
                std::vector<std::uint8_t> next(cap);
                if (live > 0) {
                    std::memcpy(next.data(), buf.data() + head, live);
                }
                buf.swap(next);
            }
            head = 0;
            tail = live;
        }
        if (n > 0) std::memcpy(buf.data() + tail, data, n);
        tail += n;
    }

    std::size_t pop(std::uint8_t* out, std::size_t n) {
        const std::size_t avail = size();
        const std::size_t take = n < avail ? n : avail;
        if (take > 0) std::memcpy(out, buf.data() + head, take);
        head += take;
        if (head == tail) {
            head = 0;
            tail = 0;
        }
        return take;
    }
};

}  // namespace detail

class memory_transport {
public:
    memory_transport() = default;

    memory_transport(const memory_transport&) = delete;
    memory_transport& operator=(const memory_transport&) = delete;

    memory_transport(memory_transport&& other) noexcept
        : state_(std::move(other.state_)), side_(other.side_) {}

    memory_transport& operator=(memory_transport&& other) noexcept {
        if (this != &other) {
            close();
            state_ = std::move(other.state_);
            side_ = other.side_;
        }
        return *this;
    }

    ~memory_transport() { close(); }

    bool send_bytes(const std::uint8_t* data, std::size_t size) {
        if (!state_) return false;
        {
            std::lock_guard<std::mutex> lock(state_->mutex);
            state_->inbox[1 - side_].push(data, size);
        }
        state_->cv.notify_all();
        return true;
    }

    recv_outcome recv_bytes(std::uint8_t* data, std::size_t size) {
        if (!state_ || size == 0) return {recv_status::closed, 0};
        std::unique_lock<std::mutex> lock(state_->mutex);
        state_->cv.wait(lock, [&] {
            return !state_->inbox[side_].empty() || state_->closed[1 - side_];
        });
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
