#pragma once

#include <atomic>
#include <condition_variable>
#include <chrono>
#include <cstddef>
#include <list>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#include "auth/models.hpp"

namespace auth {

// Thread-safe sharded LRU cache for user sessions with per-entry TTL.
//
//  * Sharding (default 64 shards) keeps lock contention near O(1) under
//    high-concurrency gateway load.
//  * Expired entries are evicted lazily on access and periodically by a
//    background sweeper thread.
//  * get_many() serves batch authorization with one lock per shard.
class SessionCache {
public:
    struct Stats {
        std::uint64_t hits      = 0;
        std::uint64_t misses    = 0;
        std::uint64_t evictions = 0;
        std::uint64_t expired   = 0;
        std::size_t   size      = 0;
    };

    explicit SessionCache(std::size_t capacity = 100'000,
                          std::size_t shards = 64,
                          std::chrono::seconds sweep_interval = std::chrono::seconds{30});
    ~SessionCache();

    SessionCache(const SessionCache&) = delete;
    SessionCache& operator=(const SessionCache&) = delete;

    void put(Session session);  // insert/refresh; evicts LRU at capacity

    [[nodiscard]] std::optional<Session> get(const std::string& token);
    [[nodiscard]] std::vector<std::optional<Session>> get_many(
        const std::vector<std::string>& tokens);

    void erase(const std::string& token);
    void clear();

    [[nodiscard]] Stats stats() const;
    [[nodiscard]] std::size_t size() const;

private:
    struct Entry {
        Session session;
        std::list<std::string>::iterator lru_it;
    };

    struct Shard {
        mutable std::mutex mutex;
        std::unordered_map<std::string, Entry> map;
        std::list<std::string> lru;  // front = most recently used
    };

    [[nodiscard]] Shard& shard_for(const std::string& token) noexcept;
    [[nodiscard]] const Shard& shard_for(const std::string& token) const noexcept;
    void sweep_expired();

    std::size_t capacity_;
    std::vector<std::unique_ptr<Shard>> shards_;
    std::size_t shard_mask_;

    std::atomic<std::uint64_t> hits_{0};
    std::atomic<std::uint64_t> misses_{0};
    std::atomic<std::uint64_t> evictions_{0};
    std::atomic<std::uint64_t> expired_{0};

    // The sweeper blocks on a condition_variable rather than sleeping
    // for the whole interval: a sleeping thread cannot observe stop_,
    // which made the destructor block for up to sweep_interval at
    // shutdown. FIXED — see tests/test_core.cpp (regression test).
    std::thread sweeper_;
    mutable std::mutex sweep_mutex_;
    mutable std::condition_variable sweep_cv_;
    bool stop_ = false;
};

} // namespace auth
