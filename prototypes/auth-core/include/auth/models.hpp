#pragma once

#include <chrono>
#include <cstdint>
#include <string>
#include <vector>

namespace auth {

// ---------------------------------------------------------------------------
// Core domain models shared by the gateway, cache, engine and sync client.
// ---------------------------------------------------------------------------

struct User {
    std::string id;            // corporate directory id (UUID)
    std::string login;         // unique login
    std::string display_name;
    std::string department;
    bool        active = true;
};

struct Role {
    std::string id;
    std::string name;
    // Permissions in "resource:action" form; "*" is a wildcard.
    // Examples: "docs:read", "docs:*", "*:read", "*:*"
    std::vector<std::string> permissions;
};

struct UserRecord {
    User user;
    std::vector<std::string> role_ids;
};

struct Session {
    std::string token;
    std::string user_id;
    std::vector<std::string> role_ids;   // resolved via PermissionEngine
    std::chrono::steady_clock::time_point created_at;
    std::chrono::steady_clock::time_point expires_at;

    [[nodiscard]] bool expired() const noexcept {
        return std::chrono::steady_clock::now() >= expires_at;
    }
};

struct AuthDecision {
    bool        allowed = false;
    std::string reason;   // ok | unknown_token | expired_token | forbidden
    std::string user_id;
};

struct SyncStats {
    std::size_t users_pushed = 0;
    std::size_t users_pulled = 0;
    std::size_t roles_pushed = 0;
    std::size_t conflicts    = 0;
    std::size_t failures     = 0;
};

} // namespace auth
