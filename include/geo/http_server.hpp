#pragma once

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <vector>

namespace geo {

struct HttpRequest {
    std::string method;
    std::string path;
    std::string query;      // raw query string, without '?'
    std::string body;
    std::unordered_map<std::string, std::string> headers;  // lower-cased keys
    std::unordered_map<std::string, std::string> params;   // :name captures
};

struct HttpResponse {
    int status = 200;
    std::string content_type = "application/json";
    std::string body;

    static HttpResponse json(int status, std::string body);
    static HttpResponse text(int status, std::string body);
};

using HttpHandler = std::function<HttpResponse(const HttpRequest&)>;

// Minimal blocking HTTP/1.1 server on POSIX sockets: no external
// dependencies, no framework, thread-per-connection bounded by a fixed
// worker pool.
//
// Deliberately simple: this is a demo/REST facade for the engine, not a
// production edge proxy (no TLS, no keep-alive pipelining, no chunked
// uploads). Those are documented as out of scope in the README.
class HttpServer {
public:
    HttpServer(std::string host, std::uint16_t port, std::size_t threads = 4);
    ~HttpServer();

    HttpServer(const HttpServer&) = delete;
    HttpServer& operator=(const HttpServer&) = delete;

    // Registers a handler. Patterns support exact matches and :params,
    // e.g. "/api/v1/subscriptions/:id".
    void route(std::string_view method, std::string_view pattern, HttpHandler handler);

    bool start();   // binds + listens; false on failure
    void stop();

    [[nodiscard]] std::uint16_t port() const noexcept { return bound_port_; }
    [[nodiscard]] bool running() const noexcept { return running_.load(); }

private:
    struct Route {
        std::string method;
        std::string pattern;
        HttpHandler handler;
    };

    void accept_loop(std::stop_token token);
    void handle_connection(int fd);
    [[nodiscard]] HttpResponse dispatch(const HttpRequest& req);

    std::string host_;
    std::uint16_t port_;
    std::uint16_t bound_port_ = 0;
    std::size_t thread_count_;

    int listen_fd_ = -1;
    std::atomic<bool> running_{false};
    std::thread acceptor_;
    std::vector<std::jthread> workers_;

    std::mutex routes_mutex_;
    std::vector<Route> routes_;

    // Simple accept queue protected by a mutex + cv.
    std::mutex conn_mutex_;
    std::condition_variable_any conn_cv_;
    std::vector<int> pending_fds_;
};

// --- small helpers shared by the REST handlers -----------------------------

[[nodiscard]] std::string url_decode(std::string_view in);
[[nodiscard]] std::unordered_map<std::string, std::string> parse_query(
    std::string_view query);
[[nodiscard]] std::string json_escape(std::string_view in);
[[nodiscard]] bool parse_double(std::string_view s, double& out);
[[nodiscard]] bool parse_uint64(std::string_view s, std::uint64_t& out);

// Minimal HTTP GET /healthz client used by the container healthcheck.
// Returns true on a 200 response. Deliberately dependency-free.
[[nodiscard]] bool http_health_probe(const std::string& host, std::uint16_t port,
                                     int timeout_ms = 1500);

} // namespace geo
