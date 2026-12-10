#include "auth/permission_engine.hpp"

namespace auth {

void PermissionEngine::split(const std::string& permission,
                             std::string& resource, std::string& action) {
    const std::size_t pos = permission.find(':');
    if (pos == std::string::npos) {  // bare "docs" means "docs:*"
        resource = permission;
        action = "*";
        return;
    }
    resource = permission.substr(0, pos);
    action = permission.substr(pos + 1);
}

bool PermissionEngine::wildcard_match(
    const std::pair<std::string, std::string>& pattern,
    const std::string& resource, const std::string& action) noexcept {
    return (pattern.first == "*" || pattern.first == resource) &&
           (pattern.second == "*" || pattern.second == action);
}

std::uint32_t PermissionEngine::intern(const std::string& permission) const {
    auto it = dict_.find(permission);
    if (it != dict_.end()) return it->second;
    const auto id = static_cast<std::uint32_t>(names_.size());
    dict_.emplace(permission, id);
    names_.push_back(permission);
    ++dict_version_;
    return id;
}

void PermissionEngine::upsert_role(Role role) {
    std::lock_guard<std::mutex> lock(mutex_);
    CompiledRole compiled;
    for (const std::string& perm : role.permissions) {
        std::string resource, action;
        split(perm, resource, action);
        if (resource == "*" || action == "*") {
            compiled.wildcards.emplace_back(std::move(resource), std::move(action));
        } else {
            compiled.exact_ids.push_back(intern(perm));
        }
    }
    roles_[role.id] = std::move(compiled);
}

void PermissionEngine::remove_role(const std::string& role_id) {
    std::lock_guard<std::mutex> lock(mutex_);
    roles_.erase(role_id);
}

PermissionEngine::EffectivePermissions PermissionEngine::resolve(
    const std::vector<std::string>& role_ids) const {
    std::lock_guard<std::mutex> lock(mutex_);
    EffectivePermissions out;
    const std::size_t words = (names_.size() + 63) / 64;
    out.bits.assign(words, 0);

    for (const std::string& rid : role_ids) {
        auto it = roles_.find(rid);
        if (it == roles_.end()) continue;
        CompiledRole& role = it->second;

        // Lazy recompile when the dictionary grew since the last build.
        if (role.built_version != dict_version_) {
            role.bits.assign(words, 0);
            for (std::uint32_t id : role.exact_ids)
                role.bits[id / 64] |= (1ULL << (id % 64));
            // Expand wildcards against the current dictionary.
            for (const auto& [res, act] : role.wildcards) {
                for (std::size_t i = 0; i < names_.size(); ++i) {
                    std::string r, a;
                    split(names_[i], r, a);
                    if ((res == "*" || res == r) && (act == "*" || act == a))
                        role.bits[i / 64] |= (1ULL << (i % 64));
                }
            }
            role.built_version = dict_version_;
        }

        for (std::size_t w = 0; w < words && w < role.bits.size(); ++w)
            out.bits[w] |= role.bits[w];

        // Keep patterns as fallback for not-yet-interned permissions.
        out.wildcards.insert(out.wildcards.end(),
                             role.wildcards.begin(), role.wildcards.end());
    }
    return out;
}

bool PermissionEngine::allows(const EffectivePermissions& effective,
                              const std::string& resource,
                              const std::string& action) const {
    std::lock_guard<std::mutex> lock(mutex_);
    const std::string key = resource + ":" + action;
    auto it = dict_.find(key);
    if (it != dict_.end()) {
        const std::uint32_t id = it->second;
        const std::size_t word = id / 64;
        if (word < effective.bits.size() &&
            ((effective.bits[word] >> (id % 64)) & 1ULL) != 0)
            return true;
    }
    for (const auto& pattern : effective.wildcards)
        if (wildcard_match(pattern, resource, action)) return true;
    return false;
}

std::vector<char> PermissionEngine::allows_batch(
    const EffectivePermissions& effective,
    const std::vector<Request>& requests) const {
    std::vector<char> out;
    out.reserve(requests.size());
    std::lock_guard<std::mutex> lock(mutex_);
    for (const Request& req : requests) {
        bool ok = false;
        const std::string key = req.resource + ":" + req.action;
        auto it = dict_.find(key);
        if (it != dict_.end()) {
            const std::uint32_t id = it->second;
            const std::size_t word = id / 64;
            ok = word < effective.bits.size() &&
                 ((effective.bits[word] >> (id % 64)) & 1ULL) != 0;
        }
        if (!ok) {
            for (const auto& pattern : effective.wildcards) {
                if (wildcard_match(pattern, req.resource, req.action)) {
                    ok = true;
                    break;
                }
            }
        }
        out.push_back(ok ? 1 : 0);
    }
    return out;
}

bool PermissionEngine::allows(const std::vector<std::string>& role_ids,
                              const std::string& resource,
                              const std::string& action) const {
    return allows(resolve(role_ids), resource, action);
}

std::size_t PermissionEngine::dictionary_size() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return names_.size();
}

std::size_t PermissionEngine::role_count() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return roles_.size();
}

} // namespace auth
