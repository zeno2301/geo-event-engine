#pragma once

#include <memory>

#include "geo/geo_engine.hpp"
#include "geo/http_server.hpp"

namespace geo {

// Wires the REST facade onto the engine. Routes (all JSON):
//
//   POST   /api/v1/events                 ingest one event
//   GET    /api/v1/query?lat=&lon=&radius_m=
//   POST   /api/v1/subscriptions          create a subscription
//   DELETE /api/v1/subscriptions/:id      remove a subscription
//   GET    /api/v1/stats                  engine counters
//   GET    /healthz                       liveness
//
// Returns the configured server; the caller owns both objects. The
// engine must outlive the server.
void register_api_routes(HttpServer& server, GeoEngine& engine);

} // namespace geo
