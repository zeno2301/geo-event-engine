#pragma once

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <shared_mutex>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "geo/batch_barrier.hpp"
#include "geo/event.hpp"
#include "geo/spatial_index.hpp"

namespace geo {

// Subscription to a spatial query.
struct Subscription {
    std::uint64_t id = 0;
    Point   center{};
    double  radius_m = 0.0;
    EventType type = EventType::Unknown;  // Unknown = all types
    std::string label;
};

// A subscription that matched an event.
struct Match {
    std::uint64_t subscription_id;
    std::uint64_t event_id;
    std::string   label;
};

using MatchSink = std::function<void(const Match&)>;

struct EngineStats {
    std::uint64_t ingested = 0;
    std::uint64_t matched = 0;
    std::uint64_t batches = 0;
    double        avg_batch_size = 0.0;
    double        avg_batch_us = 0.0;
    std::size_t   pending = 0;
    std::size_t   index_size = 0;
    std::size_t   subscription_count = 0;
};

// Multi-threaded event aggregation and matching engine.
//
// Pipeline: ingest() -> bounded queue -> batch assembly -> parallel
// spatial matching -> match sink.
//
// Concurrency model:
//  * Ingestion is lock-protected on a bounded deque and signals a
//    condition_variable; producers never block on batch processing
//    (they block only when the queue is full, providing backpressure).
//  * N worker std::jthreads each own a stop_token, so shutdown is
//    cooperative: request_stop() wakes every worker through
//    condition_variable_any::wait with a stop-aware predicate, rather
//    than one thread polling a flag and the rest sleeping.
//  * Workers synchronize per batch on BatchBarrier to keep index
//    mutations and subscription snapshots consistent with the batch
//    they are draining.
class GeoEngine {
public:
    struct Config {
        std::size_t worker_count = 0;         // 0 = hardware_concurrency()
        std::size_t queue_capacity = 100'000; // backpressure threshold
        std::size_t max_batch_size = 1024;
        std::chrono::milliseconds max_batch_wait{5};
        double cell_degrees = 0.01;
    };

    // NOTE: a single `GeoEngine(Config = {})` would not compile: the
    // nested Config's default member initializers are not usable in a
    // default argument before the enclosing class is complete. Hence a
    // dedicated default constructor, defined out of line.
    GeoEngine();
    explicit GeoEngine(Config config, MatchSink sink = {});
    ~GeoEngine();

    GeoEngine(const GeoEngine&) = delete;
    GeoEngine& operator=(const GeoEngine&) = delete;

    void start();
    void stop();

    // Returns false if the queue is full and the caller should retry
    // (non-blocking mode) — see ingest_blocking for the blocking form.
    [[nodiscard]] bool try_ingest(const Event& e);
    void ingest_blocking(Event e);

    std::uint64_t subscribe(Subscription sub);
    bool unsubscribe(std::uint64_t subscription_id);

    // One-shot query against the current index + subscriptions, useful
    // for the REST layer and tests.
    [[nodiscard]] std::vector<std::uint64_t> query_radius(const Point& center,
                                                          double radius_m) const;

    [[nodiscard]] EngineStats stats() const;

private:
    void worker_loop(std::stop_token token);
    bool pop_batch(std::vector<Event>& out, std::stop_token token);
    void drain(std::vector<Event>& batch, std::vector<Match>& matches);
    void flush_matches(const std::vector<Match>& matches);

    Config config_;
    MatchSink sink_;
    std::size_t workers_;

    mutable std::mutex queue_mutex_;
    std::condition_variable_any queue_cv_;
    std::deque<Event> queue_;

    mutable std::shared_mutex subs_mutex_;
    std::vector<Subscription> subscriptions_;
    std::uint64_t next_subscription_id_ = 1;

    std::unique_ptr<SpatialIndex> index_;
    std::unique_ptr<BatchBarrier> barrier_;

    std::vector<std::jthread> threads_;
    std::atomic<bool> running_{false};

    std::atomic<std::uint64_t> ingested_{0};
    std::atomic<std::uint64_t> matched_{0};
    std::atomic<std::uint64_t> batches_{0};
    std::atomic<std::uint64_t> batch_events_{0};
    std::atomic<std::uint64_t> batch_micros_{0};
};

} // namespace geo
