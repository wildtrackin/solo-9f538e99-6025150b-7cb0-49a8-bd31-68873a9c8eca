// http.hpp — tiny dependency-free HTTP/1.1 server (POSIX sockets) plus a
// one-shot health-check client.  One detached thread per connection; the
// bench workload is low concurrency and every request is self-contained.
#pragma once

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <atomic>
#include <cstring>
#include <functional>
#include <map>
#include <string>
#include <thread>
#include <vector>

namespace httpserv {

struct Request {
    std::string method;
    std::string target;
    std::string path;
    std::string body;
    std::map<std::string, std::string> headers;
};

struct Response {
    int status = 200;
    std::string content_type = "application/json; charset=utf-8";
    std::string body;
};

using Handler = std::function<Response(const Request&)>;

inline std::string status_text(int code) {
    switch (code) {
        case 200: return "OK";
        case 400: return "Bad Request";
        case 404: return "Not Found";
        case 405: return "Method Not Allowed";
        case 500: return "Internal Server Error";
        default: return "OK";
    }
}

inline bool send_all(int fd, const std::string& data) {
    size_t sent = 0;
    while (sent < data.size()) {
        ssize_t n = ::send(fd, data.data() + sent, data.size() - sent, MSG_NOSIGNAL);
        if (n <= 0) return false;
        sent += static_cast<size_t>(n);
    }
    return true;
}

inline void handle_connection(int fd, const Handler& handler) {
    // Read request headers.
    std::string raw;
    char buf[4096];
    size_t header_end = std::string::npos;
    while (header_end == std::string::npos) {
        ssize_t n = ::recv(fd, buf, sizeof(buf), 0);
        if (n <= 0) return;
        raw.append(buf, static_cast<size_t>(n));
        header_end = raw.find("\r\n\r\n");
        if (raw.size() > 1 << 20) return;  // 1 MiB header guard
    }
    std::string head = raw.substr(0, header_end);
    std::string body = raw.substr(header_end + 4);

    Request req;
    {
        size_t line_end = head.find("\r\n");
        std::string request_line = head.substr(0, line_end);
        // METHOD TARGET HTTP/1.x
        size_t sp1 = request_line.find(' ');
        size_t sp2 = request_line.find(' ', sp1 + 1);
        if (sp1 == std::string::npos || sp2 == std::string::npos) return;
        req.method = request_line.substr(0, sp1);
        req.target = request_line.substr(sp1 + 1, sp2 - sp1 - 1);
        size_t q = req.target.find('?');
        req.path = (q == std::string::npos) ? req.target : req.target.substr(0, q);
        size_t pos = line_end + 2;
        while (pos < head.size()) {
            size_t le = head.find("\r\n", pos);
            if (le == std::string::npos) le = head.size();
            std::string line = head.substr(pos, le - pos);
            size_t colon = line.find(':');
            if (colon != std::string::npos) {
                std::string k = line.substr(0, colon);
                std::string v = line.substr(colon + 1);
                while (!v.empty() && (v[0] == ' ' || v[0] == '\t')) v.erase(v.begin());
                for (char& c : k) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
                req.headers[k] = v;
            }
            pos = le + 2;
        }
    }
    long content_length = 0;
    auto it = req.headers.find("content-length");
    if (it != req.headers.end()) content_length = std::stol(it->second);
    while (static_cast<long>(body.size()) < content_length) {
        ssize_t n = ::recv(fd, buf, std::min<size_t>(sizeof(buf),
                                                    static_cast<size_t>(content_length - (long)body.size())), 0);
        if (n <= 0) break;
        body.append(buf, static_cast<size_t>(n));
    }
    req.body = std::move(body);

    Response resp;
    try {
        resp = handler(req);
    } catch (const std::exception& e) {
        resp.status = 500;
        resp.body = std::string("{\"ok\":false,\"error\":\"handler exception: ") + e.what() + "\"}";
    }
    std::string out;
    out += "HTTP/1.1 " + std::to_string(resp.status) + " " + status_text(resp.status) + "\r\n";
    out += "Content-Type: " + resp.content_type + "\r\n";
    out += "Content-Length: " + std::to_string(resp.body.size()) + "\r\n";
    out += "Connection: close\r\n";
    out += "Access-Control-Allow-Origin: *\r\n";
    out += "\r\n";
    out += resp.body;
    send_all(fd, out);
    ::shutdown(fd, SHUT_RDWR);
    ::close(fd);
}

inline int serve(const std::string& host, int port, const Handler& handler) {
    int srv = ::socket(AF_INET, SOCK_STREAM, 0);
    if (srv < 0) { perror("socket"); return 1; }
    int one = 1;
    setsockopt(srv, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    struct sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(static_cast<uint16_t>(port));
    if (inet_pton(AF_INET, host.c_str(), &addr.sin_addr) != 1) {
        // fall back to any
        addr.sin_addr.s_addr = htonl(INADDR_ANY);
    }
    if (::bind(srv, reinterpret_cast<struct sockaddr*>(&addr), sizeof(addr)) < 0) {
        perror("bind"); close(srv); return 1;
    }
    if (::listen(srv, 16) < 0) { perror("listen"); close(srv); return 1; }
    std::fprintf(stderr, "cap_probe_service listening on %s:%d\n", host.c_str(), port);
    while (true) {
        int fd = ::accept(srv, nullptr, nullptr);
        if (fd < 0) {
            if (errno == EINTR) continue;
            perror("accept");
            continue;
        }
        std::thread([fd, &handler]() {
            handle_connection(fd, handler);
        }).detach();
    }
    close(srv);
    return 0;
}

// Minimal GET client used by the container healthcheck and self-check.
inline bool http_get_ok(const std::string& host, int port, const std::string& path = "/healthz",
                        int timeout_seconds = 3) {
    int fd = ::socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return false;
    struct timeval tv{timeout_seconds, 0};
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    struct sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(static_cast<uint16_t>(port));
    if (inet_pton(AF_INET, host.c_str(), &addr.sin_addr) != 1)
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (::connect(fd, reinterpret_cast<struct sockaddr*>(&addr), sizeof(addr)) < 0) {
        close(fd); return false;
    }
    std::string req = "GET " + path + " HTTP/1.0\r\nHost: " + host + ":" +
                      std::to_string(port) + "\r\nConnection: close\r\n\r\n";
    if (!send_all(fd, req)) { close(fd); return false; }
    std::string resp;
    char buf[4096];
    while (true) {
        ssize_t n = ::recv(fd, buf, sizeof(buf), 0);
        if (n <= 0) break;
        resp.append(buf, static_cast<size_t>(n));
        if (resp.size() > 65536) break;
    }
    close(fd);
    return resp.size() >= 7 && resp.compare(0, 7, "HTTP/1.") == 0 &&
           resp.find(" 200 ") != std::string::npos;
}

}  // namespace httpserv
