// Standalone kv server. Usage:
//   kv_server [--v1-only] [req_port] [notify_port]
// Ports default to ephemeral (0); the bound ports are
// printed. Runs until SIGINT/SIGTERM, then stops
// gracefully and prints statistics.

#include "kv/server.hxx"

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <thread>
#include <chrono>

#include <csignal>

namespace {
std::atomic<bool> g_stop{false};
void on_signal(int) { g_stop.store(true); }
}  // namespace

int main(int argc, char** argv) {
    kv::server_config config;
    config.verbose = true;
    int positional = 0;
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--v1-only") == 0) {
            config.v1_only = true;
        } else if (positional == 0) {
            config.req_port =
                static_cast<std::uint16_t>(std::atoi(argv[i]));
            ++positional;
        } else if (positional == 1) {
            config.notify_port =
                static_cast<std::uint16_t>(std::atoi(argv[i]));
            ++positional;
        } else {
            std::printf("usage: kv_server [--v1-only] [req_port] "
                        "[notify_port]\n");
            return 1;
        }
    }

    kv::kv_server server;
    if (!server.start(config)) {
        std::printf("kv_server: failed to start\n");
        return 1;
    }
    std::printf("kv_server: req_port=%u notify_port=%u%s\n",
                server.req_port(), server.notify_port(),
                config.v1_only ? " (v1-only)" : "");
    std::fflush(stdout);

    std::signal(SIGINT, on_signal);
    std::signal(SIGTERM, on_signal);
    while (!g_stop.load()) {
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    server.stop();
    const auto stats = server.stats();
    std::printf(
        "kv_server stopped: sessions=%llu denied=%llu ops=%llu "
        "notifications=%llu acks=%llu handshake_failures=%llu\n",
        (unsigned long long)stats.sessions_served,
        (unsigned long long)stats.auth_denied,
        (unsigned long long)stats.ops_served,
        (unsigned long long)stats.notifications_sent,
        (unsigned long long)stats.acks_received,
        (unsigned long long)stats.handshake_failures);
    return 0;
}
