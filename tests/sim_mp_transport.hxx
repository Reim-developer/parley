#pragma once

// parley async multiparty transport over simulnetx
// TCP: one sim_tcp_transport per peer role, indexed by
// role position. Operations delegate to the peer's
// connection; abort closes every connection. Role
// indices outside the peer set report failure
// completions instead of indexing out of bounds.

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <utility>

#include <parley/parley.hxx>

#include "sim_tcp_transport.hxx"

namespace parley_sim {

class sim_mp_transport {
public:
    static constexpr std::size_t max_roles = 8;

    sim_mp_transport() = default;

    void set_peer(std::size_t role, sim_tcp_transport transport) {
        if (role < max_roles) peers_[role] = std::move(transport);
    }

    template <class F>
    void async_send_to(std::size_t role, const std::uint8_t* data,
                       std::size_t size, F&& done) {
        if (role >= max_roles || !peers_[role]) {
            done(false);
            return;
        }
        peers_[role]->async_send(data, size, std::forward<F>(done));
    }

    template <class F>
    void async_recv_from(std::size_t role, std::uint8_t* data,
                         std::size_t size, F&& done) {
        if (role >= max_roles || !peers_[role]) {
            done(parley::recv_outcome{parley::recv_status::closed, 0});
            return;
        }
        peers_[role]->async_recv(data, size, std::forward<F>(done));
    }

    void abort() {
        for (auto& peer : peers_) {
            if (peer) peer->abort();
        }
    }

private:
    std::array<std::optional<sim_tcp_transport>, max_roles> peers_;
};

}  // namespace parley_sim
