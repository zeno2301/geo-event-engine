#include "geo/api.hpp"

#include <cstdio>
#include <string>

namespace geo {

namespace {

// Tiny purpose-built parser for the documented event payload. A real
// deployment would use a JSON library; keeping this dependency-free is
// a deliberate constraint of this project.
bool parse_event(std::string_view body, Event& out) {
    auto field = [&](std::string_view name) -> std::string {
        const std::string key = std::string("\"") + std::string(name) + "\":";
        std::size_t pos = body.find(key);
        if (pos == std::string_view::npos) return {};
        pos += key.size();
        while (pos < body.size() && (body[pos] == ' ' || body[pos] == '"')) ++pos;
        std::size_t end = pos;
        while (end < body.size() && body[end] != ',' && body[end] != '}' &&
               body[end] != '"') ++end;
        return std::string(body.substr(pos, end - pos));
    };

    const std::string lat = field("lat");
    const std::string lon = field("lon");
    if (lat.empty() || lon.empty()) return false;

    double latv = 0, lonv = 0;
    if (!parse_double(lat, latv) || !parse_double(lon, lonv)) return false;

    out.location = Point{latv, lonv};
    if (!out.location.valid()) return false;

    const std::string type = field("type");
    if (!type.empty()) out.type = event_type_from(type);

    const std::string sev = field("severity");
    if (!sev.empty()) (void)parse_double(sev, out.severity);

    const std::string ts = field("timestamp_ms");
    if (!ts.empty()) {
        std::uint64_t v = 0;
        if (parse_uint64(ts, v)) out.timestamp_ms = static_cast<std::int64_t>(v);
    }
    const std::string src = field("source");
    if (!src.empty()) out.source = src;

    const std::string id = field("id");
    if (!id.empty()) {
        std::uint64_t v = 0;
        if (parse_uint64(id, v)) out.id = v;
    }
    return true;
}

} // namespace

void register_api_routes(HttpServer& server, GeoEngine& engine) {
    server.route("GET", "/healthz", [](const HttpRequest&) {
        return HttpResponse::json(200, R"({"status":"ok"})");
    });

    server.route("GET", "/api/v1/stats", [&engine](const HttpRequest&) {
        const EngineStats s = engine.stats();
        char buf[512];
        std::snprintf(buf, sizeof buf,
                      R"({"ingested":%llu,"matched":%llu,"batches":%llu,)"
                      R"("avg_batch_size":%.1f,"avg_batch_us":%.1f,)"
                      R"("pending":%zu,"index_size":%zu,"subscriptions":%zu})",
                      static_cast<unsigned long long>(s.ingested),
                      static_cast<unsigned long long>(s.matched),
                      static_cast<unsigned long long>(s.batches),
                      s.avg_batch_size, s.avg_batch_us, s.pending, s.index_size,
                      s.subscription_count);
        return HttpResponse::json(200, buf);
    });

    server.route("POST", "/api/v1/events", [&engine](const HttpRequest& req) {
        Event e;
        if (!parse_event(req.body, e))
            return HttpResponse::json(400, R"({"error":"invalid event payload"})");
        if (e.id == 0) {
            // Derive an id when the client does not supply one.
            static std::atomic<std::uint64_t> counter{1};
            e.id = counter.fetch_add(1, std::memory_order_relaxed);
        }
        if (!engine.try_ingest(e))
            return HttpResponse::json(503, R"({"error":"ingest queue full"})");
        return HttpResponse::json(
            202, std::string(R"({"accepted":true,"id":)") + std::to_string(e.id) + "}");
    });

    server.route("GET", "/api/v1/query", [&engine](const HttpRequest& req) {
        auto it_lat = req.params.find("lat");
        auto it_lon = req.params.find("lon");
        auto it_r = req.params.find("radius_m");
        if (it_lat == req.params.end() || it_lon == req.params.end() ||
            it_r == req.params.end())
            return HttpResponse::json(
                400, R"({"error":"lat, lon and radius_m are required"})");

        Point center{};
        double radius = 0;
        if (!parse_double(it_lat->second, center.lat) ||
            !parse_double(it_lon->second, center.lon) ||
            !parse_double(it_r->second, radius) || radius <= 0 || !center.valid())
            return HttpResponse::json(400, R"({"error":"malformed query parameters"})");

        const auto ids = engine.query_radius(center, radius);
        std::string body = R"({"count":)" + std::to_string(ids.size()) + R"(,"ids":[)";
        for (std::size_t i = 0; i < ids.size(); ++i) {
            if (i) body += ',';
            body += std::to_string(ids[i]);
        }
        body += "]}";
        return HttpResponse::json(200, std::move(body));
    });

    server.route("POST", "/api/v1/subscriptions", [&engine](const HttpRequest& req) {
        auto field = [&req](std::string_view name) -> std::string {
            auto it = req.params.find(std::string(name));
            if (it != req.params.end()) return it->second;
            const std::string key = std::string("\"") + std::string(name) + "\":";
            const std::size_t pos = req.body.find(key);
            if (pos == std::string::npos) return {};
            std::size_t start = pos + key.size();
            while (start < req.body.size() && (req.body[start] == ' ' || req.body[start] == '"'))
                ++start;
            std::size_t end = start;
            while (end < req.body.size() && req.body[end] != ',' && req.body[end] != '}' &&
                   req.body[end] != '"')
                ++end;
            return req.body.substr(start, end - start);
        };

        Subscription sub;
        double lat = 0, lon = 0, radius = 0;
        if (!parse_double(field("lat"), lat) || !parse_double(field("lon"), lon) ||
            !parse_double(field("radius_m"), radius) || radius <= 0)
            return HttpResponse::json(
                400, R"({"error":"lat, lon and radius_m are required"})");

        sub.center = Point{lat, lon};
        if (!sub.center.valid())
            return HttpResponse::json(400, R"({"error":"invalid coordinates"})");
        sub.radius_m = radius;
        sub.type = event_type_from(field("type"));
        sub.label = field("label");

        const std::uint64_t id = engine.subscribe(std::move(sub));
        return HttpResponse::json(
            201, std::string(R"({"id":)") + std::to_string(id) + "}");
    });

    server.route("DELETE", "/api/v1/subscriptions/:id", [&engine](const HttpRequest& req) {
        auto it = req.params.find("id");
        std::uint64_t id = 0;
        if (it == req.params.end() || !parse_uint64(it->second, id))
            return HttpResponse::json(400, R"({"error":"invalid subscription id"})");
        if (!engine.unsubscribe(id))
            return HttpResponse::json(404, R"({"error":"subscription not found"})");
        return HttpResponse::json(200, R"({"deleted":true})");
    });
}

} // namespace geo
