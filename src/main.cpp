#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <string>
#include <string_view>
#include <thread>

#include "geo/api.hpp"
#include "geo/geo_engine.hpp"
#include "geo/http_server.hpp"

namespace {

std::atomic<bool> g_stop{false};

extern "C" void on_signal(int) { g_stop.store(true); }

std::size_t env_size(std::string_view name, std::size_t fallback) {
    const char* v = std::getenv(std::string(name).c_str());
    if (!v) return fallback;
    char* end = nullptr;
    const unsigned long parsed = std::strtoul(v, &end, 10);
    if (end == v || parsed == 0) return fallback;
    return static_cast<std::size_t>(parsed);
}

} // namespace

int main(int argc, char** argv) {
    // Container healthcheck mode: probe /healthz on the configured port
    // and exit 0/1. Keeps the image free of curl/wget.
    for (int i = 1; i < argc; ++i) {
        if (std::string_view(argv[i]) == "--healthcheck-probe") {
            return geo::http_health_probe(
                       std::getenv("GEOD_HOST") ? std::getenv("GEOD_HOST") : "127.0.0.1",
                       static_cast<std::uint16_t>(env_size("GEOD_PORT", 8080)))
                       ? 0
                       : 1;
        }
    }

    std::signal(SIGINT, on_signal);
    std::signal(SIGTERM, on_signal);

    // Environment-driven configuration — the same binary runs in the
    // container image (see Dockerfile) and locally.
    const char* host_env = std::getenv("GEOD_HOST");
    const std::string host = host_env ? host_env : "0.0.0.0";
    const std::size_t port = env_size("GEOD_PORT", 8080);
    const std::size_t workers = env_size("GEOD_WORKERS", 0);
    const std::size_t http_threads = env_size("GEOD_HTTP_THREADS", 4);

    geo::GeoEngine::Config cfg;
    cfg.worker_count = workers;
    cfg.max_batch_size = env_size("GEOD_BATCH_SIZE", 1024);

    std::atomic<std::uint64_t> matches{0};
    geo::GeoEngine engine(cfg, [&matches](const geo::Match& /*m*/) {
        // In production this fans out to Kafka/WebSocket/notifier.
        matches.fetch_add(1, std::memory_order_relaxed);
    });

    geo::HttpServer server(host, static_cast<std::uint16_t>(port), http_threads);
    geo::register_api_routes(server, engine);

    engine.start();
    if (!server.start()) {
        std::cerr << "geod: failed to bind " << host << ':' << port << '\n';
        return 1;
    }

    std::cout << "geod listening on http://" << host << ':' << server.port()
              << "  workers=" << (cfg.worker_count == 0
                                      ? std::thread::hardware_concurrency()
                                      : cfg.worker_count)
              << "  http_threads=" << http_threads << '\n'
              << std::flush;

    while (!g_stop.load()) {
        std::this_thread::sleep_for(std::chrono::milliseconds{100});
    }

    std::cout << "\ngeod: shutting down..." << std::endl;
    server.stop();
    engine.stop();

    const geo::EngineStats s = engine.stats();
    std::cout << "geod: ingested=" << s.ingested << " matched=" << s.matched
              << " batches=" << s.batches << '\n';
    return 0;
}
