// Self-contained test runner: no external test framework, so CI needs
// nothing beyond a C++20 compiler.
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <random>
#include <string>
#include <thread>
#include <vector>

#include "geo/batch_barrier.hpp"
#include "geo/geo_engine.hpp"
#include "geo/geometry.hpp"
#include "geo/http_server.hpp"
#include "geo/spatial_index.hpp"

namespace {

int g_failures = 0;
int g_checks = 0;

#define CHECK(cond)                                                            \
    do {                                                                       \
        ++g_checks;                                                            \
        if (!(cond)) {                                                         \
            std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);        \
            ++g_failures;                                                      \
        }                                                                      \
    } while (0)

#define CHECK_NEAR(a, b, tol)                                                  \
    do {                                                                       \
        ++g_checks;                                                            \
        const double va = (a), vb = (b);                                       \
        if (std::fabs(va - vb) > (tol)) {                                      \
            std::printf("FAIL %s:%d: %s=%.6f vs %s=%.6f (tol %.6f)\n",         \
                        __FILE__, __LINE__, #a, va, #b, vb, (double)(tol));    \
            ++g_failures;                                                      \
        }                                                                      \
    } while (0)

void test_geometry() {
    const geo::Point ekb{56.8389, 60.6057};
    const geo::Point moscow{55.7558, 37.6173};

    // Yekaterinburg -> Moscow is ~1424 km great-circle.
    CHECK_NEAR(geo::distance_m(ekb, moscow) / 1000.0, 1424.0, 25.0);

    // Zero distance to self.
    CHECK_NEAR(geo::distance_m(ekb, ekb), 0.0, 1e-6);

    // Symmetry.
    CHECK_NEAR(geo::distance_m(ekb, moscow), geo::distance_m(moscow, ekb), 1e-6);

    // A point ~1 km north is inside a 2 km radius.
    geo::Point north{ekb.lat + 0.009, ekb.lon};  // ~1 km
    CHECK(geo::within_radius(ekb, 2000.0, north));
    CHECK(!geo::within_radius(ekb, 500.0, north));

    // Bounding box must contain the circle's extremes.
    const geo::BBox box = geo::bbox_for_radius(ekb, 5000.0);
    CHECK(box.contains(ekb));
    CHECK(box.min_lat < ekb.lat && box.max_lat > ekb.lat);

    // Pole: longitude span must be the whole globe, not NaN/inf.
    const geo::Point pole{90.0, 0.0};
    const geo::BBox pole_box = geo::bbox_for_radius(pole, 10'000.0);
    CHECK(pole_box.min_lon <= -179.0 && pole_box.max_lon >= 179.0);

    // Invalid input rejected.
    CHECK(!(geo::Point{91.0, 0.0}.valid()));
    CHECK(!(geo::Point{0.0, 181.0}.valid()));
}

void test_spatial_index_basic() {
    geo::SpatialIndex index(0.01);
    const geo::Point center{56.8389, 60.6057};

    for (std::uint64_t i = 1; i <= 100; ++i) {
        geo::Event e;
        e.id = i;
        e.location = geo::Point{center.lat + 0.0001 * static_cast<double>(i),
                                center.lon + 0.0001 * static_cast<double>(i)};
        index.insert(e);
    }
    CHECK(index.size() == 100);

    const auto near = index.query_radius(center, 500.0);
    CHECK(!near.empty());
    CHECK(near.size() < 100);  // radius must actually filter

    // Everything within a huge radius.
    const auto all = index.query_radius(center, 100'000.0);
    CHECK(all.size() == 100);

    // Removal keeps size and query consistent.
    index.remove(1);
    CHECK(index.size() == 99);
    const auto after = index.query_radius(center, 100'000.0);
    CHECK(after.size() == 99);
    for (auto id : after) CHECK(id != 1);

    // Removing a missing id is a no-op, not a crash.
    index.remove(999'999);
    CHECK(index.size() == 99);

    // Duplicate insert is rejected and counted.
    geo::Event dup;
    dup.id = 2;
    dup.location = center;
    index.insert(dup);
    CHECK(index.size() == 99);
    CHECK(index.rejected_duplicates() == 1);

    index.clear();
    CHECK(index.size() == 0);
    CHECK(index.cell_count() == 0);
}

// The index must not lose or duplicate entries under swap-erase churn.
void test_spatial_index_churn() {
    geo::SpatialIndex index(0.05);
    const geo::Point center{56.8389, 60.6057};

    // Dense cluster so many ids share cells and swap-erase moves them.
    for (std::uint64_t i = 1; i <= 500; ++i) {
        geo::Event e;
        e.id = i;
        e.location = geo::Point{center.lat + 0.00001 * static_cast<double>(i % 7),
                                center.lon + 0.00001 * static_cast<double>(i % 11)};
        index.insert(e);
    }
    CHECK(index.size() == 500);

    // Remove every odd id, then verify the surviving set is exact.
    for (std::uint64_t i = 1; i <= 500; i += 2) index.remove(i);
    CHECK(index.size() == 250);

    const auto remaining = index.query_radius(center, 10'000.0);
    CHECK(remaining.size() == 250);
    std::vector<bool> seen(501, false);
    for (auto id : remaining) {
        CHECK(id >= 1 && id <= 500);
        CHECK(!seen[id]);
        seen[id] = true;
        CHECK(id % 2 == 0);
    }
}

void test_engine_single_thread() {
    std::atomic<std::uint64_t> match_count{0};
    geo::GeoEngine::Config cfg;
    cfg.worker_count = 1;
    cfg.max_batch_size = 64;
    cfg.max_batch_wait = std::chrono::milliseconds{2};

    geo::GeoEngine engine(cfg, [&match_count](const geo::Match&) {
        match_count.fetch_add(1);
    });

    geo::Subscription sub;
    sub.center = geo::Point{56.8389, 60.6057};
    sub.radius_m = 2000.0;
    sub.label = "center";
    const auto sub_id = engine.subscribe(sub);
    CHECK(sub_id == 1);

    engine.start();
    for (int i = 1; i <= 50; ++i) {
        geo::Event e;
        e.id = static_cast<std::uint64_t>(i);
        e.type = geo::EventType::Traffic;
        e.location = geo::Point{56.8389 + 0.001 * (i % 5), 60.6057 + 0.001 * (i % 3)};
        CHECK(engine.try_ingest(e));
    }

    // Drain: wait for matches with a bounded timeout rather than a fixed
    // sleep, so the test is fast when correct and still fails on hang.
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds{5};
    while (match_count.load() < 50 && std::chrono::steady_clock::now() < deadline)
        std::this_thread::sleep_for(std::chrono::milliseconds{2});

    engine.stop();
    CHECK(match_count.load() == 50);

    const geo::EngineStats s = engine.stats();
    CHECK(s.ingested == 50);
    CHECK(s.index_size == 50);
    CHECK(s.batches > 0);
}

void test_engine_type_filter() {
    std::atomic<std::uint64_t> weather_matches{0};
    geo::GeoEngine::Config cfg;
    cfg.worker_count = 1;
    cfg.max_batch_wait = std::chrono::milliseconds{1};

    geo::GeoEngine engine(cfg, [&weather_matches](const geo::Match&) {
        weather_matches.fetch_add(1);
    });

    geo::Subscription sub;
    sub.center = geo::Point{56.8389, 60.6057};
    sub.radius_m = 5000.0;
    sub.type = geo::EventType::Weather;  // only weather
    engine.subscribe(sub);

    engine.start();
    for (int i = 1; i <= 10; ++i) {
        geo::Event e;
        e.id = static_cast<std::uint64_t>(i);
        e.type = (i % 2 == 0) ? geo::EventType::Weather : geo::EventType::Traffic;
        e.location = geo::Point{56.8390, 60.6060};
        CHECK(engine.try_ingest(e));
    }

    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds{5};
    while (weather_matches.load() < 5 && std::chrono::steady_clock::now() < deadline)
        std::this_thread::sleep_for(std::chrono::milliseconds{2});

    engine.stop();
    CHECK(weather_matches.load() == 5);
}

// Multi-worker soak: every event must be indexed exactly once and the
// barrier must not deadlock.
void test_engine_multi_worker() {
    geo::GeoEngine::Config cfg;
    cfg.worker_count = 4;
    cfg.max_batch_size = 128;
    cfg.queue_capacity = 200'000;
    cfg.max_batch_wait = std::chrono::milliseconds{1};

    std::atomic<std::uint64_t> matches{0};
    geo::GeoEngine engine(cfg, [&matches](const geo::Match&) {
        matches.fetch_add(1, std::memory_order_relaxed);
    });

    geo::Subscription sub;
    sub.center = geo::Point{56.8389, 60.6057};
    sub.radius_m = 200'000.0;  // wide: catches everything
    engine.subscribe(sub);

    engine.start();
    constexpr int kEvents = 5000;
    for (int i = 1; i <= kEvents; ++i) {
        geo::Event e;
        e.id = static_cast<std::uint64_t>(i);
        e.location = geo::Point{56.80 + 0.0001 * (i % 100), 60.60 + 0.0001 * (i % 100)};
        while (!engine.try_ingest(e)) std::this_thread::yield();
    }

    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds{20};
    while (engine.stats().ingested < kEvents && std::chrono::steady_clock::now() < deadline)
        std::this_thread::sleep_for(std::chrono::milliseconds{5});

    engine.stop();
    CHECK(engine.stats().ingested == kEvents);
    CHECK(engine.stats().index_size == kEvents);
    CHECK(matches.load() == kEvents);
}

void test_barrier() {
    geo::BatchBarrier barrier(4);
    std::atomic<int> reached{0};
    std::vector<std::thread> threads;
    for (int i = 0; i < 4; ++i) {
        threads.emplace_back([&] {
            reached.fetch_add(1);
            barrier.arrive_and_wait();   // nobody proceeds until all 4 arrive
            CHECK(reached.load() == 4);
        });
    }
    for (auto& t : threads) t.join();
}

// Regression: a worker that finds an empty queue skips the barrier
// rendezvous. With a blocking barrier the remaining workers waited
// forever and stop() hung. The bounded barrier must break the cycle.
void test_barrier_bounded_no_deadlock() {
    geo::BatchBarrier barrier(4);
    // Only 2 of 4 parties arrive, with a short timeout.
    const auto t0 = std::chrono::steady_clock::now();
    std::atomic<int> completed{0};
    std::vector<std::thread> threads;
    for (int i = 0; i < 2; ++i) {
        threads.emplace_back([&] {
            if (barrier.arrive_and_wait_for(std::chrono::milliseconds{50}))
                completed.fetch_add(1);
        });
    }
    for (auto& t : threads) t.join();
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - t0).count();

    // Must return promptly (~50 ms), not hang, and report timeout.
    CHECK(ms < 2000);
    CHECK(completed.load() == 0);

    // And the barrier stays usable afterwards (cycle was reset).
    std::atomic<int> agreed{0};
    std::vector<std::thread> again;
    for (int i = 0; i < 4; ++i) {
        again.emplace_back([&] {
            barrier.arrive_and_wait_for(std::chrono::milliseconds{500});
            agreed.fetch_add(1);
        });
    }
    for (auto& t : again) t.join();
    CHECK(agreed.load() == 4);
}

void test_http_helpers() {
    CHECK(geo::url_decode("a%20b+c") == "a b c");
    const auto q = geo::parse_query("lat=1.5&lon=2.5&label=x%20y");
    CHECK(q.at("lat") == "1.5");
    CHECK(q.at("lon") == "2.5");
    CHECK(q.at("label") == "x y");

    CHECK(geo::json_escape("a\"b\\c\nd") == "a\\\"b\\\\c\\nd");

    double d = 0;
    CHECK(geo::parse_double("1.25", d) && std::fabs(d - 1.25) < 1e-12);
    CHECK(!geo::parse_double("1.2.3", d));
    CHECK(!geo::parse_double("", d));

    std::uint64_t u = 0;
    CHECK(geo::parse_uint64("42", u) && u == 42);
    CHECK(!geo::parse_uint64("4x", u));
}

// A hard shutdown requirement: stopping must not block on a worker that
// is mid-batch, and restarting must work.
void test_engine_stop_is_prompt() {
    geo::GeoEngine::Config cfg;
    cfg.worker_count = 2;
    cfg.max_batch_wait = std::chrono::milliseconds{500};
    geo::GeoEngine engine(cfg, [](const geo::Match&) {});
    engine.start();
    std::this_thread::sleep_for(std::chrono::milliseconds{50});

    const auto t0 = std::chrono::steady_clock::now();
    engine.stop();
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - t0).count();
    // Must be well under the 500 ms batch wait.
    CHECK(ms < 400);

    engine.start();  // restartable
    CHECK(engine.try_ingest(geo::Event{}));
    engine.stop();
}

} // namespace

int main() {
    std::printf("geo core tests\n");

    test_geometry();
    test_spatial_index_basic();
    test_spatial_index_churn();
    test_engine_single_thread();
    test_engine_type_filter();
    test_engine_multi_worker();
    test_barrier();
    test_barrier_bounded_no_deadlock();
    test_http_helpers();
    test_engine_stop_is_prompt();

    std::printf("%d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
