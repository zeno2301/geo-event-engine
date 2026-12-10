#pragma once

#include <memory>
#include <string>
#include <vector>

#include "auth/models.hpp"

namespace auth {

// PostgreSQL-backed directory store (libpq). Prepared statements are
// cached per connection; a small pool hands connections to workers.
// Schema: users(id, login, display_name, department, active),
//         user_roles(user_id, role_id),
//         roles(id, name), role_permissions(role_id, permission).
class PostgresRepository {
public:
    explicit PostgresRepository(const std::string& connection_string);
    ~PostgresRepository();

    PostgresRepository(const PostgresRepository&) = delete;
    PostgresRepository& operator=(const PostgresRepository&) = delete;

    [[nodiscard]] std::vector<UserRecord> load_users() const;
    [[nodiscard]] std::vector<Role> load_roles() const;
    [[nodiscard]] bool upsert_user(const UserRecord& record);
    [[nodiscard]] bool upsert_role(const Role& role);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace auth
