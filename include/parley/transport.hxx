#pragma once

// Transports and wire framing.
//
// parley does no I/O. A transport is any user type with:
//
//     bool send_bytes(const std::uint8_t* data, std::size_t size);
//     parley::recv_outcome recv_bytes(std::uint8_t* data,
//                                     std::size_t size);
//
// send_bytes writes all `size` bytes and returns true, or
// returns false on failure. recv_bytes reads up to `size`
// bytes and reports one of four outcomes:
//
//   recv_status::bytes       `bytes` bytes were read (1..size)
//   recv_status::closed      the peer closed the transport
//   recv_status::would_block no byte is available right now;
//                            the call may be retried
//   recv_status::error       the transport failed
//
// A blocking transport waits for at least one byte or a close
// and never reports would_block. A non-blocking transport
// reports would_block instead of waiting; the endpoint then
// returns error::would_block without consuming the protocol
// state, and the operation may be retried. Partial frame
// data read before a would_block is retained by the endpoint
// and the retry resumes mid-frame.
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
#include <memory>
#include <mutex>
#include <utility>
#include <vector>

#include <parley/result.hxx>

namespace parley {

inline constexpr std::size_t default_max_frame = 16u * 1024u * 1024u;

// Outcome of one transport receive call; see the transport
// contract above.
enum class recv_status { bytes, closed, would_block, error };

struct recv_outcome {
    recv_status status;
    std::size_t bytes = 0;
};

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

// Writes one frame as a single send_bytes call: header and
// payload are assembled contiguously in `scratch` first.
template <class Transport>
result<void> write_frame_scratch(Transport& t,
                                 std::vector<std::uint8_t>& scratch,
                                 const std::uint8_t* payload,
                                 std::size_t size) {
    if (size > 0xffffffffu) {
        return error_info{error::frame_too_large, 0xffffffffu,
                          context_u32(size)};
    }
    scratch.resize(4 + size);
    store_le32(scratch.data(), static_cast<std::uint32_t>(size));
    if (size > 0) std::memcpy(scratch.data() + 4, payload, size);
    return write_all(t, scratch.data(), scratch.size());
}

// Reads exactly `size` bytes, advancing `got` as bytes arrive
// so a would_block return resumes where it stopped.
// `at_frame_start` distinguishes a clean peer close between
// frames (peer_closed) from a close in the middle of a frame
// (truncated_frame, with the byte count received as the
// observed context).
template <class Transport>
result<void> read_exact(Transport& t, std::uint8_t* data, std::size_t size,
                        std::size_t& got, bool at_frame_start) {
    while (got < size) {
        const recv_outcome r = t.recv_bytes(data + got, size - got);
        switch (r.status) {
            case recv_status::bytes:
                if (r.bytes == 0 || r.bytes > size - got) {
                    return error::transport_error;
                }
                got += r.bytes;
                break;
            case recv_status::would_block:
                return error::would_block;
            case recv_status::closed:
                if (got == 0 && at_frame_start) return error::peer_closed;
                return error_info{error::truncated_frame,
                                  context_u32(size), context_u32(got)};
            case recv_status::error:
                return error::transport_error;
        }
    }
    return {};
}

// Assembly state for one frame, retained across would_block
// returns so a retry resumes mid-frame.
struct frame_progress {
    std::uint8_t header[4] = {};
    std::size_t header_got = 0;
    std::uint32_t length = 0;
    std::size_t payload_got = 0;
    bool have_header = false;
};

template <class Transport>
result<void> read_frame_into(Transport& t, std::size_t max_frame,
                             std::vector<std::uint8_t>& out,
                             frame_progress& progress) {
    if (!progress.have_header) {
        if (auto r = read_exact(t, progress.header, 4,
                                progress.header_got, true);
            !r) {
            return r.error_info();
        }
        progress.length = load_le32(progress.header);
        if (progress.length > max_frame) {
            const std::uint32_t length = progress.length;
            progress = frame_progress{};
            return error_info{error::frame_too_large,
                              context_u32(max_frame), length};
        }
        out.resize(progress.length);
        progress.payload_got = 0;
        progress.have_header = true;
    }
    if (progress.length > 0) {
        if (auto r = read_exact(t, out.data(), progress.length,
                                progress.payload_got, false);
            !r) {
            return r.error_info();
        }
    }
    progress = frame_progress{};
    return {};
}

template <class Transport>
result<std::vector<std::uint8_t>> read_frame(Transport& t,
                                             std::size_t max_frame) {
    std::vector<std::uint8_t> payload;
    frame_progress progress;
    if (auto r = read_frame_into(t, max_frame, payload, progress); !r) {
        return r.error_info();
    }
    return payload;
}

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

}  // namespace parley
