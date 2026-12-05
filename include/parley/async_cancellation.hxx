#pragma once

// Cancellation tokens for async operations: a
// cancellation_source cancels its tokens; tokens are
// passed per operation. cancel() is thread-safe.

#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <utility>
#include <vector>

namespace parley {

// --- cancellation ------------------------------------------
//
// A cancellation_source cancels its tokens. Tokens are
// passed per operation; a default-constructed token
// never cancels. cancel() is thread-safe and may run on
// any thread; registered callbacks run outside the
// internal lock. Registering a callback on an
// already-cancelled token invokes it immediately.

namespace detail {

struct cancellation_state {
    std::mutex mutex;
    bool cancelled = false;
    std::vector<std::pair<std::uint64_t, std::function<void()>>> callbacks;
    std::uint64_t next_id = 1;
};

}  // namespace detail

class cancellation_token {
public:
    cancellation_token() = default;

    explicit cancellation_token(
        std::shared_ptr<detail::cancellation_state> state)
        : state_(std::move(state)) {}

    bool cancelled() const noexcept {
        if (!state_) return false;
        std::lock_guard<std::mutex> lock(state_->mutex);
        return state_->cancelled;
    }

    bool valid() const noexcept { return state_ != nullptr; }

private:
    friend class cancellation_source;
    friend struct cancellation_registration;

    // Registers f to run on cancel; returns a registration
    // id, or 0 when f was invoked immediately (already
    // cancelled) or the token is empty.
    template <class F>
    std::uint64_t add_callback(F&& f) const {
        if (!state_) return 0;
        std::uint64_t id = 0;
        bool invoke_now = false;
        {
            std::lock_guard<std::mutex> lock(state_->mutex);
            if (state_->cancelled) {
                invoke_now = true;
            } else {
                id = state_->next_id++;
                state_->callbacks.emplace_back(
                    id, std::function<void()>(std::forward<F>(f)));
            }
        }
        if (invoke_now) f();
        return id;
    }

    void remove_callback(std::uint64_t id) const noexcept {
        if (!state_ || id == 0) return;
        std::lock_guard<std::mutex> lock(state_->mutex);
        auto& cbs = state_->callbacks;
        for (auto it = cbs.begin(); it != cbs.end(); ++it) {
            if (it->first == id) {
                cbs.erase(it);
                return;
            }
        }
    }

    std::shared_ptr<detail::cancellation_state> state_;
};

// RAII handle for one cancellation callback registration.
// Destruction unregisters the callback; a callback that
// cancel() has already claimed may still run once.
struct cancellation_registration {
    cancellation_registration() = default;

    template <class F>
    cancellation_registration(const cancellation_token& token, F&& f)
        : token_(token), id_(token.add_callback(std::forward<F>(f))) {}

    cancellation_registration(const cancellation_registration&) = delete;
    cancellation_registration& operator=(
        const cancellation_registration&) = delete;

    cancellation_registration(cancellation_registration&& other) noexcept
        : token_(std::move(other.token_)), id_(other.id_) {
        other.id_ = 0;
    }

    cancellation_registration& operator=(
        cancellation_registration&& other) noexcept {
        if (this != &other) {
            reset();
            token_ = std::move(other.token_);
            id_ = other.id_;
            other.id_ = 0;
        }
        return *this;
    }

    ~cancellation_registration() { reset(); }

    void reset() noexcept {
        token_.remove_callback(id_);
        id_ = 0;
    }

private:
    cancellation_token token_;
    std::uint64_t id_ = 0;
};

class cancellation_source {
public:
    cancellation_source()
        : state_(std::make_shared<detail::cancellation_state>()) {}

    cancellation_token token() const { return cancellation_token{state_}; }

    bool cancelled() const noexcept {
        std::lock_guard<std::mutex> lock(state_->mutex);
        return state_->cancelled;
    }

    // Cancels the token and runs every registered
    // callback once, outside the internal lock. Further
    // calls do nothing.
    void cancel() {
        std::vector<std::pair<std::uint64_t, std::function<void()>>> cbs;
        {
            std::lock_guard<std::mutex> lock(state_->mutex);
            if (state_->cancelled) return;
            state_->cancelled = true;
            cbs.swap(state_->callbacks);
        }
        for (auto& cb : cbs) cb.second();
    }

private:
    std::shared_ptr<detail::cancellation_state> state_;
};

}  // namespace parley
