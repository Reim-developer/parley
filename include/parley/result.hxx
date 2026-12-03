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

#include <cassert>
#include <cstdlib>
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

template <class T, class E = error>
class result {
public:
    using value_type = T;
    using error_type = E;

    result(T value) : storage_(std::in_place_index<0>, std::move(value)) {}
    result(E err) : storage_(std::in_place_index<1>, err) {}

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
        return has_value() ? E{} : std::get<1>(storage_);
    }

private:
    void check() const {
        if (!has_value()) {
            assert(false && "parley: value() called on a failed result");
            std::abort();
        }
    }

    std::variant<T, E> storage_;
};

template <class E>
class result<void, E> {
public:
    using value_type = void;
    using error_type = E;

    result() noexcept : err_(E{}), has_(true) {}
    result(E err) noexcept : err_(err), has_(false) {}

    bool has_value() const noexcept { return has_; }
    explicit operator bool() const noexcept { return has_; }
    void value() const {
        if (!has_) {
            assert(false && "parley: value() called on a failed result");
            std::abort();
        }
    }
    E error() const noexcept { return has_ ? E{} : err_; }

private:
    E err_;
    bool has_;
};

}  // namespace parley
