#include "auth/auth_gateway.hpp"

#include <utility>

namespace auth {

AuthGateway::AuthGateway(SessionCache& sessions, PermissionEngine& permissions)
    : sessions_(sessions), permissions_(permissions) {}

void AuthGateway::login(Session session) {
    sessions_.put(std::move(session));
}

void AuthGateway::logout(const std::string& token) {
    sessions_.erase(token);
}

AuthDecision AuthGateway::authorize(const std::string& token,
                                    const std::string& resource,
                                    const std::string& action) {
    requests_.fetch_add(1, std::memory_order_relaxed);

    auto session = sessions_.get(token);
    if (!session) {
        unknown_token_.fetch_add(1, std::memory_order_relaxed);
        denied_.fetch_add(1, std::memory_order_relaxed);
        return {false, "unknown_token", ""};
    }
    if (session->expired()) {  // belt & braces; cache already evicts
        expired_token_.fetch_add(1, std::memory_order_relaxed);
        denied_.fetch_add(1, std::memory_order_relaxed);
        return {false, "expired_token", session->user_id};
    }

    const auto effective = permissions_.resolve(session->role_ids);
    if (permissions_.allows(effective, resource, action)) {
        allowed_.fetch_add(1, std::memory_order_relaxed);
        return {true, "ok", session->user_id};
    }
    denied_.fetch_add(1, std::memory_order_relaxed);
    return {false, "forbidden", session->user_id};
}

std::vector<AuthDecision> AuthGateway::authorize_batch(
    const std::string& token,
    const std::vector<PermissionEngine::Request>& requests) {
    std::vector<AuthDecision> out;
    out.reserve(requests.size());
    requests_.fetch_add(requests.size(), std::memory_order_relaxed);

    auto session = sessions_.get(token);
    if (!session) {
        unknown_token_.fetch_add(1, std::memory_order_relaxed);
        denied_.fetch_add(requests.size(), std::memory_order_relaxed);
        for (std::size_t i = 0; i < requests.size(); ++i)
            out.push_back({false, "unknown_token", ""});
        return out;
    }

    const auto effective = permissions_.resolve(session->role_ids);
    const std::vector<char> verdicts = permissions_.allows_batch(effective, requests);
    for (std::size_t i = 0; i < requests.size(); ++i) {
        if (verdicts[i]) {
            allowed_.fetch_add(1, std::memory_order_relaxed);
            out.push_back({true, "ok", session->user_id});
        } else {
            denied_.fetch_add(1, std::memory_order_relaxed);
            out.push_back({false, "forbidden", session->user_id});
        }
    }
    return out;
}

AuthGateway::Metrics AuthGateway::metrics() const {
    Metrics m;
    m.requests      = requests_.load(std::memory_order_relaxed);
    m.allowed       = allowed_.load(std::memory_order_relaxed);
    m.denied        = denied_.load(std::memory_order_relaxed);
    m.unknown_token = unknown_token_.load(std::memory_order_relaxed);
    m.expired_token = expired_token_.load(std::memory_order_relaxed);
    return m;
}

} // namespace auth
