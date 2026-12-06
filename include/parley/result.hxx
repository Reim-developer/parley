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
#include <new>
#include <string>
#include <type_traits>
#include <utility>

namespace parley {

#if defined(_MSC_VER)
#define PARLEY_DETAIL_NOINLINE __declspec(noinline)
#define PARLEY_DETAIL_COLD
#elif defined(__GNUC__) || defined(__clang__)
#define PARLEY_DETAIL_NOINLINE __attribute__((noinline))
#define PARLEY_DETAIL_COLD __attribute__((cold))
#else
#define PARLEY_DETAIL_NOINLINE
#define PARLEY_DETAIL_COLD
#endif

enum class error {
    ok = 0,
    transport_error,     // transport send/recv failed
    peer_closed,         // peer closed the transport mid-frame
    truncated_frame,     // frame ended before its length prefix promised
    frame_too_large,     // length prefix exceeds the frame limit
    decode_failed,       // codec rejected the payload bytes
    protocol_violation,  // peer sent a branch label outside the protocol
    invalid_state,       // operation on a consumed (moved-from) endpoint
    would_block,         // non-blocking transport has no byte available;
                         // the endpoint is not consumed and the
                         // operation may be retried
    cancelled,           // async operation cancelled through its
                         // cancellation token; the endpoint is
                         // consumed, as for other failures
    protocol_mismatch,   // handshake: the peer's protocol
                         // fingerprint matches neither the
                         // local protocol nor its declared
                         // predecessor; no session byte was
                         // exchanged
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
        case error::would_block: return "would_block";
        case error::cancelled: return "cancelled";
        case error::protocol_mismatch: return "protocol_mismatch";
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
//   protocol_mismatch:   expected = low 32 bits of the
//                        expected peer fingerprint,
//                        observed = low 32 bits of the
//                        received fingerprint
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

template <class T>
struct dependent_false : std::false_type {};

// Builds a failed Next result from an error of type E.
// When E is parley::error the full error_info record
// propagates; for a custom error type the error value
// itself propagates and Next must carry the same E.
template <class Next, class E>
Next error_result(E err, ::parley::error_info info) {
    if constexpr (std::is_same_v<E, ::parley::error>) {
        static_assert(
            std::is_same_v<typename Next::error_type, ::parley::error>,
            "parley: result combinator chain must keep "
            "parley::error as the error type");
        return Next(info);
    } else {
        static_assert(
            std::is_same_v<typename Next::error_type, E>,
            "parley: result combinator chain must keep the "
            "same custom error type");
        return Next(err);
    }
}

// Call-result deduction through a function template's
// trailing return type. std::invoke_result_t hard-errors
// (C2794/C2938) on MSVC for some generic-lambda callables
// instead of yielding the return type; deducing through
// this probe's decltype does not.
template <class F, class... Args>
auto call_probe(F&& f, Args&&... args)
    -> decltype(f(std::forward<Args>(args)...));

template <class F, class... Args>
using call_result_t =
    decltype(call_probe(std::declval<F>(), std::declval<Args>()...));

}  // namespace detail

template <class T, class E = error>
class result;

template <class E>
class result<void, E>;

template <class E>
class [[nodiscard]] result<void, E> {
public:
    using value_type = void;
    using error_type = E;

    result() noexcept : err_(E{}), has_(true) {}
    result(E err) noexcept : err_(err), has_(false) {
        if constexpr (std::is_same_v<E, ::parley::error>) {
            info_ = ::parley::error_info{err, 0, 0};
        }
    }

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

    template <class F>
    auto and_then(F&& f) && {
        using next_result = std::decay_t<detail::call_result_t<F&>>;
        if (!has_) return detail::error_result<next_result>(err_, info_);
        return f();
    }

    template <class F>
    auto transform(F&& f) && {
        using U = std::decay_t<detail::call_result_t<F&>>;
        if (!has_) return detail::error_result<result<U, E>>(err_, info_);
        if constexpr (std::is_void_v<U>) {
            f();
            return result<void, E>{};
        } else {
            return result<U, E>(f());
        }
    }

    // Error-path chaining: or_else applies f to the
    // error (error_info when E is parley::error, the E
    // value otherwise); f returns a result<void, E>,
    // which becomes the result (recovery or a replacement
    // failure). On success f is not called. map_error
    // transforms the error and keeps the failure.
    template <class F>
    auto or_else(F&& f) && {
        using arg_type = std::conditional_t<
            std::is_same_v<E, ::parley::error>, ::parley::error_info, E>;
        using next_result =
            std::decay_t<detail::call_result_t<F&, arg_type>>;
        if (has_) return next_result{};
        if constexpr (std::is_same_v<E, ::parley::error>) {
            return f(error_info());
        } else {
            return f(err_);
        }
    }

    template <class F>
    auto map_error(F&& f) && {
        if (has_) return result<void, E>{};
        if constexpr (std::is_same_v<E, ::parley::error>) {
            return result<void, E>(f(error_info()));
        } else {
            return result<void, E>(f(err_));
        }
    }

private:
    E err_;
    ::parley::error_info info_{};
    bool has_;
};


template <class T, class E>
class [[nodiscard]] result {
public:
    using value_type = T;
    using error_type = E;

    result(T value) : has_(true) { new (storage_) T(std::move(value)); }

    // Value construction from anything convertible to T
    // (e.g. loop_outcome from again()/done()).
    template <class U,
              std::enable_if_t<std::is_constructible_v<T, U&&> &&
                                   !std::is_same_v<std::decay_t<U>, T> &&
                                   !std::is_same_v<std::decay_t<U>, E> &&
                                   !std::is_same_v<std::decay_t<U>,
                                                   ::parley::error_info>,
                               int> = 0>
    result(U&& value) : result(T(std::forward<U>(value))) {}

    result(E err) noexcept : err_(err), has_(false) {
        if constexpr (std::is_same_v<E, ::parley::error>) {
            info_ = ::parley::error_info{err, 0, 0};
        }
    }

    template <class U = E,
              std::enable_if_t<std::is_same_v<U, ::parley::error>, int> = 0>
    result(::parley::error_info info) noexcept
        : err_(info.code), info_(info), has_(false) {}

    result(const result& other)
        : err_(other.err_), info_(other.info_), has_(other.has_) {
        if constexpr (std::is_copy_constructible_v<T>) {
            if (has_) new (storage_) T(other.value_ref());
        } else {
            static_assert(detail::dependent_false<T>::value,
                          "parley: result<T> is not copyable because T "
                          "is not copyable; move the result instead");
        }
    }

    result(result&& other) noexcept(
        std::is_nothrow_move_constructible_v<T>)
        : err_(other.err_), info_(other.info_), has_(other.has_) {
        if (has_) new (storage_) T(std::move(other.value_ref()));
    }

    result& operator=(const result& other) {
        if (this != &other) {
            if constexpr (std::is_copy_constructible_v<T>) {
                destroy();
                err_ = other.err_;
                info_ = other.info_;
                has_ = false;
                if (other.has_) {
                    new (storage_) T(other.value_ref());
                    has_ = true;
                }
            } else {
                static_assert(detail::dependent_false<T>::value,
                              "parley: result<T> is not copyable because "
                              "T is not copyable; move the result "
                              "instead");
            }
        }
        return *this;
    }

    result& operator=(result&& other) noexcept(
        std::is_nothrow_move_constructible_v<T>) {
        if (this != &other) {
            destroy();
            err_ = other.err_;
            info_ = other.info_;
            has_ = false;
            if (other.has_) {
                new (storage_) T(std::move(other.value_ref()));
                has_ = true;
            }
        }
        return *this;
    }

    ~result() { destroy(); }

    bool has_value() const noexcept { return has_; }
    explicit operator bool() const noexcept { return has_; }

    T& value() & {
        check();
        return value_ref();
    }
    const T& value() const& {
        check();
        return value_ref();
    }
    T&& value() && {
        check();
        return std::move(value_ref());
    }

    E error() const noexcept { return has_ ? E{} : err_; }

    // Full failure record. Meaningful when E is parley::error;
    // returns a default error_info otherwise or on success.
    ::parley::error_info error_info() const noexcept {
        return has_ ? ::parley::error_info{} : info_;
    }

    // Monadic chaining. and_then applies f to the value;
    // f returns a result<U>, which becomes the result.
    // transform applies f to the value and wraps its return
    // value. On failure both propagate the error unchanged
    // and f is not called.
    template <class F>
    auto and_then(F&& f) && {
        using next_result = std::decay_t<detail::call_result_t<F&, T&&>>;
        if (!has_) return detail::error_result<next_result>(err_, info_);
        return f(std::move(*this).value());
    }

    template <class F>
    auto transform(F&& f) && {
        using U = std::decay_t<detail::call_result_t<F&, T&&>>;
        if (!has_) return detail::error_result<result<U, E>>(err_, info_);
        if constexpr (std::is_void_v<U>) {
            f(std::move(*this).value());
            return result<void, E>{};
        } else {
            return result<U, E>(f(std::move(*this).value()));
        }
    }

    // Error-path chaining. or_else applies f to the
    // error (error_info when E is parley::error, the E
    // value otherwise); f returns a result<T, E>, which
    // becomes the result (recovery or a replacement
    // failure). map_error transforms the error and keeps
    // the failure. On success neither calls f.
    template <class F>
    auto or_else(F&& f) && {
        using arg_type = std::conditional_t<
            std::is_same_v<E, ::parley::error>, ::parley::error_info, E>;
        using next_result =
            std::decay_t<detail::call_result_t<F&, arg_type>>;
        if (has_) return next_result(std::move(*this).value());
        if constexpr (std::is_same_v<E, ::parley::error>) {
            return f(error_info());
        } else {
            return f(err_);
        }
    }

    template <class F>
    auto map_error(F&& f) && {
        if (has_) return result<T, E>(std::move(*this).value());
        if constexpr (std::is_same_v<E, ::parley::error>) {
            return result<T, E>(f(error_info()));
        } else {
            return result<T, E>(f(err_));
        }
    }

private:
    T& value_ref() { return *reinterpret_cast<T*>(storage_); }
    const T& value_ref() const {
        return *reinterpret_cast<const T*>(storage_);
    }

    void destroy() {
        if (has_) value_ref().~T();
    }

    PARLEY_DETAIL_NOINLINE PARLEY_DETAIL_COLD void check() const {
        if (!has_) {
            assert(false && "parley: value() called on a failed result");
            std::abort();
        }
    }

    alignas(T) unsigned char storage_[sizeof(T)];
    E err_{};
    ::parley::error_info info_{};
    bool has_ = false;
};

}  // namespace parley
