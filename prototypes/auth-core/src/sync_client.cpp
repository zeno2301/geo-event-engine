#include "auth/sync_client.hpp"

#include <algorithm>
#include <thread>
#include <utility>

namespace auth {

// --- CircuitBreaker --------------------------------------------------------

CircuitBreaker::CircuitBreaker(int failure_threshold, std::chrono::seconds cooldown)
    : threshold_(failure_threshold), cooldown_(cooldown) {}

bool CircuitBreaker::allow_request() {
    if (!open_.load(std::memory_order_relaxed)) return true;
    const auto opened = opened_at_.load(std::memory_order_relaxed);
    if (std::chrono::steady_clock::now() - opened >= cooldown_) {
        open_.store(false, std::memory_order_relaxed);
        failures_.store(0, std::memory_order_relaxed);
        return true;  // half-open: let one probe through
    }
    return false;
}

void CircuitBreaker::on_success() {
    failures_.store(0, std::memory_order_relaxed);
    open_.store(false, std::memory_order_relaxed);
}

void CircuitBreaker::on_failure() {
    const int n = failures_.fetch_add(1, std::memory_order_relaxed) + 1;
    if (n >= threshold_) {
        opened_at_.store(std::chrono::steady_clock::now(), std::memory_order_relaxed);
        open_.store(true, std::memory_order_relaxed);
    }
}

// --- SyncClient ------------------------------------------------------------

SyncClient::SyncClient(ITransport& transport, Config config)
    : transport_(transport), config_(std::move(config)) {}

bool SyncClient::call_with_retry(const std::string& url, const std::string& payload) {
    if (!breaker_.allow_request()) return false;
    auto backoff = config_.backoff_base;
    for (int attempt = 0; attempt <= config_.max_retries; ++attempt) {
        const int status = transport_.post(url, payload);
        if (status >= 200 && status < 300) {
            breaker_.on_success();
            return true;
        }
        if (status >= 400 && status < 500 && status != 429)
            return false;  // client error — retrying won't help
        breaker_.on_failure();
        if (attempt < config_.max_retries) {
            std::this_thread::sleep_for(backoff);
            backoff *= 2;  // exponential backoff (add jitter in production)
        }
    }
    return false;
}

SyncStats SyncClient::push_users(const std::vector<UserRecord>& users) {
    SyncStats stats;
    for (std::size_t i = 0; i < users.size(); i += config_.batch_size) {
        const std::size_t end = std::min(i + config_.batch_size, users.size());
        std::string payload = "{\"users\":[";
        for (std::size_t j = i; j < end; ++j) {
            if (j > i) payload += ',';
            payload += serialize_user(users[j]);
        }
        payload += "]}";
        if (call_with_retry(config_.base_url + "/sync/users", payload))
            stats.users_pushed += (end - i);
        else
            stats.failures += (end - i);
    }
    return stats;
}

SyncStats SyncClient::push_roles(const std::vector<Role>& roles) {
    SyncStats stats;
    for (std::size_t i = 0; i < roles.size(); i += config_.batch_size) {
        const std::size_t end = std::min(i + config_.batch_size, roles.size());
        std::string payload = "{\"roles\":[";
        for (std::size_t j = i; j < end; ++j) {
            if (j > i) payload += ',';
            payload += serialize_role(roles[j]);
        }
        payload += "]}";
        if (call_with_retry(config_.base_url + "/sync/roles", payload))
            stats.roles_pushed += (end - i);
        else
            stats.failures += (end - i);
    }
    return stats;
}

SyncStats SyncClient::pull_users(std::chrono::system_clock::time_point /*since*/,
                                 std::vector<UserRecord>& /*out*/) {
    // Delta pull: GET /sync/users?since=<rfc3339>, then parse JSON into
    // UserRecord entries (use nlohmann/json in production).
    SyncStats stats;
    return stats;
}

SyncStats SyncClient::pull_roles(std::vector<Role>& /*out*/) {
    SyncStats stats;
    return stats;
}

std::string SyncClient::serialize_user(const UserRecord& record) const {
    // NOTE: hand-rolled JSON for the core module; production code should
    // use a real JSON library (nlohmann/json) for proper escaping.
    std::string out = "{\"id\":\"" + record.user.id + "\",\"login\":\"" + record.user.login +
                      "\",\"display_name\":\"" + record.user.display_name +
                      "\",\"department\":\"" + record.user.department +
                      "\",\"active\":" + (record.user.active ? "true" : "false") +
                      ",\"role_ids\":[";
    for (std::size_t i = 0; i < record.role_ids.size(); ++i) {
        if (i) out += ',';
        out += '"' + record.role_ids[i] + '"';
    }
    out += "]}";
    return out;
}

std::string SyncClient::serialize_role(const Role& role) const {
    std::string out = "{\"id\":\"" + role.id + "\",\"name\":\"" + role.name +
                      "\",\"permissions\":[";
    for (std::size_t i = 0; i < role.permissions.size(); ++i) {
        if (i) out += ',';
        out += '"' + role.permissions[i] + '"';
    }
    out += "]}";
    return out;
}

} // namespace auth
