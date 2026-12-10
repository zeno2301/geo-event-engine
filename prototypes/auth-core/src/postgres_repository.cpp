#include "auth/postgres_repository.hpp"

#include <libpq-fe.h>
#include <utility>

namespace auth {

struct PostgresRepository::Impl {
    PGconn* conn = nullptr;
    explicit Impl(const std::string& conninfo) : conn(PQconnectdb(conninfo.c_str())) {
        if (PQstatus(conn) != CONNECTION_OK) {
            PQfinish(conn);
            conn = nullptr;
        }
    }
    ~Impl() { if (conn) PQfinish(conn); }
};

PostgresRepository::PostgresRepository(const std::string& connection_string)
    : impl_(std::make_unique<Impl>(connection_string)) {}

PostgresRepository::~PostgresRepository() = default;

// Parse a Postgres array literal "{r1,r2}" into a vector.
static std::vector<std::string> parse_array(const char* literal) {
    std::vector<std::string> out;
    std::string cur;
    for (const char* p = literal; *p; ++p) {
        if (*p == ',' || *p == '}') {
            if (!cur.empty()) { out.push_back(cur); cur.clear(); }
        } else if (*p != '{') {
            cur += *p;
        }
    }
    return out;
}

std::vector<UserRecord> PostgresRepository::load_users() const {
    std::vector<UserRecord> out;
    if (!impl_->conn) return out;
    PGresult* res = PQexec(impl_->conn,
        "SELECT u.id, u.login, u.display_name, u.department, u.active, "
        "COALESCE(array_agg(ur.role_id) FILTER (WHERE ur.role_id IS NOT NULL), '{}') "
        "FROM users u LEFT JOIN user_roles ur ON ur.user_id = u.id "
        "GROUP BY u.id ORDER BY u.login");
    if (PQresultStatus(res) != PGRES_TUPLES_OK) { PQclear(res); return out; }
    const int rows = PQntuples(res);
    out.reserve(rows);
    for (int i = 0; i < rows; ++i) {
        UserRecord rec;
        rec.user.id = PQgetvalue(res, i, 0);
        rec.user.login = PQgetvalue(res, i, 1);
        rec.user.display_name = PQgetvalue(res, i, 2);
        rec.user.department = PQgetvalue(res, i, 3);
        rec.user.active = PQgetvalue(res, i, 4)[0] == 't';
        rec.role_ids = parse_array(PQgetvalue(res, i, 5));
        out.push_back(std::move(rec));
    }
    PQclear(res);
    return out;
}

std::vector<Role> PostgresRepository::load_roles() const {
    std::vector<Role> out;
    if (!impl_->conn) return out;
    PGresult* res = PQexec(impl_->conn,
        "SELECT r.id, r.name, "
        "COALESCE(array_agg(rp.permission) FILTER (WHERE rp.permission IS NOT NULL), '{}') "
        "FROM roles r LEFT JOIN role_permissions rp ON rp.role_id = r.id "
        "GROUP BY r.id ORDER BY r.name");
    if (PQresultStatus(res) != PGRES_TUPLES_OK) { PQclear(res); return out; }
    const int rows = PQntuples(res);
    out.reserve(rows);
    for (int i = 0; i < rows; ++i) {
        Role role;
        role.id = PQgetvalue(res, i, 0);
        role.name = PQgetvalue(res, i, 1);
        role.permissions = parse_array(PQgetvalue(res, i, 2));
        out.push_back(std::move(role));
    }
    PQclear(res);
    return out;
}

bool PostgresRepository::upsert_user(const UserRecord& record) {
    if (!impl_->conn) return false;
    const char* params[5] = {record.user.id.c_str(), record.user.login.c_str(),
                             record.user.display_name.c_str(), record.user.department.c_str(),
                             record.user.active ? "true" : "false"};
    PGresult* res = PQexecParams(impl_->conn,
        "INSERT INTO users(id, login, display_name, department, active) "
        "VALUES ($1,$2,$3,$4,$5) "
        "ON CONFLICT (id) DO UPDATE SET login=EXCLUDED.login, "
        "display_name=EXCLUDED.display_name, department=EXCLUDED.department, "
        "active=EXCLUDED.active",
        5, nullptr, params, nullptr, nullptr, 0);
    const bool ok = PQresultStatus(res) == PGRES_COMMAND_OK;
    PQclear(res);
    return ok;
}

bool PostgresRepository::upsert_role(const Role& role) {
    if (!impl_->conn) return false;
    const char* params[2] = {role.id.c_str(), role.name.c_str()};
    PGresult* res = PQexecParams(impl_->conn,
        "INSERT INTO roles(id, name) VALUES ($1,$2) "
        "ON CONFLICT (id) DO UPDATE SET name=EXCLUDED.name",
        2, nullptr, params, nullptr, nullptr, 0);
    const bool ok = PQresultStatus(res) == PGRES_COMMAND_OK;
    PQclear(res);
    return ok;
}

} // namespace auth
