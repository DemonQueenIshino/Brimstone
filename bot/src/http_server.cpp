#include "http_server.hpp"
#include "discord_api.hpp"
#include "json_utils.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <thread>

namespace brimstone::bot {

namespace {

std::string to_lower_str(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return s;
}

std::string trim_str(const std::string& s) {
    size_t start = 0;
    while (start < s.size() && std::isspace(static_cast<unsigned char>(s[start]))) {
        ++start;
    }
    size_t end = s.size();
    while (end > start && std::isspace(static_cast<unsigned char>(s[end - 1]))) {
        --end;
    }
    return s.substr(start, end - start);
}

std::string read_file_bytes(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in.is_open()) {
        return {};
    }
    std::ostringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

void send_all(SOCKET sock, const std::string& data) {
    size_t sent = 0;
    while (sent < data.size()) {
        int n = send(sock, data.data() + sent, static_cast<int>(data.size() - sent), 0);
        if (n <= 0) {
            break;
        }
        sent += static_cast<size_t>(n);
    }
}

void send_response(
    SOCKET sock,
    int status,
    const std::string& reason,
    const std::string& content_type,
    const std::string& body) {
    std::ostringstream res;
    res << "HTTP/1.1 " << status << " " << reason << "\r\n"
        << "Content-Type: " << content_type << "\r\n"
        << "Content-Length: " << body.size() << "\r\n"
        << "Connection: close\r\n"
        << "Cache-Control: no-store\r\n"
        << "\r\n" << body;
    send_all(sock, res.str());
}

} // namespace

HttpServer::HttpServer(WebConfig config, SettingsStore& settings)
    : config_(std::move(config)), settings_(settings) {}

HttpServer::~HttpServer() {
    stop();
}

bool HttpServer::start_listening() {
    WSADATA wsa{};
    int wsa_err = WSAStartup(MAKEWORD(2, 2), &wsa);
    if (wsa_err != 0) {
        last_error_ = "WSAStartup failed (error " + std::to_string(wsa_err) + ").";
        std::cerr << last_error_ << "\n";
        return false;
    }
    wsa_initialized_ = true;

    SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s == INVALID_SOCKET) {
        last_error_ = "socket() failed (error " + std::to_string(WSAGetLastError()) + ").";
        WSACleanup();
        wsa_initialized_ = false;
        return false;
    }

    int opt = 1;
    setsockopt(s, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&opt), sizeof(opt));

    auto try_bind = [&](uint16_t port) -> bool {
        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        addr.sin_port = htons(port);
        return bind(s, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != SOCKET_ERROR;
    };

    bool bound = try_bind(config_.port);
    int last_bind_err = bound ? 0 : WSAGetLastError();

    if (!bound) {
        for (uint16_t p = 8081; p <= 8099; ++p) {
            if (try_bind(p)) {
                config_.port = p;
                bound = true;
                break;
            }
        }
    }

    if (!bound && try_bind(0)) {
        sockaddr_in bound_addr{};
        int addr_len = sizeof(bound_addr);
        if (getsockname(s, reinterpret_cast<sockaddr*>(&bound_addr), &addr_len) == 0) {
            config_.port = ntohs(bound_addr.sin_port);
            bound = true;
        }
    }

    if (!bound) {
        last_error_ = "Failed to bind HTTP port (error " + std::to_string(last_bind_err) + ").";
        std::cerr << last_error_ << "\n";
        closesocket(s);
        WSACleanup();
        wsa_initialized_ = false;
        return false;
    }

    if (listen(s, SOMAXCONN) == SOCKET_ERROR) {
        last_error_ = "listen() failed (error " + std::to_string(WSAGetLastError()) + ").";
        closesocket(s);
        WSACleanup();
        wsa_initialized_ = false;
        return false;
    }

    listen_sock_ = static_cast<uintptr_t>(s);
    std::cout << "Brimstone Web Frontend listening on http://localhost:" << config_.port << "\n";
    return true;
}

void HttpServer::run() {
    SOCKET s = static_cast<SOCKET>(listen_sock_);
    if (s == INVALID_SOCKET) {
        return;
    }

    while (!stop_requested_.load()) {
        SOCKET client = accept(s, nullptr, nullptr);
        if (client == INVALID_SOCKET) {
            if (stop_requested_.load()) {
                break;
            }
            continue;
        }
        std::thread(&HttpServer::handle_client, this, static_cast<uintptr_t>(client)).detach();
    }

    if (listen_sock_ != static_cast<uintptr_t>(-1)) {
        closesocket(static_cast<SOCKET>(listen_sock_));
        listen_sock_ = static_cast<uintptr_t>(-1);
    }
    if (wsa_initialized_) {
        WSACleanup();
        wsa_initialized_ = false;
    }
}

void HttpServer::stop() {
    stop_requested_.store(true);
    if (listen_sock_ != static_cast<uintptr_t>(-1)) {
        closesocket(static_cast<SOCKET>(listen_sock_));
        listen_sock_ = static_cast<uintptr_t>(-1);
    }
}

void HttpServer::handle_client(uintptr_t client_sock_val) {
    SOCKET sock = static_cast<SOCKET>(client_sock_val);

    std::string raw;
    char buf[4096];
    size_t header_end = std::string::npos;
    size_t content_length = 0;

    while (true) {
        int n = recv(sock, buf, sizeof(buf), 0);
        if (n <= 0) {
            break;
        }
        raw.append(buf, static_cast<size_t>(n));
        if (header_end == std::string::npos) {
            header_end = raw.find("\r\n\r\n");
            if (header_end != std::string::npos) {
                std::string headers_lower = to_lower_str(raw.substr(0, header_end));
                size_t cl_pos = headers_lower.find("content-length:");
                if (cl_pos != std::string::npos) {
                    size_t line_end = headers_lower.find("\r\n", cl_pos);
                    std::string cl_val = trim_str(headers_lower.substr(cl_pos + 15, line_end - (cl_pos + 15)));
                    try {
                        content_length = static_cast<size_t>(std::stoul(cl_val));
                    } catch (...) {
                        content_length = 0;
                    }
                }
            }
        }
        if (header_end != std::string::npos && raw.size() >= header_end + 4 + content_length) {
            break;
        }
        if (raw.size() > 1024 * 1024) {
            break;
        }
    }

    if (header_end == std::string::npos) {
        closesocket(sock);
        return;
    }

    const std::string header_block = raw.substr(0, header_end);
    const std::string body = raw.substr(header_end + 4, content_length);

    std::istringstream hstream(header_block);
    std::string request_line;
    std::getline(hstream, request_line);
    if (!request_line.empty() && request_line.back() == '\r') {
        request_line.pop_back();
    }

    std::string method, target;
    {
        std::istringstream rls(request_line);
        rls >> method >> target;
    }

    std::string path = target;
    if (size_t q = target.find('?'); q != std::string::npos) {
        path = target.substr(0, q);
    }

    if (method == "GET" && path == "/") {
        const std::string html_path = (std::filesystem::path(config_.web_root) / "index.html").string();
        std::string html = read_file_bytes(html_path);
        if (html.empty()) {
            send_response(sock, 500, "Internal Server Error", "text/plain; charset=utf-8",
                          "Could not load web/index.html");
        } else {
            send_response(sock, 200, "OK", "text/html; charset=utf-8", html);
        }
    } else if (method == "GET" && path == "/api/status") {
        BotStatusData st = fetch_bot_status(config_.bot_token);
        if (!st.ok) {
            send_response(sock, 502, "Bad Gateway", "application/json",
                          "{\"ok\":false,\"error\":\"" + json::escape(st.error_message) + "\"}");
            closesocket(sock);
            return;
        }

        std::ostringstream out;
        out << "{\"ok\":true,"
            << "\"bot\":{"
            << "\"id\":\"" << json::escape(st.bot.id) << "\","
            << "\"username\":\"" << json::escape(st.bot.username) << "\","
            << "\"avatar\":\"" << json::escape(st.bot.avatar) << "\""
            << "},"
            << "\"guilds\":[";

        for (size_t i = 0; i < st.guilds.size(); ++i) {
            const auto& g = st.guilds[i];
            if (i > 0) {
                out << ",";
            }
            out << "{"
                << "\"id\":\"" << json::escape(g.id) << "\","
                << "\"name\":\"" << json::escape(g.name) << "\","
                << "\"icon\":\"" << json::escape(g.icon) << "\""
                << "}";
        }
        out << "]}";
        send_response(sock, 200, "OK", "application/json", out.str());
    } else if (path.rfind("/api/guilds/", 0) == 0 && path.size() > 21 &&
               path.compare(path.size() - 9, 9, "/settings") == 0) {
        const std::string guild_id = path.substr(12, path.size() - 12 - 9);

        if (method == "GET") {
            GuildSettings gs = settings_.get(guild_id);
            std::ostringstream out;
            out << "{"
                << "\"guild_id\":\"" << json::escape(guild_id) << "\","
                << "\"prefix\":\"" << json::escape(gs.prefix) << "\","
                << "\"welcome_enabled\":" << (gs.welcome_enabled ? "true" : "false") << ","
                << "\"welcome_message\":\"" << json::escape(gs.welcome_message) << "\","
                << "\"modlog_enabled\":" << (gs.modlog_enabled ? "true" : "false")
                << "}";
            send_response(sock, 200, "OK", "application/json", out.str());
        } else if (method == "POST") {
            GuildSettings gs = settings_.get(guild_id);
            if (auto p = json::get_string(body, "prefix")) {
                gs.prefix = *p;
            }
            if (auto we = json::get_bool(body, "welcome_enabled")) {
                gs.welcome_enabled = *we;
            }
            if (auto wm = json::get_string(body, "welcome_message")) {
                gs.welcome_message = *wm;
            }
            if (auto ml = json::get_bool(body, "modlog_enabled")) {
                gs.modlog_enabled = *ml;
            }

            if (settings_.save(guild_id, gs)) {
                send_response(sock, 200, "OK", "application/json", "{\"ok\":true}");
            } else {
                send_response(sock, 500, "Internal Server Error", "application/json",
                              "{\"error\":\"Failed to persist guild settings.\"}");
            }
        } else {
            send_response(sock, 405, "Method Not Allowed", "application/json", "{\"error\":\"Method not allowed.\"}");
        }
    } else {
        send_response(sock, 404, "Not Found", "text/plain; charset=utf-8", "Not Found");
    }

    closesocket(sock);
}

} // namespace brimstone::bot
