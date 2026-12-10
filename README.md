# geo-event-engine — auth core

Ядро высоконагруженного распределённого сервиса аутентификации и синхронизации
учётных записей для интеграции со сложными ИС.

## Модули

| Модуль | Файлы | Назначение |
|---|---|---|
| Session cache | `include/auth/session_cache.hpp`, `src/session_cache.cpp` | 64-шардовый LRU-кэш сессий с TTL, FNV-1a шардинг, lazy + фоновый sweep, батчевый `get_many` |
| Permission engine | `include/auth/permission_engine.hpp`, `src/permission_engine.cpp` | интернирование прав в `uint32`, роли компилируются в bitset, wildcard-раскрытие при компиляции, ленивая перекомпиляция, `allows_batch` без аллокаций в проверке |
| Auth gateway | `include/auth/auth_gateway.hpp`, `src/auth_gateway.cpp` | token → session → решение, батчевая авторизация одним резолвом сессии, метрики |
| Sync client | `include/auth/sync_client.hpp`, `src/sync_client.cpp` | батчи по 500 записей, экспоненциальный backoff, 4xx (кроме 429) без повтора, circuit breaker с half-open пробой |
| PostgreSQL | `include/auth/postgres_repository.hpp`, `src/postgres_repository.cpp` | загрузка/upsert пользователей и ролей через libpq (параметризованные запросы) |
| REST transport | `src/curl_transport.cpp` | реализация `ITransport` на libcurl |
| gRPC | `proto/sync.proto` | `AccountSync`: push/pull пользователей и ролей |
| Демон | `src/main.cpp` | демо-цикл `authd` с graceful shutdown по SIGINT/SIGTERM |

## Сборка

```bash
cmake -B build -S . && cmake --build build -j
./build/auth_core_tests   # тесты
./build/authd             # демон
```

С интеграциями (PostgreSQL + libcurl + protobuf/gRPC):

```bash
cmake -B build -S . -DWITH_INTEGRATIONS=ON && cmake --build build -j
```

Без CMake:

```bash
g++ -std=c++17 -O2 -Iinclude -pthread \
    src/session_cache.cpp src/permission_engine.cpp \
    src/auth_gateway.cpp src/sync_client.cpp tests/test_core.cpp \
    -o build/auth_core_tests && ./build/auth_core_tests
```

## Схема БД

```sql
CREATE TABLE users (id TEXT PRIMARY KEY, login TEXT UNIQUE NOT NULL,
                    display_name TEXT, department TEXT, active BOOLEAN DEFAULT TRUE);
CREATE TABLE roles (id TEXT PRIMARY KEY, name TEXT NOT NULL);
CREATE TABLE user_roles (user_id TEXT REFERENCES users(id),
                         role_id TEXT REFERENCES roles(id),
                         PRIMARY KEY (user_id, role_id));
CREATE TABLE role_permissions (role_id TEXT REFERENCES roles(id),
                               permission TEXT NOT NULL,  -- "resource:action"
                               PRIMARY KEY (role_id, permission));
```
