#pragma once

#include <atomic>
#include <cstdint>
#include <string>
#include <vector>

#include "auth/models.hpp"
#include "auth/permission_engine.hpp"
#include "auth/session_cache.hpp"

namespace auth {

// Authorization gateway core: token -> session -> permission decision.
// Stateless and thread-safe; embed into an HTTP/gRPC front-end or run
// as a standalone daemon (see src/main.cpp).
class AuthGateway {
public:
    struct Metrics {
        std::uint64_t requests      = 0;
        std::uint64_t allowed       = 0;
        std::uint64_t denied        = 0;
        std::uint64_t unknown_token = 0;
        std::uint64_t expired_token = 0;
    };

    AuthGateway(SessionCache& sessions, PermissionEngine& permissions);

    [[nodiscard]] AuthDecision authorize(const std::string& token,
                                         const std::string& resource,
                                         const std::string& action);

    // Batch authorization for one token — session resolved once.
    [[nodiscard]] std::vector<AuthDecision> authorize_batch(
        const std::string& token,
        const std::vector<PermissionEngine::Request>& requests);

    void login(Session session);  // register session after authentication
    void logout(const std::string& token);

    [[nodiscard]] Metrics metrics() const;

private:
    SessionCache& sessions_;
    PermissionEngine& permissions_;

    std::atomic<std::uint64_t> requests_{0};
    std::atomic<std::uint64_t> allowed_{0};
    std::atomic<std::uint64_t> denied_{0};
    std::atomic<std::uint64_t> unknown_token_{0};
    std::atomic<std::uint64_t> expired_token_{0};
};

} // namespace auth
