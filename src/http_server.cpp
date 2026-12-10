#include "geo/http_server.hpp"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <charconv>
#include <condition_variable>
#include <cstring>
#include <sstream>

namespace geo {

namespace {

constexpr std::size_t kMaxRequestBytes = 1 << 20;  // 1 MiB cap
constexpr int kRecvTimeoutSec = 10;

std::string to_lower(std::string_view s) {
    std::string out(s);
    std::transform(out.begin(), out.end(), out.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return out;
}

std::string_view trim(std::string_view s) {
    while (!s.empty() && (s.front() == ' ' || s.front() == '\t')) s.remove_prefix(1);
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r'))
        s.remove_suffix(1);
    return s;
}

// Splits a route pattern into segments, e.g. "/a/:id/b" -> {a, :id, b}.
std::vector<std::string> split_path(std::string_view path) {
    std::vector<std::string> segs;
    std::size_t i = 0;
    while (i < path.size()) {
        while (i < path.size() && path[i] == '/') ++i;
        const std::size_t start = i;
        while (i < path.size() && path[i] != '/') ++i;
        if (i > start) segs.emplace_back(path.substr(start, i - start));
    }
    return segs;
}

} // namespace

HttpResponse HttpResponse::json(int status, std::string body) {
    HttpResponse r;
    r.status = status;
    r.content_type = "application/json";
    r.body = std::move(body);
    return r;
}

HttpResponse HttpResponse::text(int status, std::string body) {
    HttpResponse r;
    r.status = status;
    r.content_type = "text/plain; charset=utf-8";
    r.body = std::move(body);
    return r;
}

// --- helpers ---------------------------------------------------------------

std::string url_decode(std::string_view in) {
    std::string out;
    out.reserve(in.size());
    for (std::size_t i = 0; i < in.size(); ++i) {
        if (in[i] == '%' && i + 2 < in.size()) {
            unsigned int byte = 0;
            const auto hex = in.substr(i + 1, 2);
            const auto res = std::from_chars(hex.data(), hex.data() + hex.size(), byte, 16);
            if (res.ec == std::errc{}) {
                out.push_back(static_cast<char>(byte));
                i += 2;
                continue;
            }
        }
        out.push_back(in[i] == '+' ? ' ' : in[i]);
    }
    return out;
}

std::unordered_map<std::string, std::string> parse_query(std::string_view query) {
    std::unordered_map<std::string, std::string> out;
    std::size_t pos = 0;
    while (pos <= query.size()) {
        const std::size_t amp = query.find('&', pos);
        const std::string_view pair =
            query.substr(pos, amp == std::string_view::npos ? std::string_view::npos
                                                            : amp - pos);
        if (!pair.empty()) {
            const std::size_t eq = pair.find('=');
            if (eq == std::string_view::npos)
                out[url_decode(pair)] = "";
            else
                out[url_decode(pair.substr(0, eq))] = url_decode(pair.substr(eq + 1));
        }
        if (amp == std::string_view::npos) break;
        pos = amp + 1;
    }
    return out;
}

std::string json_escape(std::string_view in) {
    std::string out;
    out.reserve(in.size() + 8);
    for (const char c : in) {
        switch (c) {
            case '"':  out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n";  break;
            case '\r': out += "\\r";  break;
            case '\t': out += "\\t";  break;
            default:
                if (static_cast<unsigned char>(c) < 0x20) {
                    char buf[8];
                    std::snprintf(buf, sizeof buf, "\\u%04x",
                                  static_cast<unsigned>(c));
                    out += buf;
                } else {
                    out.push_back(c);
                }
        }
    }
    return out;
}

bool parse_double(std::string_view s, double& out) {
    // from_chars for double is not available in GCC 12's libstdc++;
    // strtod on a null-terminated copy is the portable fallback.
    const std::string tmp(s);
    if (tmp.empty()) return false;
    char* end = nullptr;
    errno = 0;
    const double v = std::strtod(tmp.c_str(), &end);
    if (errno != 0 || end != tmp.c_str() + tmp.size()) return false;
    out = v;
    return true;
}

bool parse_uint64(std::string_view s, std::uint64_t& out) {
    if (s.empty()) return false;
    std::uint64_t v = 0;
    const auto res = std::from_chars(s.data(), s.data() + s.size(), v);
    if (res.ec != std::errc{} || res.ptr != s.data() + s.size()) return false;
    out = v;
    return true;
}

// --- HttpServer ------------------------------------------------------------

HttpServer::HttpServer(std::string host, std::uint16_t port, std::size_t threads)
    : host_(std::move(host)), port_(port), thread_count_(threads == 0 ? 1 : threads) {}

HttpServer::~HttpServer() {
    stop();
}

void HttpServer::route(std::string_view method, std::string_view pattern,
                       HttpHandler handler) {
    std::lock_guard lock(routes_mutex_);
    routes_.push_back(Route{std::string(method), std::string(pattern), std::move(handler)});
}

bool HttpServer::start() {
    if (running_.load()) return true;

    listen_fd_ = ::socket(AF_INET, SOCK_STREAM, 0);
    if (listen_fd_ < 0) return false;

    int yes = 1;
    ::setsockopt(listen_fd_, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof yes);

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port_);
    if (::inet_pton(AF_INET, host_.c_str(), &addr.sin_addr) != 1) {
        // Fall back to INADDR_ANY so container/K8s setups that bind
        // 0.0.0.0 by name still work.
        addr.sin_addr.s_addr = INADDR_ANY;
    }

    if (::bind(listen_fd_, reinterpret_cast<sockaddr*>(&addr), sizeof addr) != 0) {
        ::close(listen_fd_);
        listen_fd_ = -1;
        return false;
    }
    if (::listen(listen_fd_, 128) != 0) {
        ::close(listen_fd_);
        listen_fd_ = -1;
        return false;
    }

    // Read back the effective port (useful when port_ == 0 in tests).
    sockaddr_in bound{};
    socklen_t len = sizeof bound;
    if (::getsockname(listen_fd_, reinterpret_cast<sockaddr*>(&bound), &len) == 0)
        bound_port_ = ntohs(bound.sin_port);

    running_.store(true);

    workers_.reserve(thread_count_);
    for (std::size_t i = 0; i < thread_count_; ++i) {
        workers_.emplace_back([this](std::stop_token token) {
            while (!token.stop_requested()) {
                int fd = -1;
                {
                    std::unique_lock lock(conn_mutex_);
                    conn_cv_.wait(lock, token, [this] { return !pending_fds_.empty(); });
                    if (token.stop_requested()) return;
                    if (pending_fds_.empty()) continue;
                    fd = pending_fds_.back();
                    pending_fds_.pop_back();
                }
                handle_connection(fd);
            }
        });
    }

    acceptor_ = std::thread([this] { accept_loop(std::stop_token{}); });
    return true;
}

void HttpServer::accept_loop(std::stop_token /*token*/) {
    while (running_.load()) {
        sockaddr_in peer{};
        socklen_t len = sizeof peer;
        const int fd = ::accept(listen_fd_, reinterpret_cast<sockaddr*>(&peer), &len);
        if (fd < 0) {
            if (errno == EINTR) continue;
            if (!running_.load()) break;
            continue;
        }
        {
            std::lock_guard lock(conn_mutex_);
            pending_fds_.push_back(fd);
        }
        conn_cv_.notify_one();
    }
}

void HttpServer::stop() {
    if (!running_.exchange(false)) return;

    if (listen_fd_ >= 0) {
        ::shutdown(listen_fd_, SHUT_RDWR);
        ::close(listen_fd_);
        listen_fd_ = -1;
    }
    if (acceptor_.joinable()) acceptor_.join();

    {
        std::lock_guard lock(conn_mutex_);
        for (int fd : pending_fds_) ::close(fd);
        pending_fds_.clear();
    }

    for (auto& w : workers_) w.request_stop();
    conn_cv_.notify_all();
    for (auto& w : workers_) {
        if (w.joinable()) w.join();
    }
    workers_.clear();
}

void HttpServer::handle_connection(int fd) {
    // Bounded receive: read until headers are complete, then until
    // Content-Length is satisfied. No chunked support by design.
    timeval tv{};
    tv.tv_sec = kRecvTimeoutSec;
    ::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    ::setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);

    std::string buffer;
    buffer.reserve(4096);
    char chunk[4096];

    std::size_t header_end = std::string::npos;
    std::size_t content_length = 0;
    while (true) {
        if (header_end == std::string::npos) {
            header_end = buffer.find("\r\n\r\n");
        }
        if (header_end != std::string::npos) {
            const std::size_t body_start = header_end + 4;
            if (buffer.size() - body_start >= content_length) break;
        }
        if (buffer.size() > kMaxRequestBytes) {
            const std::string body = R"({"error":"request too large"})";
            const std::string resp = "HTTP/1.1 413 Payload Too Large\r\nContent-Type: "
                                     "application/json\r\nContent-Length: " +
                                     std::to_string(body.size()) +
                                     "\r\nConnection: close\r\n\r\n" + body;
            ::send(fd, resp.data(), resp.size(), MSG_NOSIGNAL);
            ::close(fd);
            return;
        }
        const ssize_t n = ::recv(fd, chunk, sizeof chunk, 0);
        if (n <= 0) {
            ::close(fd);
            return;
        }
        buffer.append(chunk, static_cast<std::size_t>(n));

        if (header_end == std::string::npos) {
            header_end = buffer.find("\r\n\r\n");
            if (header_end != std::string::npos) {
                // Parse headers now to learn Content-Length.
                const std::string_view head(buffer.data(), header_end);
                std::size_t line_start = head.find("\r\n");
                line_start = line_start == std::string_view::npos ? head.size()
                                                                 : line_start + 2;
                while (line_start < head.size()) {
                    const std::size_t eol = head.find("\r\n", line_start);
                    const std::string_view line =
                        head.substr(line_start, eol == std::string_view::npos
                                                   ? std::string_view::npos
                                                   : eol - line_start);
                    const std::size_t colon = line.find(':');
                    if (colon != std::string_view::npos &&
                        to_lower(trim(line.substr(0, colon))) == "content-length") {
                        std::uint64_t v = 0;
                        if (parse_uint64(trim(line.substr(colon + 1)), v)) content_length = v;
                    }
                    if (eol == std::string_view::npos) break;
                    line_start = eol + 2;
                }
            }
        }
    }

    HttpRequest req;
    const std::string_view head(buffer.data(), header_end);
    std::size_t pos = head.find("\r\n");
    const std::string_view request_line = head.substr(0, pos);
    {
        const std::size_t sp1 = request_line.find(' ');
        const std::size_t sp2 = request_line.rfind(' ');
        if (sp1 == std::string_view::npos || sp2 == std::string_view::npos || sp1 == sp2) {
            ::close(fd);
            return;
        }
        req.method = std::string(request_line.substr(0, sp1));
        const std::string_view target = request_line.substr(sp1 + 1, sp2 - sp1 - 1);
        const std::size_t q = target.find('?');
        req.path = std::string(url_decode(target.substr(0, q)));
        if (q != std::string_view::npos) {
            req.query = std::string(target.substr(q + 1));
            req.params = parse_query(req.query);
        }
    }
    // Header lines
    pos = pos == std::string_view::npos ? head.size() : pos + 2;
    while (pos < head.size()) {
        const std::size_t eol = head.find("\r\n", pos);
        const std::string_view line =
            head.substr(pos, eol == std::string_view::npos ? std::string_view::npos
                                                           : eol - pos);
        const std::size_t colon = line.find(':');
        if (colon != std::string_view::npos)
            req.headers[to_lower(trim(line.substr(0, colon)))] =
                std::string(trim(line.substr(colon + 1)));
        if (eol == std::string_view::npos) break;
        pos = eol + 2;
    }
    req.body = buffer.substr(header_end + 4, content_length);

    HttpResponse resp = dispatch(req);

    std::ostringstream out;
    out << "HTTP/1.1 " << resp.status << ' ' << (resp.status == 200 ? "OK"
        : resp.status == 201 ? "Created"
        : resp.status == 204 ? "No Content"
        : resp.status == 400 ? "Bad Request"
        : resp.status == 404 ? "Not Found"
        : resp.status == 405 ? "Method Not Allowed"
        : resp.status == 413 ? "Payload Too Large"
        : resp.status == 503 ? "Service Unavailable"
        : "Error") << "\r\n";
    out << "Content-Type: " << resp.content_type << "\r\n";
    out << "Content-Length: " << resp.body.size() << "\r\n";
    out << "Connection: close\r\n\r\n";
    out << resp.body;

    const std::string payload = out.str();
    std::size_t sent = 0;
    while (sent < payload.size()) {
        const ssize_t n = ::send(fd, payload.data() + sent, payload.size() - sent,
                                 MSG_NOSIGNAL);
        if (n <= 0) break;
        sent += static_cast<std::size_t>(n);
    }
    ::close(fd);
}

HttpResponse HttpServer::dispatch(const HttpRequest& req) {
    std::vector<Route> snapshot;
    {
        std::lock_guard lock(routes_mutex_);
        snapshot = routes_;
    }

    const std::vector<std::string> req_segs = split_path(req.path);
    bool path_matched = false;

    for (const Route& r : snapshot) {
        const std::vector<std::string> pat_segs = split_path(r.pattern);
        if (pat_segs.size() != req_segs.size()) continue;

        std::unordered_map<std::string, std::string> captures;
        bool ok = true;
        for (std::size_t i = 0; i < pat_segs.size(); ++i) {
            if (!pat_segs[i].empty() && pat_segs[i][0] == ':') {
                captures[pat_segs[i].substr(1)] = req_segs[i];
            } else if (pat_segs[i] != req_segs[i]) {
                ok = false;
                break;
            }
        }
        if (!ok) continue;

        // The path exists; note it *before* the method check so the
        // fall-through can distinguish 404 (no such path) from
        // 405 (path exists, wrong verb).
        path_matched = true;
        if (r.method != req.method) continue;

        HttpRequest enriched = req;
        for (auto& [k, v] : captures) enriched.params[k] = v;
        try {
            return r.handler(enriched);
        } catch (const std::exception& ex) {
            return HttpResponse::json(500, std::string("{\"error\":\"") +
                                              json_escape(ex.what()) + "\"}");
        }
    }

    if (path_matched)
        return HttpResponse::json(405, R"({"error":"method not allowed"})");
    return HttpResponse::json(404, R"({"error":"not found"})");
}

// --- healthcheck probe ------------------------------------------------------

bool http_health_probe(const std::string& host, std::uint16_t port, int timeout_ms) {
    const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return false;

    timeval tv{};
    tv.tv_sec = timeout_ms / 1000;
    tv.tv_usec = (timeout_ms % 1000) * 1000;
    ::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    ::setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    if (::inet_pton(AF_INET, host.c_str(), &addr.sin_addr) != 1) {
        ::close(fd);
        return false;
    }
    if (::connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof addr) != 0) {
        ::close(fd);
        return false;
    }

    const std::string req = "GET /healthz HTTP/1.1\r\nHost: " + host +
                            "\r\nConnection: close\r\n\r\n";
    if (::send(fd, req.data(), req.size(), MSG_NOSIGNAL) < 0) {
        ::close(fd);
        return false;
    }

    char buf[512];
    const ssize_t n = ::recv(fd, buf, sizeof buf - 1, 0);
    ::close(fd);
    if (n <= 0) return false;
    buf[n] = '\0';
    const std::string_view response(buf, static_cast<std::size_t>(n));
    return response.rfind("HTTP/1.1 200", 0) == 0;
}

} // namespace geo
