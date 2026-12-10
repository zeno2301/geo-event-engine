#pragma once

#include <cstdint>
#include <mutex>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "auth/models.hpp"

namespace auth {

// High-throughput permission matching engine.
//
// Optimizations:
//  * Permission strings are interned to 32-bit ids; roles compile to
//    bitsets, so resolving effective permissions is a few 64-bit ORs
//    instead of string set unions.
//  * Wildcards ("docs:*", "*:read", "*:*") are expanded against the
//    dictionary at compile time; patterns matching nothing yet stay as
//    a short fallback list checked only on bitset miss.
//  * Batch evaluation reuses one resolved set for thousands of
//    requests — O(1) per check, zero allocations.
class PermissionEngine {
public:
    struct Request {
        std::string resource;
        std::string action;
    };

    struct EffectivePermissions {
        std::vector<std::uint64_t> bits;  // exact permissions bitset
        // (resource, action) wildcard patterns, "*" = any
        std::vector<std::pair<std::string, std::string>> wildcards;
    };

    PermissionEngine() = default;

    void upsert_role(Role role);                 // thread-safe
    void remove_role(const std::string& role_id);

    [[nodiscard]] EffectivePermissions resolve(
        const std::vector<std::string>& role_ids) const;

    [[nodiscard]] bool allows(const EffectivePermissions& effective,
                              const std::string& resource,
                              const std::string& action) const;

    [[nodiscard]] std::vector<char> allows_batch(
        const EffectivePermissions& effective,
        const std::vector<Request>& requests) const;

    [[nodiscard]] bool allows(const std::vector<std::string>& role_ids,
                              const std::string& resource,
                              const std::string& action) const;

    [[nodiscard]] std::size_t dictionary_size() const;
    [[nodiscard]] std::size_t role_count() const;

private:
    struct CompiledRole {
        std::vector<std::uint32_t> exact_ids;
        std::vector<std::pair<std::string, std::string>> wildcards;
        std::vector<std::uint64_t> bits;
        std::uint64_t built_version = 0;
    };

    std::uint32_t intern(const std::string& permission) const;  // needs lock
    static void split(const std::string& permission,
                      std::string& resource, std::string& action);
    static bool wildcard_match(const std::pair<std::string, std::string>& pattern,
                               const std::string& resource,
                               const std::string& action) noexcept;

    mutable std::mutex mutex_;
    mutable std::unordered_map<std::string, std::uint32_t> dict_;
    mutable std::vector<std::string> names_;
    mutable std::unordered_map<std::string, CompiledRole> roles_;
    mutable std::uint64_t dict_version_ = 0;
};

} // namespace auth
