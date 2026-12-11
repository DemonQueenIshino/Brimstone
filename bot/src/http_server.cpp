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

    if (method == "GET" && (path == "/" || path.rfind("/server/", 0) == 0)) {
        const std::string html_path = (std::filesystem::path(config_.web_root) / "index.html").string();
        std::string html = read_file_bytes(html_path);
        if (html.empty()) {
            send_response(sock, 500, "Internal Server Error", "text/plain; charset=utf-8",
                          "Could not load web/index.html");
        } else {
            send_response(sock, 200, "OK", "text/html; charset=utf-8", html);
        }
    } else if (method == "GET" && path == "/emoji_names.js") {
        const std::string js_path = (std::filesystem::path(config_.web_root) / "emoji_names.js").string();
        std::string js = read_file_bytes(js_path);
        if (js.empty()) {
            send_response(sock, 404, "Not Found", "text/plain; charset=utf-8", "Not Found");
        } else {
            send_response(sock, 200, "OK", "application/javascript; charset=utf-8", js);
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
            if (!g.id.empty() && !g.name.empty()) {
                settings_.set_guild_name(g.id, g.name);
            }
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
            const auto roles = fetch_guild_roles(config_.bot_token, guild_id);
            const auto channels = fetch_guild_channels(config_.bot_token, guild_id);

            auto format_hex_color = [](unsigned int color) -> std::string {
                if (color == 0) {
                    return {};
                }
                char hex[8];
                std::snprintf(hex, sizeof(hex), "#%06x", color & 0xFFFFFFu);
                return hex;
            };

            std::ostringstream out;
            out << "{"
                << "\"guild_id\":\"" << json::escape(guild_id) << "\","
                << "\"roles\":{";
            for (size_t i = 0; i < roles.size(); ++i) {
                if (i > 0) {
                    out << ",";
                }
                const auto& r = roles[i];
                out << "\"" << json::escape(r.id) << "\":{"
                    << "\"name\":\"" << json::escape(r.name) << "\","
                    << "\"color\":\"" << format_hex_color(r.color) << "\"}";
            }
            out << "},\"channels\":{";
            for (size_t i = 0; i < channels.size(); ++i) {
                if (i > 0) {
                    out << ",";
                }
                const auto& ch = channels[i];
                out << "\"" << json::escape(ch.id) << "\":\"" << json::escape(ch.name) << "\"";
            }
            out << "},\"reaction_messages\":[";
            for (size_t i = 0; i < gs.reaction_messages.size(); ++i) {
                if (i > 0) {
                    out << ",";
                }
                const auto& rm = gs.reaction_messages[i];
                std::string resolved_channel = rm.channel_id;
                MessageRenderData md;
                if (!resolved_channel.empty()) {
                    md = fetch_message_data(config_.bot_token, resolved_channel, rm.id);
                }
                if (!md.ok) {
                    for (const auto& ch : channels) {
                        if (ch.type != 0 && ch.type != 5 && ch.type != 10 && ch.type != 11 && ch.type != 12) {
                            continue;
                        }
                        if (ch.id == resolved_channel) {
                            continue;
                        }
                        MessageRenderData probe = fetch_message_data(config_.bot_token, ch.id, rm.id);
                        if (probe.ok) {
                            md = std::move(probe);
                            resolved_channel = ch.id;
                            settings_.set_message_channel(guild_id, rm.id, ch.id);
                            break;
                        }
                    }
                }
                out << "{"
                    << "\"id\":\"" << json::escape(rm.id) << "\","
                    << "\"channel_id\":\"" << json::escape(resolved_channel) << "\","
                    << "\"content\":\"" << json::escape(md.content) << "\","
                    << "\"mentions\":{";
                for (size_t j = 0; j < md.mentions.size(); ++j) {
                    if (j > 0) {
                        out << ",";
                    }
                    out << "\"" << json::escape(md.mentions[j].id) << "\":\""
                        << json::escape(md.mentions[j].display_name) << "\"";
                }
                out << "},\"reactions\":[";
                for (size_t j = 0; j < md.reactions.size(); ++j) {
                    if (j > 0) {
                        out << ",";
                    }
                    const auto& rx = md.reactions[j];
                    const std::string emoji_key = make_emoji_key(rx.emoji_id, rx.emoji_name);
                    std::string tied_role_id;
                    if (auto tit = rm.role_ties.find(emoji_key); tit != rm.role_ties.end()) {
                        tied_role_id = tit->second;
                    }
                    out << "{"
                        << "\"id\":\"" << json::escape(rx.emoji_id) << "\","
                        << "\"name\":\"" << json::escape(rx.emoji_name) << "\","
                        << "\"emoji_key\":\"" << json::escape(emoji_key) << "\","
                        << "\"role_id\":\"" << json::escape(tied_role_id) << "\","
                        << "\"animated\":" << (rx.animated ? "true" : "false") << ","
                        << "\"count\":" << rx.count << ","
                        << "\"users\":[";
                    for (size_t k = 0; k < rx.users.size(); ++k) {
                        if (k > 0) {
                            out << ",";
                        }
                        out << "\"" << json::escape(rx.users[k]) << "\"";
                    }
                    out << "]}";
                }
                out << "]}";
            }
            out << "]}";
            send_response(sock, 200, "OK", "application/json", out.str());
        } else {
            send_response(sock, 405, "Method Not Allowed", "application/json", "{\"error\":\"Method not allowed.\"}");
        }
    } else if (path.rfind("/api/guilds/", 0) == 0 && path.size() > 26 &&
               path.compare(path.size() - 14, 14, "/reaction-role") == 0) {
        const std::string guild_id = path.substr(12, path.size() - 12 - 14);
        if (method == "POST") {
            const std::string message_id = json::get_string(body, "message_id").value_or("");
            const std::string emoji_key = json::get_string(body, "emoji_key").value_or("");
            const std::string role_id = json::get_string(body, "role_id").value_or("");

            if (message_id.empty() || emoji_key.empty()) {
                send_response(sock, 400, "Bad Request", "application/json",
                              "{\"error\":\"message_id and emoji_key are required.\"}");
            } else if (settings_.set_reaction_role_tie(guild_id, message_id, emoji_key, role_id)) {
                send_response(sock, 200, "OK", "application/json", "{\"ok\":true}");
            } else {
                send_response(sock, 404, "Not Found", "application/json",
                              "{\"error\":\"Reaction message not found for this server.\"}");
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
