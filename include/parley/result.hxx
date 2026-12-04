#pragma once

// Runtime error channel for parley.
//
// Protocol misuse (wrong order, wrong message type, missing
// branch) is a compile-time error and never reaches this
// enum. Values here describe runtime failures only: a broken
// transport, a truncated or oversized frame, undecodable
// bytes, or a peer that does not speak the protocol.
//
// Operations return parley::result<T, error>, a minimal
// expected type (C++17 has no std::expected). Calling
// value() on a failed result is a programming error and
// aborts; check has_value() or operator bool first.
//
// A failed result also carries error_info: the error code
// plus expected/observed numbers where the failure has
// them (for example the declared frame length and the
// frame limit for frame_too_large). error() returns just
// the code; error_info() returns the full record.

#include <cassert>
#include <cstdint>
#include <cstdlib>
#include <string>
#include <type_traits>
#include <utility>
#include <variant>

namespace parley {

enum class error {
    ok = 0,
    transport_error,     // transport send/recv failed
    peer_closed,         // peer closed the transport mid-frame
    truncated_frame,     // frame ended before its length prefix promised
    frame_too_large,     // length prefix exceeds the frame limit
    decode_failed,       // codec rejected the payload bytes
    protocol_violation,  // peer sent a branch label outside the protocol
    invalid_state,       // operation on a consumed (moved-from) endpoint
};

inline const char* to_string(error e) noexcept {
    switch (e) {
        case error::ok: return "ok";
        case error::transport_error: return "transport_error";
        case error::peer_closed: return "peer_closed";
        case error::truncated_frame: return "truncated_frame";
        case error::frame_too_large: return "frame_too_large";
        case error::decode_failed: return "decode_failed";
        case error::protocol_violation: return "protocol_violation";
        case error::invalid_state: return "invalid_state";
    }
    return "unknown";
}

// An error code with numeric context. Fields that do not
// apply to a failure are 0:
//   frame_too_large:     observed = declared length,
//                        expected = frame limit
//   truncated_frame:     observed = bytes received
//   decode_failed:       observed = payload bytes available
//   protocol_violation:  observed = branch index received,
//                        expected = branch count
//                        (or payload size vs 4 for a malformed
//                        branch frame)
struct error_info {
    error code = error::ok;
    std::uint32_t expected = 0;
    std::uint32_t observed = 0;
};

inline std::string to_string(error_info info) {
    std::string out = to_string(info.code);
    if (info.expected != 0 || info.observed != 0) {
        out += " (expected ";
        out += std::to_string(info.expected);
        out += ", observed ";
        out += std::to_string(info.observed);
        out += ")";
    }
    return out;
}

namespace detail {

// Saturating conversion for context fields.
inline std::uint32_t context_u32(std::size_t v) noexcept {
    return v > 0xffffffffu ? 0xffffffffu : static_cast<std::uint32_t>(v);
}

}  // namespace detail

template <class T, class E = error>
class result {
    // With E == error the failure state stores the full
    // error_info; other error types are stored as-is.
    // (Types are ::parley::-qualified: the error() and
    // error_info() members hide the type names in class
    // scope.)
    using stored_error = std::conditional_t<
        std::is_same_v<E, ::parley::error>, ::parley::error_info, E>;

    static stored_error store(E err) {
        if constexpr (std::is_same_v<E, ::parley::error>) {
            return ::parley::error_info{err, 0, 0};
        } else {
            return err;
        }
    }

public:
    using value_type = T;
    using error_type = E;

    result(T value) : storage_(std::in_place_index<0>, std::move(value)) {}
    result(E err) : storage_(std::in_place_index<1>, store(err)) {}

    template <class U = E,
              std::enable_if_t<std::is_same_v<U, ::parley::error>, int> = 0>
    result(::parley::error_info info)
        : storage_(std::in_place_index<1>, info) {}

    result(const result&) = default;
    result(result&&) = default;
    result& operator=(const result&) = default;
    result& operator=(result&&) = default;

    bool has_value() const noexcept { return storage_.index() == 0; }
    explicit operator bool() const noexcept { return has_value(); }

    T& value() & {
        check();
        return std::get<0>(storage_);
    }
    const T& value() const& {
        check();
        return std::get<0>(storage_);
    }
    T&& value() && {
        check();
        return std::get<0>(std::move(storage_));
    }

    E error() const noexcept {
        if (has_value()) return E{};
        if constexpr (std::is_same_v<E, ::parley::error>) {
            return std::get<1>(storage_).code;
        } else {
            return std::get<1>(storage_);
        }
    }

    // Full failure record. Meaningful when E is parley::error;
    // returns a default error_info otherwise or on success.
    ::parley::error_info error_info() const noexcept {
        if (has_value()) return {};
        if constexpr (std::is_same_v<E, ::parley::error>) {
            return std::get<1>(storage_);
        } else {
            return {};
        }
    }

private:
    void check() const {
        if (!has_value()) {
            assert(false && "parley: value() called on a failed result");
            std::abort();
        }
    }

    std::variant<T, stored_error> storage_;
};

template <class E>
class result<void, E> {
public:
    using value_type = void;
    using error_type = E;

    result() noexcept : err_(E{}), has_(true) {}
    result(E err) noexcept
        : err_(err),
          info_(std::is_same_v<E, ::parley::error>
                    ? ::parley::error_info{err, 0, 0}
                    : ::parley::error_info{}),
          has_(false) {}

    template <class U = E,
              std::enable_if_t<std::is_same_v<U, ::parley::error>, int> = 0>
    result(::parley::error_info info) noexcept
        : err_(info.code), info_(info), has_(false) {}

    bool has_value() const noexcept { return has_; }
    explicit operator bool() const noexcept { return has_; }
    void value() const {
        if (!has_) {
            assert(false && "parley: value() called on a failed result");
            std::abort();
        }
    }
    E error() const noexcept { return has_ ? E{} : err_; }
    ::parley::error_info error_info() const noexcept {
        return has_ ? ::parley::error_info{} : info_;
    }

private:
    E err_;
    ::parley::error_info info_{};
    bool has_;
};

}  // namespace parley
