#include "auth/session_cache.hpp"

#include <algorithm>
#include <utility>

namespace auth {

namespace {
// FNV-1a — fast, allocation-free, good enough distribution for sharding.
std::uint64_t hash_token(const std::string& token) noexcept {
    std::uint64_t h = 1469598103934665603ULL;
    for (unsigned char c : token) {
        h ^= c;
        h *= 1099511628211ULL;
    }
    return h;
}
} // namespace

SessionCache::SessionCache(std::size_t capacity, std::size_t shards,
                           std::chrono::seconds sweep_interval)
    : capacity_(capacity == 0 ? 1 : capacity) {
    std::size_t n = 1;
    while (n < shards) n <<= 1;  // power of two -> cheap masking
    shard_mask_ = n - 1;
    shards_.reserve(n);
    for (std::size_t i = 0; i < n; ++i) shards_.push_back(std::make_unique<Shard>());

    sweeper_ = std::thread([this, sweep_interval] {
        std::unique_lock lock(sweep_mutex_);
        while (!sweep_cv_.wait_for(lock, sweep_interval, [this] { return stop_; })) {
            lock.unlock();
            sweep_expired();       // does its own per-shard locking
            lock.lock();
        }
    });
}

SessionCache::~SessionCache() {
    {
        std::lock_guard lock(sweep_mutex_);
        stop_ = true;
    }
    sweep_cv_.notify_all();
    if (sweeper_.joinable()) sweeper_.join();
}

SessionCache::Shard& SessionCache::shard_for(const std::string& token) noexcept {
    return *shards_[hash_token(token) & shard_mask_];
}

const SessionCache::Shard& SessionCache::shard_for(const std::string& token) const noexcept {
    return *shards_[hash_token(token) & shard_mask_];
}

void SessionCache::put(Session session) {
    Shard& shard = shard_for(session.token);
    std::lock_guard<std::mutex> lock(shard.mutex);

    auto it = shard.map.find(session.token);
    if (it != shard.map.end()) {
        it->second.session = std::move(session);
        shard.lru.splice(shard.lru.begin(), shard.lru, it->second.lru_it);
        return;
    }

    // Per-shard quota approximates the global capacity in O(1) amortized.
    const std::size_t per_shard = capacity_ / shards_.size() + 1;
    while (shard.map.size() >= per_shard && !shard.lru.empty()) {
        const std::string victim = shard.lru.back();
        shard.lru.pop_back();
        shard.map.erase(victim);
        evictions_.fetch_add(1, std::memory_order_relaxed);
    }

    const std::string key = session.token;
    shard.lru.push_front(key);
    Entry entry{std::move(session), shard.lru.begin()};
    shard.map.emplace(key, std::move(entry));
}

std::optional<Session> SessionCache::get(const std::string& token) {
    Shard& shard = shard_for(token);
    std::lock_guard<std::mutex> lock(shard.mutex);

    auto it = shard.map.find(token);
    if (it == shard.map.end()) {
        misses_.fetch_add(1, std::memory_order_relaxed);
        return std::nullopt;
    }
    if (it->second.session.expired()) {
        shard.lru.erase(it->second.lru_it);
        shard.map.erase(it);
        expired_.fetch_add(1, std::memory_order_relaxed);
        misses_.fetch_add(1, std::memory_order_relaxed);
        return std::nullopt;
    }
    shard.lru.splice(shard.lru.begin(), shard.lru, it->second.lru_it);
    hits_.fetch_add(1, std::memory_order_relaxed);
    return it->second.session;
}

std::vector<std::optional<Session>> SessionCache::get_many(
    const std::vector<std::string>& tokens) {
    std::vector<std::optional<Session>> out(tokens.size());

    // Group positions by shard -> one lock acquisition per shard.
    std::unordered_map<std::size_t, std::vector<std::size_t>> by_shard;
    by_shard.reserve(tokens.size() * 2);
    for (std::size_t i = 0; i < tokens.size(); ++i)
        by_shard[hash_token(tokens[i]) & shard_mask_].push_back(i);

    for (auto& [shard_idx, positions] : by_shard) {
        Shard& shard = *shards_[shard_idx];
        std::lock_guard<std::mutex> lock(shard.mutex);
        for (std::size_t pos : positions) {
            const std::string& token = tokens[pos];
            auto it = shard.map.find(token);
            if (it == shard.map.end()) {
                misses_.fetch_add(1, std::memory_order_relaxed);
                continue;
            }
            if (it->second.session.expired()) {
                shard.lru.erase(it->second.lru_it);
                shard.map.erase(it);
                expired_.fetch_add(1, std::memory_order_relaxed);
                misses_.fetch_add(1, std::memory_order_relaxed);
                continue;
            }
            shard.lru.splice(shard.lru.begin(), shard.lru, it->second.lru_it);
            out[pos] = it->second.session;
            hits_.fetch_add(1, std::memory_order_relaxed);
        }
    }
    return out;
}

void SessionCache::erase(const std::string& token) {
    Shard& shard = shard_for(token);
    std::lock_guard<std::mutex> lock(shard.mutex);
    auto it = shard.map.find(token);
    if (it != shard.map.end()) {
        shard.lru.erase(it->second.lru_it);
        shard.map.erase(it);
    }
}

void SessionCache::clear() {
    for (auto& shard_ptr : shards_) {
        std::lock_guard<std::mutex> lock(shard_ptr->mutex);
        shard_ptr->map.clear();
        shard_ptr->lru.clear();
    }
}

void SessionCache::sweep_expired() {
    for (auto& shard_ptr : shards_) {
        Shard& shard = *shard_ptr;
        std::lock_guard<std::mutex> lock(shard.mutex);
        for (auto it = shard.map.begin(); it != shard.map.end();) {
            if (it->second.session.expired()) {
                shard.lru.erase(it->second.lru_it);
                it = shard.map.erase(it);
                expired_.fetch_add(1, std::memory_order_relaxed);
            } else {
                ++it;
            }
        }
    }
}

SessionCache::Stats SessionCache::stats() const {
    Stats s;
    s.hits      = hits_.load(std::memory_order_relaxed);
    s.misses    = misses_.load(std::memory_order_relaxed);
    s.evictions = evictions_.load(std::memory_order_relaxed);
    s.expired   = expired_.load(std::memory_order_relaxed);
    s.size      = size();
    return s;
}

std::size_t SessionCache::size() const {
    std::size_t total = 0;
    for (const auto& shard_ptr : shards_) {
        std::lock_guard<std::mutex> lock(shard_ptr->mutex);
        total += shard_ptr->map.size();
    }
    return total;
}

} // namespace auth
