# geo-event-engine

High-throughput multi-threaded engine for real-time geo-spatial event
aggregation and matching. C++20, `std::jthread`, REST API, Docker.

Ingested events are indexed spatially and matched against standing
subscriptions (centre + radius + optional type filter) as they stream in.

## Quick start

```bash
# Local build (C++20 compiler + CMake >= 3.16)
cmake -B build -S . -DCMAKE_BUILD_TYPE=Release -DGEO_WERROR=ON
cmake --build build -j
ctest --test-dir build --output-on-failure
./build/geod
```

```bash
# Container
docker compose up --build
curl localhost:8080/healthz
```

The server binds `0.0.0.0` so it is reachable from outside the
container; the port and pool sizes come from the environment.

| Variable | Default | Meaning |
|---|---|---|
| `GEOD_HOST` | `0.0.0.0` | bind address |
| `GEOD_PORT` | `8080` | listen port |
| `GEOD_WORKERS` | `hardware_concurrency()` | matching worker threads |
| `GEOD_HTTP_THREADS` | `4` | HTTP connection threads |
| `GEOD_BATCH_SIZE` | `1024` | max events per batch |

## REST API

| Method | Path | Description |
|---|---|---|
| `GET` | `/healthz` | liveness |
| `GET` | `/api/v1/stats` | engine counters (ingested, matched, batch averages, index size) |
| `POST` | `/api/v1/events` | ingest one event |
| `GET` | `/api/v1/query?lat=&lon=&radius_m=` | radius query over the index |
| `POST` | `/api/v1/subscriptions` | create a subscription |
| `DELETE` | `/api/v1/subscriptions/:id` | remove a subscription |

```bash
curl -X POST localhost:8080/api/v1/subscriptions \
  -d '{"lat":56.8389,"lon":60.6057,"radius_m":3000,"type":"traffic","label":"ekb-center"}'

curl -X POST localhost:8080/api/v1/events \
  -d '{"id":101,"type":"traffic","lat":56.8390,"lon":60.6060,"severity":0.8,"source":"feed-a"}'

curl "localhost:8080/api/v1/query?lat=56.8389&lon=60.6057&radius_m=3000"
```

## Architecture

```
ingest() -> bounded queue -> batch assembly -> N workers -> spatial match -> sink
                  ^                              |
                  |                              +-> SpatialIndex (cell grid)
                  +-- backpressure when full         subscription snapshot
```

| Component | Files | Responsibility |
|---|---|---|
| `SpatialIndex` | `include/geo/spatial_index.hpp`, `src/spatial_index.cpp` | cell grid with cos(lat)-scaled longitude, contiguous `(id, lat, lon)` tuples, O(1) swap-erase removal, shared-lock reads |
| `GeoEngine` | `include/geo/geo_engine.hpp`, `src/geo_engine.cpp` | bounded queue, batch assembly, `std::jthread` worker pool, cooperative shutdown via `stop_token` |
| `BatchBarrier` | `include/geo/batch_barrier.hpp` | cyclic barrier with a **bounded** wait (see "Concurrency notes") |
| `HttpServer` | `include/geo/http_server.hpp`, `src/http_server.cpp` | dependency-free HTTP/1.1 on POSIX sockets, route params, thread pool |
| `api` | `include/geo/api.hpp`, `src/api.cpp` | REST facade |
| `geometry` | `include/geo/geometry.hpp`, `src/geometry.cpp` | haversine distance, radius bounding boxes |

### Performance notes

* **Tuple storage, not pointers.** Each cell holds `IndexedEvent{id, float lat, float lon}`
  contiguously, so a query scan walks sequential memory with no per-candidate
  indirection.
* **Cheap rejection before trig.** A squared planar comparison filters most
  candidates before the haversine call.
* **Empty cells cost nothing.** Only occupied cells are allocated in the hash map.
* **Snapshot queries.** Subscriptions are copied once per batch under a shared
  lock; matching then runs unlocked, so a new subscriber never stalls ingestion.
* **Batch counters use relaxed atomics** — they are statistics, not
  synchronization points.

## Concurrency notes

These are the parts a reviewer should scrutinize; each one is covered by a test.

**Bounded barrier, not a blocking one.** A worker that finds an empty queue
skips the end-of-batch rendezvous. With a *blocking* barrier the other workers
waited forever — `stop()` hung, and the multi-worker soak test caught it. The
barrier now takes a timeout and records the cycle outcome, so a skipped cycle
degrades alignment instead of deadlocking the pool. Tests:
`test_barrier_bounded_no_deadlock`, `test_engine_multi_worker`.

**Cooperative shutdown.** Workers are `std::jthread` with their own
`stop_token`; `request_stop()` plus a stop-aware `condition_variable_any::wait_for`
wakes every worker. `test_engine_stop_is_prompt` asserts `stop()` returns in well
under one batch interval (a 500 ms `sleep_for`-based sweep would fail it).

**Queue backpressure.** `try_ingest` returns `false` when full and the REST layer
answers `503`; `ingest_blocking` waits instead. Producers cannot silently drop events.

## Testing

```bash
ctest --test-dir build --output-on-failure
```

`geo_tests` runs 961 assertions with no external framework: geometry edge cases
(poles, antimeridian, self-distance), index churn under dense-cell swap-erase,
multi-worker soak (5000 events, 4 workers), barrier timeout semantics, HTTP
helper parsing, and shutdown promptness.

CI (`.github/workflows/ci.yml`) builds with GCC 13 and Clang 17 under `-Werror`,
runs the suite, then repeats it under **ASan + UBSan**, and builds and
smoke-tests the Docker image.

## Scope and limitations

Stated deliberately rather than hidden:

* State is **in-memory**; there is no persistence or replication layer yet.
* The HTTP server has **no TLS**, no keep-alive pipelining, and no chunked
  uploads. It is a REST facade, not an edge proxy.
* JSON parsing is a small purpose-built scanner for the documented payloads,
  not a general parser.
* The subscription fan-out is O(events × subscriptions) per batch. Fine for
  thousands of subscriptions; a production fan-out would partition
  subscriptions into the same cells as the index.
* Match delivery is a callback; no Kafka/WebSocket sink is wired up.

## `prototypes/auth-core`

`prototypes/auth-core/` is an earlier, unrelated prototype (a distributed auth
and account-sync service: sharded session cache, permission bitsets, sync client,
PostgreSQL repository, gRPC schema). It is built only on request:

```bash
cmake -B build -S . -DGEO_BUILD_AUTH_CORE=ON && cmake --build build -j
```

It shares the repo only as a portfolio artifact. One real concurrency bug in it
was found during review and fixed — see `CHANGELOG.md`.

## Layout

```
include/geo/     public headers
src/             engine, index, HTTP server, REST facade, daemon
tests/           test_geo.cpp (framework-free)
prototypes/      unrelated earlier prototype (opt-in build)
Dockerfile       multi-stage build, non-root runtime
docker-compose.yml
.github/workflows/ci.yml
```
