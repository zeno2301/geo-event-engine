#include <cassert>
#include <chrono>
#include <thread>
#include <iostream>
#include <vector>

#include "auth/auth_gateway.hpp"
#include "auth/permission_engine.hpp"
#include "auth/session_cache.hpp"

int main() {
    using namespace auth;

    // --- Permission engine ---
    PermissionEngine engine;
    engine.upsert_role({"r-admin", "admin", {"*:*"}});
    engine.upsert_role({"r-user", "user", {"docs:read", "docs:write"}});
    engine.upsert_role({"r-auditor", "auditor", {"docs:*", "audit:read"}});

    const auto user = engine.resolve({"r-user"});
    assert(engine.allows(user, "docs", "read"));
    assert(engine.allows(user, "docs", "write"));
    assert(!engine.allows(user, "docs", "delete"));
    assert(!engine.allows(user, "admin", "read"));

    const auto auditor = engine.resolve({"r-auditor"});
    assert(engine.allows(auditor, "docs", "delete"));   // wildcard docs:*
    assert(engine.allows(auditor, "audit", "read"));
    assert(!engine.allows(auditor, "audit", "write"));

    const auto admin = engine.resolve({"r-admin"});
    assert(engine.allows(admin, "anything", "everything"));

    // Batch
    const std::vector<PermissionEngine::Request> batch = {
        {"docs", "read"}, {"docs", "delete"}, {"audit", "read"}};
    const auto verdicts = engine.allows_batch(user, batch);
    assert(verdicts[0] == 1 && verdicts[1] == 0 && verdicts[2] == 0);

    // --- Session cache ---
    SessionCache cache(1000, 16);
    Session s;
    s.token = "tok-1";
    s.user_id = "u-1";
    s.role_ids = {"r-user"};
    s.created_at = std::chrono::steady_clock::now();
    s.expires_at = s.created_at + std::chrono::minutes{30};
    cache.put(s);
    assert(cache.get("tok-1").has_value());
    assert(!cache.get("missing").has_value());

    // --- Gateway ---
    AuthGateway gateway(cache, engine);
    assert(gateway.authorize("tok-1", "docs", "read").allowed);
    assert(!gateway.authorize("tok-1", "docs", "delete").allowed);
    assert(!gateway.authorize("nope", "docs", "read").allowed);

    // --- Regression: destructor must not block for sweep_interval ---
    // The sweeper used to sleep_for(interval) with no way to interrupt,
    // so a warm cache blocked shutdown for up to 30 s by default. With
    // the condition_variable it must return almost immediately.
    {
        const auto started = std::chrono::steady_clock::now();
        {
            SessionCache slow_cache(1000, 16, std::chrono::seconds{5});
            // Let the sweeper enter its wait before destroying.
            std::this_thread::sleep_for(std::chrono::milliseconds{100});
            Session t;
            t.token = "tok-slow";
            t.user_id = "u-slow";
            t.created_at = std::chrono::steady_clock::now();
            t.expires_at = t.created_at + std::chrono::minutes{5};
            slow_cache.put(t);
        }
        const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - started).count();
        assert(ms < 1000 && "destructor blocked on the sweeper thread");
        std::cout << "destructor returned in " << ms << " ms (sweep interval 5000 ms)\n";
    }

    std::cout << "All tests passed\n";
    return 0;
}
