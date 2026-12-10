#include <chrono>
#include <csignal>
#include <iostream>
#include <thread>
#include <utility>

#include "auth/auth_gateway.hpp"
#include "auth/permission_engine.hpp"
#include "auth/session_cache.hpp"

namespace {
volatile std::sig_atomic_t g_stop = 0;
void on_signal(int) { g_stop = 1; }
} // namespace

int main() {
    std::signal(SIGINT, on_signal);
    std::signal(SIGTERM, on_signal);

    auth::SessionCache sessions(/*capacity=*/100'000, /*shards=*/64);
    auth::PermissionEngine permissions;

    // Seed demo roles (production: loaded from PostgreSQL via
    // PostgresRepository::load_roles()).
    permissions.upsert_role({"role-admin", "admin", {"*:*"}});
    permissions.upsert_role({"role-user", "user",
                             {"docs:read", "docs:write", "profile:read"}});

    auth::AuthGateway gateway(sessions, permissions);

    // Demo session (production: created after successful authentication).
    auth::Session session;
    session.token = "demo-token";
    session.user_id = "user-42";
    session.role_ids = {"role-user"};
    session.created_at = std::chrono::steady_clock::now();
    session.expires_at = session.created_at + std::chrono::hours{8};
    gateway.login(std::move(session));

    const auto decision = gateway.authorize("demo-token", "docs", "read");
    std::cout << "authorize(docs:read) -> " << (decision.allowed ? "ALLOW" : "DENY")
              << " (" << decision.reason << ")\n";

    const auto denied = gateway.authorize("demo-token", "docs", "delete");
    std::cout << "authorize(docs:delete) -> " << (denied.allowed ? "ALLOW" : "DENY")
              << " (" << denied.reason << ")\n";

    while (!g_stop) std::this_thread::sleep_for(std::chrono::seconds{1});
    return 0;
}
