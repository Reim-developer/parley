#pragma once

// Transport contract and wire framing.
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
// The in-memory transport pair for tests and examples is
// in memory_transport.hxx; this header carries only the
// contract and the framing both sides share.

#include <cstdint>
#include <cstring>
#include <new>
#include <stdexcept>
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

// --- frame validation ---------------------------------------
//
// The hostile-input rules for received frames, in one
// place: the synchronous frame reader and the async
// operation state machine both validate through these
// helpers, so the error codes and the expected/observed
// context fields cannot drift between them.

inline error_info frame_too_large_info(std::size_t max_frame,
                                       std::size_t length) noexcept {
    return error_info{error::frame_too_large, context_u32(max_frame),
                      context_u32(length)};
}

inline result<void> check_frame_length(std::size_t length,
                                       std::size_t max_frame) {
    // The wire length field is 32 bits: a MaxFrame above
    // 2^32-1 does not raise the encodable limit.
    const std::size_t limit =
        max_frame < std::size_t{0xffffffffu} ? max_frame
                                             : std::size_t{0xffffffffu};
    if (length > limit) {
        return frame_too_large_info(limit, length);
    }
    return {};
}

inline error_info truncated_frame_info(std::size_t size,
                                       std::size_t got) noexcept {
    return error_info{error::truncated_frame, context_u32(size),
                      context_u32(got)};
}

// Maps a peer close to peer_closed (clean close between
// frames) or truncated_frame (close mid-frame, with the
// byte count received as the observed context).
inline error_info closed_frame_info(bool at_frame_start, std::size_t size,
                                    std::size_t got) noexcept {
    if (at_frame_start && got == 0) {
        return error_info{error::peer_closed, 0, 0};
    }
    return truncated_frame_info(size, got);
}

// A transport reporting bytes must report between 1 and
// the requested count; anything else is a contract
// violation.
inline bool valid_byte_count(std::size_t bytes,
                             std::size_t requested) noexcept {
    return bytes >= 1 && bytes <= requested;
}

// Validates a branch-selection frame: the payload is
// exactly the 4-byte little-endian branch index, and the
// index names a branch of the choice.
inline result<std::uint32_t> validate_index_frame(
    const std::uint8_t* payload, std::size_t size,
    std::size_t branch_count) {
    if (size != 4) {
        return error_info{error::protocol_violation, 4,
                          context_u32(size)};
    }
    const std::uint32_t index = load_le32(payload);
    if (index >= branch_count) {
        return error_info{error::protocol_violation,
                          context_u32(branch_count), index};
    }
    return index;
}

// Fills the observed context of a codec failure with the
// payload size when the codec left it unset.
inline error_info decode_failed_info(error_info codec_info,
                                     std::size_t payload_size) noexcept {
    if (codec_info.observed == 0) {
        codec_info.observed = context_u32(payload_size);
    }
    return codec_info;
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
        return frame_too_large_info(0xffffffffu, size);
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
                if (!valid_byte_count(r.bytes, size - got)) {
                    return error::transport_error;
                }
                got += r.bytes;
                break;
            case recv_status::would_block:
                return error::would_block;
            case recv_status::closed:
                return closed_frame_info(at_frame_start, size, got);
            case recv_status::error:
                return error::transport_error;
            default:
                // An out-of-range status is a transport
                // contract violation; fail the operation
                // instead of consuming further outcomes.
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
        if (auto r = check_frame_length(progress.length, max_frame);
            !r) {
            progress = frame_progress{};
            return r.error_info();
        }
        try {
            out.resize(progress.length);
        } catch (const std::bad_alloc&) {
            return error::transport_error;
        } catch (const std::length_error&) {
            return error::transport_error;
        }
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

}  // namespace parley
