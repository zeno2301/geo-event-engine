#pragma once

#include <atomic>
#include <chrono>
#include <cstddef>
#include <string>
#include <vector>

#include "auth/models.hpp"

namespace auth {

// Transport abstraction: REST (libcurl) or gRPC implementations plug in
// here, keeping the sync logic transport-agnostic.
struct ITransport {
    virtual ~ITransport() = default;
    // POST a payload, return HTTP status (0 = transport-level error).
    virtual int post(const std::string& url, const std::string& payload) = 0;
    // GET a URL, fill response body, return HTTP status.
    virtual int get(const std::string& url, std::string& response_body) = 0;
};

// Circuit breaker: after N consecutive failures the client fails fast
// for a cooldown window instead of hammering a dead peer.
class CircuitBreaker {
public:
    explicit CircuitBreaker(int failure_threshold = 5,
                            std::chrono::seconds cooldown = std::chrono::seconds{30});
    [[nodiscard]] bool allow_request();
    void on_success();
    void on_failure();

private:
    int threshold_;
    std::chrono::seconds cooldown_;
    std::atomic<int> failures_{0};
    std::atomic<bool> open_{false};
    std::atomic<std::chrono::steady_clock::time_point> opened_at_{};
};

// Account synchronization client: pushes/pulls users & roles between
// the corporate directory (PostgreSQL) and external IS contours.
class SyncClient {
public:
    struct Config {
        std::string base_url;  // e.g. https://is-contour-01.local/api/v1
        int max_retries = 3;
        std::chrono::milliseconds backoff_base{100};
        std::size_t batch_size = 500;  // records per HTTP call
    };

    SyncClient(ITransport& transport, Config config);

    [[nodiscard]] SyncStats push_users(const std::vector<UserRecord>& users);
    [[nodiscard]] SyncStats push_roles(const std::vector<Role>& roles);
    [[nodiscard]] SyncStats pull_users(std::chrono::system_clock::time_point since,
                                       std::vector<UserRecord>& out);
    [[nodiscard]] SyncStats pull_roles(std::vector<Role>& out);

    [[nodiscard]] bool healthy() const { return breaker_.allow_request(); }

private:
    [[nodiscard]] bool call_with_retry(const std::string& url, const std::string& payload);
    [[nodiscard]] std::string serialize_user(const UserRecord& record) const;
    [[nodiscard]] std::string serialize_role(const Role& role) const;

    ITransport& transport_;
    Config config_;
    mutable CircuitBreaker breaker_;
};

} // namespace auth
