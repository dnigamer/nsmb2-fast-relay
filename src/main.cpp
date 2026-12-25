#include "options.hpp"
#include "room_server.hpp"

#include <chrono>
#include <csignal>
#include <cstdio>
#include <string>
#include <thread>

namespace {

volatile std::sig_atomic_t g_stop_requested = 0;

void HandleSignal(int) {
    g_stop_requested = 1;
}

} // namespace

int main(int argc, char** argv) {
    fastrelay::CliOptions options;
    std::string error;
    if (!fastrelay::ParseOptions(argc, argv, &options, &error)) {
        std::fprintf(stderr, "error: %s\n\n%s", error.c_str(), fastrelay::Usage().c_str());
        return 1;
    }
    if (options.help) {
        std::fputs(fastrelay::Usage().c_str(), stdout);
        return 0;
    }
    if (options.version) {
        std::printf("%s\n", fastrelay::Version().c_str());
        return 0;
    }
    if (!options.password_file.empty()) {
        if (!fastrelay::ReadPasswordFile(options.password_file, &options.config.password, &error)) {
            std::fprintf(stderr, "error: %s\n", error.c_str());
            return 1;
        }
    }

    if (std::signal(SIGINT, HandleSignal) == SIG_ERR ||
        std::signal(SIGTERM, HandleSignal) == SIG_ERR) {
        std::fprintf(stderr, "error: failed to install signal handlers\n");
        return 1;
    }

    fastrelay::RoomServer server(options.config);
    if (!server.Start(&error)) {
        std::fprintf(stderr, "error: failed to start server: %s\n", error.c_str());
        return 1;
    }

    const fastrelay::ServerConfig& config = options.config;
    std::printf("fast-relay listening on %s:%u (room \"%s\", slots %u, mode: %s)\n",
                config.bind_address.c_str(), static_cast<unsigned>(server.port()),
                config.room_name.c_str(), static_cast<unsigned>(config.max_members),
                config.reliable_data ? "reliable-data" : "fast");
    std::fflush(stdout);

    const auto stats_interval = std::chrono::milliseconds(10000);
    auto last_stats_print = std::chrono::steady_clock::now();
    while (!g_stop_requested) {
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
        if (config.verbose) {
            const auto now = std::chrono::steady_clock::now();
            if (fastrelay::PeriodicStatsDue(last_stats_print, now, stats_interval)) {
                std::printf("stats: %s\n", fastrelay::FormatStats(server.stats()).c_str());
                std::fflush(stdout);
                last_stats_print = now;
            }
        }
    }

    server.Stop();
    const fastrelay::ServerStats stats = server.stats();
    std::printf("fast-relay stopped\n");
    std::printf("stats: %s\n", fastrelay::FormatStats(stats).c_str());
    std::fflush(stdout);
    return 0;
}
