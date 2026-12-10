# Changelog

## 0.1.0 — geo-spatial event engine

The repository previously described a geo-spatial engine while containing an
unrelated auth prototype. This release makes the description true.

### Added

- **`SpatialIndex`** — cell grid with `cos(lat)`-scaled longitude steps,
  contiguous `(id, lat, lon)` tuples per cell, O(1) swap-erase removal,
  `shared_mutex` reads, and a snapshot query path that scans outside the lock.
- **`GeoEngine`** — bounded ingest queue with backpressure, batch assembly,
  `std::jthread` worker pool with `stop_token`-based cooperative shutdown,
  subscription registry, and per-batch statistics.
- **`BatchBarrier`** — cyclic barrier with a bounded wait, written against
  `<condition_variable>` because `std::barrier` is unavailable on older
  libstdc++ and has no timeout.
- **REST facade** — dependency-free HTTP/1.1 server (POSIX sockets, thread pool,
  `:param` routing, correct `404` vs `405` distinction) exposing events,
  queries, subscriptions, stats and `/healthz`.
- **Infrastructure** — multi-stage `Dockerfile` (non-root runtime, built-in
  healthcheck), `docker-compose.yml`, and GitHub Actions CI with a GCC/Clang
  matrix, `-Werror`, and an ASan+UBSan job plus a container smoke test.
- **Tests** — 961 assertions, no external framework.

### Fixed

- **Engine deadlock on shutdown.** A worker that found an empty queue skipped
  the end-of-batch barrier rendezvous, so the other workers waited forever and
  `stop()` hung. The multi-worker soak test reproduced it (5000 events, 4
  workers: `ingested=5000` then `stop()` never returned). The barrier is now
  bounded and records the cycle outcome, so a skipped cycle loses alignment
  instead of deadlocking. Also fixed a related bug where every waiter woke on
  the same generation bump and reported success for a cycle that a timeout had
  actually broken.
- **`SessionCache` destructor blocking for up to the sweep interval**
  (auth-core prototype). The sweeper thread used `sleep_for(interval)` and could
  not observe the stop flag, so shutdown blocked for nearly the full interval —
  measured at 4900 ms with a 5 s interval. Replaced with
  `condition_variable::wait_for` on a predicate. Measured after the fix: 100 ms.
  A regression test asserts the destructor returns in under 1 s.
- **HTTP status correctness** — an unsupported method on an existing path
  returned `404` instead of `405`, because the router discarded the path match
  before checking the verb.

### Changed

- The auth prototype moved to `prototypes/auth-core/` (history preserved via
  `git mv`) and is now opt-in (`-DGEO_BUILD_AUTH_CORE=ON`) so it no longer shares
  the default build.

### Known limitations

In-memory state only, no TLS/keep-alive, purpose-built JSON scanning, and
O(events × subscriptions) fan-out. Documented in the README rather than left
implicit.
