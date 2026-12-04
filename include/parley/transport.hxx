#pragma once

// Transports and wire framing.
//
// parley does no I/O. A transport is any user type with:
//
//     bool send_bytes(const std::uint8_t* data, std::size_t size);
//     std::size_t recv_bytes(std::uint8_t* data, std::size_t size);
//
// send_bytes writes all `size` bytes and returns true, or
// returns false on failure. recv_bytes reads up to `size`
// bytes and returns how many were read; returning 0 means
// the peer closed the transport or the transport failed.
// recv_bytes may block until at least one byte is available
// or the peer closes.
//
// parley frames every message itself, so stream transports
// (TCP sockets, pipes) work unchanged:
//
//     +-------------------+----------------------+
//     | length (4 bytes)  | payload (length B)   |
//     +-------------------+----------------------+
//
// The length is little-endian and counts payload bytes only.
// A length above the endpoint's frame limit (16 MiB by
// default) is rejected with error::frame_too_large before
// any payload is read. Branch selections travel as frames
// whose payload is the 4-byte little-endian branch index;
// the index order is the order branches are written in the
// protocol, identical on both sides by duality.
//
// memory_transport is an in-memory transport pair for tests
// and examples: two endpoints connected by byte queues.

#include <condition_variable>
#include <cstdint>
#include <cstring>
#include <deque>
#include <memory>
#include <mutex>
#include <utility>
#include <vector>

#include <parley/result.hxx>

namespace parley {

inline constexpr std::size_t default_max_frame = 16u * 1024u * 1024u;

namespace detail {

inline void store_le32(std::uint8_t out[4], std::uint32_t v) noexcept {
    out[0] = static_cast<std::uint8_t>(v & 0xff);
    out[1] = static_cast<std::uint8_t>((v >> 8) & 0xff);
    out[2] = static_cast<std::uint8_t>((v >> 16) & 0xff);
    out[3] = static_cast<std::uint8_t>((v >> 24) & 0xff);
}

inline std::uint32_t load_le32(const std::uint8_t in[4]) noexcept {
    return static_cast<std::uint32_t>(in[0]) |
           (static_cast<std::uint32_t>(in[1]) << 8) |
           (static_cast<std::uint32_t>(in[2]) << 16) |
           (static_cast<std::uint32_t>(in[3]) << 24);
}

template <class Transport>
result<void> write_all(Transport& t, const std::uint8_t* data,
                       std::size_t size) {
    if (size == 0) return {};
    if (!t.send_bytes(data, size)) return error::transport_error;
    return {};
}

template <class Transport>
result<void> write_frame(Transport& t, const std::uint8_t* payload,
                         std::size_t size) {
    std::uint8_t header[4];
    store_le32(header, static_cast<std::uint32_t>(size));
    if (auto r = write_all(t, header, 4); !r) return r;
    return write_all(t, payload, size);
}

// Reads exactly `size` bytes. `at_frame_start` distinguishes a
// clean peer close between frames (peer_closed) from a close
// in the middle of a frame (truncated_frame, with the byte
// count received as the observed context).
template <class Transport>
result<void> read_exact(Transport& t, std::uint8_t* data, std::size_t size,
                        bool at_frame_start) {
    std::size_t got = 0;
    while (got < size) {
        const std::size_t n = t.recv_bytes(data + got, size - got);
        if (n == 0) {
            if (got == 0 && at_frame_start) return error::peer_closed;
            return error_info{error::truncated_frame, context_u32(size),
                              context_u32(got)};
        }
        got += n;
    }
    return {};
}

template <class Transport>
result<std::vector<std::uint8_t>> read_frame(Transport& t,
                                             std::size_t max_frame) {
    std::uint8_t header[4];
    if (auto r = read_exact(t, header, 4, true); !r) return r.error_info();
    const std::uint32_t length = load_le32(header);
    if (length > max_frame) {
        return error_info{error::frame_too_large, context_u32(max_frame),
                          length};
    }
    std::vector<std::uint8_t> payload(length);
    if (length > 0) {
        if (auto r = read_exact(t, payload.data(), length, false); !r) {
            return r.error_info();
        }
    }
    return payload;
}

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
            auto& inbox = state_->inbox[1 - side_];
            inbox.insert(inbox.end(), data, data + size);
        }
        state_->cv.notify_all();
        return true;
    }

    std::size_t recv_bytes(std::uint8_t* data, std::size_t size) {
        if (!state_ || size == 0) return 0;
        std::unique_lock<std::mutex> lock(state_->mutex);
        state_->cv.wait(lock, [&] {
            return !state_->inbox[side_].empty() || state_->closed[1 - side_];
        });
        auto& inbox = state_->inbox[side_];
        const std::size_t n = size < inbox.size() ? size : inbox.size();
        for (std::size_t i = 0; i < n; ++i) {
            data[i] = inbox.front();
            inbox.pop_front();
        }
        return n;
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
        std::deque<std::uint8_t> inbox[2];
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

}  // namespace parley
