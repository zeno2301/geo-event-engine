#include "geo/geo_engine.hpp"

#include <algorithm>
#include <cmath>

namespace geo {

namespace {
using Clock = std::chrono::steady_clock;
} // namespace

GeoEngine::GeoEngine() : GeoEngine(Config{}, MatchSink{}) {}

GeoEngine::GeoEngine(Config config, MatchSink sink)
    : config_(config), sink_(std::move(sink)) {
    if (config_.worker_count == 0) {
        const unsigned hw = std::thread::hardware_concurrency();
        config_.worker_count = hw == 0 ? 1 : hw;
    }
    if (config_.max_batch_size == 0) config_.max_batch_size = 1;
    workers_ = config_.worker_count;

    index_ = std::make_unique<SpatialIndex>(config_.cell_degrees);
    barrier_ = std::make_unique<BatchBarrier>(workers_);
}

GeoEngine::~GeoEngine() {
    stop();
}

void GeoEngine::start() {
    if (running_.exchange(true)) return;
    threads_.reserve(workers_);
    for (std::size_t i = 0; i < workers_; ++i) {
        threads_.emplace_back([this](std::stop_token token) {
            worker_loop(token);
        });
    }
}

void GeoEngine::stop() {
    if (!running_.exchange(false)) return;

    // Cooperative shutdown: each std::jthread owns a stop_token, and
    // every worker waits on it, so request_stop() reaches all of them
    // without a shared "please exit" flag that could be missed.
    for (auto& t : threads_) t.request_stop();
    queue_cv_.notify_all();
    for (auto& t : threads_) {
        if (t.joinable()) t.join();
    }
    threads_.clear();
}

bool GeoEngine::try_ingest(const Event& e) {
    {
        std::lock_guard lock(queue_mutex_);
        if (queue_.size() >= config_.queue_capacity) return false;
        queue_.push_back(e);
    }
    queue_cv_.notify_one();
    return true;
}

void GeoEngine::ingest_blocking(Event e) {
    std::unique_lock lock(queue_mutex_);
    queue_cv_.wait(lock, [this] {
        return queue_.size() < config_.queue_capacity;
    });
    queue_.push_back(std::move(e));
    lock.unlock();
    queue_cv_.notify_one();
}

bool GeoEngine::pop_batch(std::vector<Event>& out, std::stop_token token) {
    std::unique_lock lock(queue_mutex_);

    // Wait for either the first event, a stop request, or timeout.
    const bool signalled = queue_cv_.wait_for(lock, token,
        config_.max_batch_wait,
        [this] { return !queue_.empty(); });
    if (token.stop_requested()) return false;
    if (!signalled || queue_.empty()) return false;

    const std::size_t take = std::min(config_.max_batch_size, queue_.size());
    out.reserve(take);
    for (std::size_t i = 0; i < take; ++i) {
        out.push_back(std::move(queue_.front()));
        queue_.pop_front();
    }
    return true;
}

void GeoEngine::drain(std::vector<Event>& batch, std::vector<Match>& matches) {
    // Snapshot subscriptions once per batch under a shared lock, then
    // match without holding it — the read path never blocks a new
    // subscriber for the duration of a batch.
    std::vector<Subscription> subs;
    {
        std::shared_lock lock(subs_mutex_);
        subs = subscriptions_;
    }

    for (const Event& e : batch) {
        index_->insert(e);

        for (const Subscription& s : subs) {
            if (s.type != EventType::Unknown && s.type != e.type) continue;
            if (!within_radius(s.center, s.radius_m, e.location)) continue;
            matches.push_back(Match{s.id, e.id, s.label});
        }
    }
}

void GeoEngine::flush_matches(const std::vector<Match>& matches) {
    if (!sink_) return;
    for (const Match& m : matches) sink_(m);
}

void GeoEngine::worker_loop(std::stop_token token) {
    std::vector<Event> batch;
    std::vector<Match> matches;

    while (!token.stop_requested()) {
        batch.clear();
        matches.clear();

        if (!pop_batch(batch, token)) {
            // A timeout with an empty queue is normal; only exit when
            // stop was actually requested.
            if (token.stop_requested()) break;
            continue;
        }

        const auto started = Clock::now();
        drain(batch, matches);
        const auto elapsed_us =
            std::chrono::duration_cast<std::chrono::microseconds>(
                Clock::now() - started).count();

        ingested_.fetch_add(batch.size(), std::memory_order_relaxed);
        matched_.fetch_add(matches.size(), std::memory_order_relaxed);
        batches_.fetch_add(1, std::memory_order_relaxed);
        batch_events_.fetch_add(batch.size(), std::memory_order_relaxed);
        batch_micros_.fetch_add(static_cast<std::uint64_t>(elapsed_us),
                                std::memory_order_relaxed);

        flush_matches(matches);

        // Alignment point between workers. Uses the *bounded* barrier:
        // a worker that found nothing to do takes the early `continue`
        // above and never arrives, so a blocking wait here would strand
        // the others. The timeout converts a missed cycle into a lost
        // alignment instead of a deadlock.
        if (workers_ > 1)
            (void)barrier_->arrive_and_wait_for(config_.max_batch_wait * 4);
    }
}

std::uint64_t GeoEngine::subscribe(Subscription sub) {
    std::unique_lock lock(subs_mutex_);
    sub.id = next_subscription_id_++;
    subscriptions_.push_back(std::move(sub));
    return subscriptions_.back().id;
}

bool GeoEngine::unsubscribe(std::uint64_t subscription_id) {
    std::unique_lock lock(subs_mutex_);
    const auto it = std::find_if(subscriptions_.begin(), subscriptions_.end(),
        [subscription_id](const Subscription& s) { return s.id == subscription_id; });
    if (it == subscriptions_.end()) return false;
    subscriptions_.erase(it);
    return true;
}

std::vector<std::uint64_t> GeoEngine::query_radius(const Point& center,
                                                   double radius_m) const {
    return index_->query_radius_snapshot(center, radius_m);
}

EngineStats GeoEngine::stats() const {
    EngineStats s;
    s.ingested = ingested_.load(std::memory_order_relaxed);
    s.matched = matched_.load(std::memory_order_relaxed);
    s.batches = batches_.load(std::memory_order_relaxed);
    s.index_size = index_->size();

    const auto batch_count = batches_.load(std::memory_order_relaxed);
    if (batch_count > 0) {
        s.avg_batch_size = static_cast<double>(
            batch_events_.load(std::memory_order_relaxed)) /
            static_cast<double>(batch_count);
        s.avg_batch_us = static_cast<double>(
            batch_micros_.load(std::memory_order_relaxed)) /
            static_cast<double>(batch_count);
    }
    {
        std::lock_guard lock(queue_mutex_);
        s.pending = queue_.size();
    }
    {
        std::shared_lock lock(subs_mutex_);
        s.subscription_count = subscriptions_.size();
    }
    return s;
}

} // namespace geo
