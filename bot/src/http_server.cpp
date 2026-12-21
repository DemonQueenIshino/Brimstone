#include "http_server.hpp"
#include "discord_api.hpp"
#include "http_utils.hpp"
#include "json_utils.hpp"
#include "pkce_utils.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <bcrypt.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <future>
#include <iostream>
#include <sstream>
#include <thread>
#include <vector>

namespace brimstone::bot {

namespace {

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
    const std::string& body,
    const std::vector<std::string>& extra_headers = {}) {
    std::ostringstream res;
    res << "HTTP/1.1 " << status << " " << reason << "\r\n"
        << "Content-Type: " << content_type << "\r\n"
        << "Content-Length: " << body.size() << "\r\n"
        << "Connection: close\r\n"
        << "Cache-Control: no-store\r\n";
    for (const auto& h : extra_headers) {
        res << h << "\r\n";
    }
    res << "\r\n" << body;
    send_all(sock, res.str());
}

void send_redirect(
    SOCKET sock,
    const std::string& location,
    const std::vector<std::string>& extra_headers = {}) {
    std::ostringstream res;
    res << "HTTP/1.1 302 Found\r\n"
        << "Location: " << location << "\r\n"
        << "Content-Length: 0\r\n"
        << "Connection: close\r\n"
        << "Cache-Control: no-store\r\n";
    for (const auto& h : extra_headers) {
        res << h << "\r\n";
    }
    res << "\r\n";
    send_all(sock, res.str());
}

std::string make_cookie_header(
    const std::string& name,
    const std::string& value,
    int max_age_seconds,
    bool secure) {
    std::ostringstream out;
    out << "Set-Cookie: " << name << "=" << value
        << "; Path=/; HttpOnly; SameSite=Lax; Max-Age=" << max_age_seconds;
    if (secure) {
        out << "; Secure";
    }
    return out.str();
}

std::string generate_random_token() {
    std::array<uint8_t, 32> bytes{};
    NTSTATUS status = BCryptGenRandom(
        nullptr,
        bytes.data(),
        static_cast<ULONG>(bytes.size()),
        BCRYPT_USE_SYSTEM_PREFERRED_RNG);
    if (status < 0) {
        return {};
    }
    return pkce::base64url_encode(bytes.data(), bytes.size());
}

} // namespace

HttpServer::HttpServer(
    WebConfig config,
    SettingsStore& settings,
    HttpServerMode mode,
    uint16_t excluded_port)
    : config_(std::move(config)),
      settings_(settings),
      mode_(mode),
      excluded_port_(excluded_port) {}

HttpServer::~HttpServer() {
    stop();
}

bool HttpServer::start_listening() {
    bound_port_ = 0;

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

    if (mode_ == HttpServerMode::Local) {
        int opt = 1;
        setsockopt(s, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&opt), sizeof(opt));
    }

    ULONG bind_ip_nbo = htonl(INADDR_LOOPBACK);
    std::string display_bind = "127.0.0.1";
    if (mode_ == HttpServerMode::Remote) {
        const std::string bind_cfg = http::trim_ascii(config_.remote_bind);
        const std::string bind_low = http::to_lower_ascii(bind_cfg);
        if (bind_low.empty() || bind_low == "0.0.0.0" || bind_low == "*") {
            bind_ip_nbo = htonl(INADDR_ANY);
            display_bind = "0.0.0.0";
        } else if (bind_low == "localhost") {
            bind_ip_nbo = htonl(INADDR_LOOPBACK);
            display_bind = "127.0.0.1";
        } else {
            in_addr parsed{};
            if (inet_pton(AF_INET, bind_cfg.c_str(), &parsed) == 1) {
                bind_ip_nbo = parsed.s_addr;
                display_bind = bind_cfg;
            } else {
                std::cerr << "[WARN] Invalid [Web] RemoteBind IP '" << bind_cfg
                          << "'; falling back to 0.0.0.0.\n";
                bind_ip_nbo = htonl(INADDR_ANY);
                display_bind = "0.0.0.0";
            }
        }
    }

    auto try_bind = [&](uint16_t port) -> bool {
        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = bind_ip_nbo;
        addr.sin_port = htons(port);
        return bind(s, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != SOCKET_ERROR;
    };

    const uint16_t preferred_port =
        (mode_ == HttpServerMode::Remote) ? config_.remote_port : config_.port;

    bool bound = false;
    int last_bind_err = 0;

    if (preferred_port > 0 && preferred_port != excluded_port_) {
        bound = try_bind(preferred_port);
        if (bound) {
            bound_port_ = preferred_port;
        } else {
            last_bind_err = WSAGetLastError();
        }
    }

    if (!bound) {
        for (uint16_t p = 8081; p <= 8099; ++p) {
            if (p == excluded_port_) {
                continue;
            }
            if (try_bind(p)) {
                bound_port_ = p;
                bound = true;
                break;
            }
            last_bind_err = WSAGetLastError();
        }
    }

    if (!bound && try_bind(0)) {
        sockaddr_in bound_addr{};
        int addr_len = sizeof(bound_addr);
        if (getsockname(s, reinterpret_cast<sockaddr*>(&bound_addr), &addr_len) == 0) {
            bound_port_ = ntohs(bound_addr.sin_port);
            bound = true;
        }
    }

    if (!bound) {
        last_error_ = std::string(mode_ == HttpServerMode::Remote ? "Remote " : "Local ") +
                      "HTTP server failed to bind port (error " + std::to_string(last_bind_err) + ").";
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
    if (mode_ == HttpServerMode::Local) {
        config_.port = bound_port_;
        std::cout << "Brimstone Local Web Frontend listening on http://localhost:" << bound_port_ << "\n";
    } else {
        config_.remote_port = bound_port_;
        std::cout << "Brimstone Remote Web Frontend listening on http://" << display_bind << ":" << bound_port_
                  << " (OAuth2 callback path: /auth/callback)\n";
    }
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

BotStatusData HttpServer::get_bot_status_for_request() {
    if (mode_ == HttpServerMode::Local) {
        return fetch_bot_status(config_.bot_token);
    }

    const auto now = std::chrono::steady_clock::now();
    {
        std::lock_guard<std::mutex> lock(bot_cache_mutex_);
        if (has_cached_bot_status_ &&
            (now - bot_status_cached_at_) < std::chrono::seconds(15)) {
            return cached_bot_status_;
        }
    }

    BotStatusData fresh = fetch_bot_status(config_.bot_token);
    if (fresh.ok) {
        std::lock_guard<std::mutex> lock(bot_cache_mutex_);
        cached_bot_status_ = fresh;
        bot_status_cached_at_ = std::chrono::steady_clock::now();
        has_cached_bot_status_ = true;
    }
    return fresh;
}

std::string HttpServer::get_client_id() {
    if (!config_.application_id.empty()) {
        return config_.application_id;
    }
    {
        std::lock_guard<std::mutex> lock(oauth_mutex_);
        if (!cached_client_id_.empty()) {
            return cached_client_id_;
        }
    }
    std::string resolved = resolve_application_id(config_.bot_token);
    if (!resolved.empty()) {
        std::lock_guard<std::mutex> lock(oauth_mutex_);
        if (cached_client_id_.empty()) {
            cached_client_id_ = resolved;
        }
        return cached_client_id_;
    }
    return {};
}

std::optional<HttpServer::AuthenticatedRemoteUser> HttpServer::authenticate_remote_session(
    const std::unordered_map<std::string, std::string>& cookies) {
    auto cit = cookies.find("brimstone_session");
    if (cit == cookies.end() || cit->second.empty()) {
        return std::nullopt;
    }
    const std::string session_id = cit->second;
    const auto now = std::chrono::steady_clock::now();

    std::string access_token;
    DiscordUserInfo user;
    std::unordered_set<std::string> admin_guilds;
    std::chrono::steady_clock::time_point guilds_fetched_at{};

    {
        std::lock_guard<std::mutex> lock(oauth_mutex_);
        for (auto it = sessions_.begin(); it != sessions_.end();) {
            if (now >= it->second.expires_at) {
                it = sessions_.erase(it);
            } else {
                ++it;
            }
        }
        auto it = sessions_.find(session_id);
        if (it == sessions_.end()) {
            return std::nullopt;
        }
        access_token = it->second.access_token;
        user = it->second.user;
        admin_guilds = it->second.admin_guild_ids;
        guilds_fetched_at = it->second.guilds_fetched_at;
    }

    if ((now - guilds_fetched_at) > std::chrono::seconds(60)) {
        OAuthUserGuildsResult fresh = fetch_oauth_user_admin_guilds(access_token);
        std::lock_guard<std::mutex> lock(oauth_mutex_);
        auto it = sessions_.find(session_id);
        if (it == sessions_.end()) {
            return std::nullopt;
        }
        if (fresh.unauthorized) {
            sessions_.erase(it);
            return std::nullopt;
        }
        if (fresh.ok) {
            std::unordered_set<std::string> updated(
                fresh.admin_guild_ids.begin(), fresh.admin_guild_ids.end());
            it->second.admin_guild_ids = updated;
            it->second.guilds_fetched_at = std::chrono::steady_clock::now();
            admin_guilds = std::move(updated);
        }
    }

    AuthenticatedRemoteUser auth;
    auth.user = std::move(user);
    auth.admin_guild_ids = std::move(admin_guilds);
    return auth;
}

void HttpServer::handle_guild_settings_get(uintptr_t sock_val, const std::string& guild_id) {
    SOCKET sock = static_cast<SOCKET>(sock_val);
    GuildSettings gs = settings_.get(guild_id);

    auto roles_fut = std::async(std::launch::async, [this, guild_id]() {
        return fetch_guild_roles(config_.bot_token, guild_id);
    });
    auto channels_fut = std::async(std::launch::async, [this, guild_id]() {
        return fetch_guild_channels(config_.bot_token, guild_id);
    });

    const size_t msg_count = gs.reaction_messages.size();
    std::vector<std::string> resolved_channels(msg_count);
    std::vector<MessageRenderData> message_data(msg_count);
    for (size_t i = 0; i < msg_count; ++i) {
        resolved_channels[i] = gs.reaction_messages[i].channel_id;
    }

    // First pass: fetch messages that already have a persisted channel_id in parallel batches of 4.
    constexpr size_t kBatchSize = 4;
    std::vector<size_t> known_indices;
    known_indices.reserve(msg_count);
    for (size_t i = 0; i < msg_count; ++i) {
        if (!resolved_channels[i].empty()) {
            known_indices.push_back(i);
        }
    }
    for (size_t base = 0; base < known_indices.size(); base += kBatchSize) {
        const size_t end = std::min(base + kBatchSize, known_indices.size());
        std::vector<std::future<MessageRenderData>> futs;
        futs.reserve(end - base);
        for (size_t j = base; j < end; ++j) {
            const size_t idx = known_indices[j];
            const std::string ch_id = resolved_channels[idx];
            const std::string msg_id = gs.reaction_messages[idx].id;
            futs.push_back(std::async(std::launch::async, [this, ch_id, msg_id]() {
                return fetch_message_data(config_.bot_token, ch_id, msg_id);
            }));
        }
        for (size_t j = base; j < end; ++j) {
            message_data[known_indices[j]] = futs[j - base].get();
        }
    }

    const auto roles = roles_fut.get();
    const auto channels = channels_fut.get();

    // Second pass: probe text/announcement/thread channels in parallel batches of 4
    // for any message missing or having an outdated channel_id.
    for (size_t i = 0; i < msg_count; ++i) {
        if (message_data[i].ok) {
            continue;
        }
        const std::string& msg_id = gs.reaction_messages[i].id;
        const std::string& skip_ch = resolved_channels[i];
        std::vector<std::string> candidate_channels;
        for (const auto& ch : channels) {
            if (ch.type != 0 && ch.type != 5 && ch.type != 10 && ch.type != 11 && ch.type != 12) {
                continue;
            }
            if (ch.id == skip_ch) {
                continue;
            }
            candidate_channels.push_back(ch.id);
        }

        for (size_t base = 0; base < candidate_channels.size(); base += kBatchSize) {
            const size_t end = std::min(base + kBatchSize, candidate_channels.size());
            std::vector<std::future<MessageRenderData>> futs;
            futs.reserve(end - base);
            for (size_t j = base; j < end; ++j) {
                const std::string ch_id = candidate_channels[j];
                futs.push_back(std::async(std::launch::async, [this, ch_id, msg_id]() {
                    return fetch_message_data(config_.bot_token, ch_id, msg_id);
                }));
            }
            bool found = false;
            for (size_t j = base; j < end; ++j) {
                MessageRenderData probe = futs[j - base].get();
                if (!found && probe.ok) {
                    message_data[i] = std::move(probe);
                    resolved_channels[i] = candidate_channels[j];
                    settings_.set_message_channel(guild_id, msg_id, candidate_channels[j]);
                    found = true;
                }
            }
            if (found) {
                break;
            }
        }
    }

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
    for (size_t i = 0; i < msg_count; ++i) {
        if (i > 0) {
            out << ",";
        }
        const auto& rm = gs.reaction_messages[i];
        const auto& resolved_channel = resolved_channels[i];
        const auto& md = message_data[i];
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
                << "\"users_loaded\":false,"
                << "\"users\":[]"
                << "}";
        }
        out << "]}";
    }
    out << "]}";
    send_response(sock, 200, "OK", "application/json", out.str());
}

void HttpServer::handle_reaction_users_get(
    uintptr_t sock_val,
    const std::string& guild_id,
    const std::unordered_map<std::string, std::string>& query_params) {
    SOCKET sock = static_cast<SOCKET>(sock_val);
    auto get_param = [&](const std::string& key) -> std::string {
        auto it = query_params.find(key);
        return (it != query_params.end()) ? it->second : std::string{};
    };

    const std::string message_id = get_param("message_id");
    const std::string emoji_id = get_param("emoji_id");
    const std::string emoji_name = get_param("emoji_name");
    if (message_id.empty() || (emoji_id.empty() && emoji_name.empty())) {
        send_response(sock, 400, "Bad Request", "application/json",
                      "{\"error\":\"message_id and emoji_id or emoji_name are required.\"}");
        return;
    }

    GuildSettings gs = settings_.get(guild_id);
    std::string channel_id;
    bool found_message = false;
    for (const auto& rm : gs.reaction_messages) {
        if (rm.id == message_id) {
            channel_id = rm.channel_id;
            found_message = true;
            break;
        }
    }
    if (!found_message) {
        send_response(sock, 404, "Not Found", "application/json",
                      "{\"error\":\"Reaction message not found for this server.\"}");
        return;
    }
    if (channel_id.empty()) {
        send_response(sock, 200, "OK", "application/json", "{\"ok\":true,\"users\":[]}");
        return;
    }

    const ReactionUsersResult res = fetch_reaction_users(
        config_.bot_token, channel_id, message_id, emoji_id, emoji_name);
    if (!res.ok) {
        send_response(sock, 502, "Bad Gateway", "application/json",
                      "{\"ok\":false,\"error\":\"Failed to load reaction users from Discord.\"}");
        return;
    }
    std::ostringstream out;
    out << "{\"ok\":true,\"users\":[";
    for (size_t i = 0; i < res.users.size(); ++i) {
        if (i > 0) {
            out << ",";
        }
        out << "\"" << json::escape(res.users[i]) << "\"";
    }
    out << "]}";
    send_response(sock, 200, "OK", "application/json", out.str());
}

void HttpServer::handle_reaction_role_post(
    uintptr_t sock_val,
    const std::string& guild_id,
    const std::string& body,
    const std::string& actor_label) {
    SOCKET sock = static_cast<SOCKET>(sock_val);
    const std::string message_id = json::get_string(body, "message_id").value_or("");
    const std::string emoji_key = json::get_string(body, "emoji_key").value_or("");
    const std::string role_id = json::get_string(body, "role_id").value_or("");

    if (message_id.empty() || emoji_key.empty()) {
        send_response(sock, 400, "Bad Request", "application/json",
                      "{\"error\":\"message_id and emoji_key are required.\"}");
    } else if (settings_.set_reaction_role_tie(guild_id, message_id, emoji_key, role_id)) {
        if (!actor_label.empty()) {
            std::cout << "Remote user " << actor_label
                      << " updated reaction role tie in server " << guild_id
                      << " (message " << message_id << ", emoji " << emoji_key
                      << " -> " << (role_id.empty() ? "none" : role_id) << ").\n";
        }
        send_response(sock, 200, "OK", "application/json", "{\"ok\":true}");
    } else {
        send_response(sock, 404, "Not Found", "application/json",
                      "{\"error\":\"Reaction message not found for this server.\"}");
    }
}

void HttpServer::handle_client(uintptr_t client_sock_val) {
    SOCKET sock = static_cast<SOCKET>(client_sock_val);

    DWORD timeout_ms = 15000;
    setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&timeout_ms), sizeof(timeout_ms));
    setsockopt(sock, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&timeout_ms), sizeof(timeout_ms));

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
                std::string headers_lower = http::to_lower_ascii(raw.substr(0, header_end));
                size_t cl_pos = headers_lower.find("content-length:");
                if (cl_pos != std::string::npos) {
                    size_t line_end = headers_lower.find("\r\n", cl_pos);
                    std::string cl_val = http::trim_ascii(headers_lower.substr(cl_pos + 15, line_end - (cl_pos + 15)));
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
    const std::string body = raw.substr(header_end + 4, std::min(content_length, raw.size() - (header_end + 4)));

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
    std::string query;
    if (size_t q = target.find('?'); q != std::string::npos) {
        path = target.substr(0, q);
        query = target.substr(q + 1);
    }

    const auto headers = http::parse_headers(header_block);
    std::unordered_map<std::string, std::string> cookies;
    if (auto cit = headers.find("cookie"); cit != headers.end()) {
        cookies = http::parse_cookies(cit->second);
    }
    const auto query_params = http::parse_query_params(query);

    auto get_public_origin = [&]() -> std::string {
        return http::detect_public_origin(headers, config_.remote_public_url, bound_port_);
    };

    if (method == "GET" && (path == "/" || path.rfind("/server/", 0) == 0)) {
        const std::string page_name = (mode_ == HttpServerMode::Remote) ? "remote.html" : "index.html";
        const std::string html_path = (std::filesystem::path(config_.web_root) / page_name).string();
        std::string html = read_file_bytes(html_path);
        if (html.empty()) {
            send_response(sock, 500, "Internal Server Error", "text/plain; charset=utf-8",
                          "Could not load web/" + page_name);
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
    } else if (mode_ == HttpServerMode::Remote && method == "GET" && path == "/auth/login") {
        const std::string client_id = get_client_id();
        if (client_id.empty()) {
            send_redirect(sock, "/?auth_error=" + http::url_encode("Bot Application ID could not be resolved."));
            closesocket(sock);
            return;
        }

        const std::string origin = get_public_origin();
        const std::string redirect_uri = !config_.remote_redirect_uri.empty()
            ? config_.remote_redirect_uri
            : (origin + "/auth/callback");
        const bool is_https = (http::to_lower_ascii(redirect_uri).rfind("https://", 0) == 0);

        std::string next_raw;
        if (auto nit = query_params.find("next"); nit != query_params.end()) {
            next_raw = nit->second;
        }
        const std::string return_to = http::sanitize_return_path(next_raw);

        const std::string state = generate_random_token();
        const std::string code_verifier = generate_random_token();
        if (state.empty() || code_verifier.empty()) {
            send_redirect(sock, "/?auth_error=" + http::url_encode("Failed to generate OAuth2 security token."));
            closesocket(sock);
            return;
        }
        const std::string code_challenge = pkce::compute_s256_challenge(code_verifier);

        {
            const auto now = std::chrono::steady_clock::now();
            std::lock_guard<std::mutex> lock(oauth_mutex_);
            for (auto it = pending_states_.begin(); it != pending_states_.end();) {
                if (now >= it->second.expires_at) {
                    it = pending_states_.erase(it);
                } else {
                    ++it;
                }
            }
            while (pending_states_.size() >= 1024) {
                auto oldest = std::min_element(
                    pending_states_.begin(),
                    pending_states_.end(),
                    [](const auto& a, const auto& b) {
                        return a.second.expires_at < b.second.expires_at;
                    });
                if (oldest != pending_states_.end()) {
                    pending_states_.erase(oldest);
                } else {
                    break;
                }
            }
            pending_states_[state] = PendingOAuthState{
                code_verifier,
                redirect_uri,
                return_to,
                now + std::chrono::minutes(10)
            };
        }

        const std::string authorize_url =
            "https://discord.com/oauth2/authorize?client_id=" + http::url_encode(client_id) +
            "&response_type=code" +
            "&redirect_uri=" + http::url_encode(redirect_uri) +
            "&scope=identify%20guilds" +
            "&state=" + http::url_encode(state) +
            "&code_challenge=" + http::url_encode(code_challenge) +
            "&code_challenge_method=S256";

        send_redirect(sock, authorize_url, {
            make_cookie_header("brimstone_oauth_state", state, 600, is_https)
        });
    } else if (mode_ == HttpServerMode::Remote && method == "GET" && path == "/auth/callback") {
        const std::string origin = get_public_origin();
        const bool req_is_https = (http::to_lower_ascii(origin).rfind("https://", 0) == 0);
        const std::string clear_state_cookie = make_cookie_header("brimstone_oauth_state", "", 0, req_is_https);

        if (auto eit = query_params.find("error"); eit != query_params.end() && !eit->second.empty()) {
            send_redirect(sock, "/?auth_error=" + http::url_encode("Discord login was cancelled or denied."),
                          { clear_state_cookie });
            closesocket(sock);
            return;
        }

        const std::string code = (query_params.count("code") > 0) ? query_params.at("code") : "";
        const std::string state = (query_params.count("state") > 0) ? query_params.at("state") : "";
        const std::string state_cookie = (cookies.count("brimstone_oauth_state") > 0)
            ? cookies.at("brimstone_oauth_state")
            : "";

        if (code.empty() || state.empty() || state_cookie.empty() || state != state_cookie) {
            send_redirect(sock, "/?auth_error=" + http::url_encode("Invalid or expired Discord login state. Please try again."),
                          { clear_state_cookie });
            closesocket(sock);
            return;
        }

        PendingOAuthState pending;
        bool found_pending = false;
        {
            const auto now = std::chrono::steady_clock::now();
            std::lock_guard<std::mutex> lock(oauth_mutex_);
            for (auto it = pending_states_.begin(); it != pending_states_.end();) {
                if (now >= it->second.expires_at) {
                    it = pending_states_.erase(it);
                } else {
                    ++it;
                }
            }
            auto pit = pending_states_.find(state);
            if (pit != pending_states_.end()) {
                pending = std::move(pit->second);
                pending_states_.erase(pit);
                found_pending = true;
            }
        }

        const bool cb_is_https =
            (http::to_lower_ascii(pending.redirect_uri).rfind("https://", 0) == 0) || req_is_https;
        const std::string clear_state_hdr = make_cookie_header("brimstone_oauth_state", "", 0, cb_is_https);

        if (!found_pending) {
            send_redirect(sock, "/?auth_error=" + http::url_encode("Discord login session expired. Please try again."),
                          { clear_state_hdr });
            closesocket(sock);
            return;
        }

        const std::string client_id = get_client_id();
        OAuthTokenResult tok = exchange_oauth_code(
            client_id,
            config_.oauth_client_secret,
            code,
            pending.redirect_uri,
            pending.code_verifier);
        if (!tok.ok) {
            send_redirect(sock, "/?auth_error=" + http::url_encode(tok.error_message),
                          { clear_state_hdr });
            closesocket(sock);
            return;
        }

        OAuthUserProfileResult profile = fetch_oauth_user(tok.access_token);
        OAuthUserGuildsResult guilds = fetch_oauth_user_admin_guilds(tok.access_token);
        if (!profile.ok || !guilds.ok) {
            send_redirect(sock, "/?auth_error=" + http::url_encode("Failed to verify Discord account or servers."),
                          { clear_state_hdr });
            closesocket(sock);
            return;
        }

        const std::string session_id = generate_random_token();
        if (session_id.empty()) {
            send_redirect(sock, "/?auth_error=" + http::url_encode("Failed to create session token."),
                          { clear_state_hdr });
            closesocket(sock);
            return;
        }

        int ttl = tok.expires_in;
        if (ttl < 300) ttl = 300;
        if (ttl > 604800) ttl = 604800;

        {
            const auto now = std::chrono::steady_clock::now();
            std::lock_guard<std::mutex> lock(oauth_mutex_);
            for (auto it = sessions_.begin(); it != sessions_.end();) {
                if (now >= it->second.expires_at) {
                    it = sessions_.erase(it);
                } else {
                    ++it;
                }
            }
            while (sessions_.size() >= 4096) {
                auto oldest = std::min_element(
                    sessions_.begin(),
                    sessions_.end(),
                    [](const auto& a, const auto& b) {
                        return a.second.expires_at < b.second.expires_at;
                    });
                if (oldest != sessions_.end()) {
                    sessions_.erase(oldest);
                } else {
                    break;
                }
            }
            RemoteSession sess;
            sess.access_token = tok.access_token;
            sess.user = profile.user;
            sess.admin_guild_ids.insert(guilds.admin_guild_ids.begin(), guilds.admin_guild_ids.end());
            sess.guilds_fetched_at = now;
            sess.expires_at = now + std::chrono::seconds(ttl);
            sessions_[session_id] = std::move(sess);
        }

        std::cout << "Remote Web UI login: " << profile.user.username
                  << " (" << profile.user.id << "), admin in "
                  << guilds.admin_guild_ids.size() << " Discord server(s).\n";

        send_redirect(sock, pending.return_to, {
            clear_state_hdr,
            make_cookie_header("brimstone_session", session_id, ttl, cb_is_https)
        });
    } else if (mode_ == HttpServerMode::Remote &&
               (method == "POST" || method == "GET") &&
               path == "/auth/logout") {
        if (auto cit = cookies.find("brimstone_session"); cit != cookies.end() && !cit->second.empty()) {
            std::lock_guard<std::mutex> lock(oauth_mutex_);
            sessions_.erase(cit->second);
        }
        const std::string origin = get_public_origin();
        const bool is_https = (http::to_lower_ascii(origin).rfind("https://", 0) == 0);
        const std::string clear_sess = make_cookie_header("brimstone_session", "", 0, is_https);
        if (method == "GET") {
            send_redirect(sock, "/", { clear_sess });
        } else {
            send_response(sock, 200, "OK", "application/json", "{\"ok\":true}", { clear_sess });
        }
    } else if (method == "GET" && path == "/api/status") {
        if (mode_ == HttpServerMode::Local) {
            BotStatusData st = get_bot_status_for_request();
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
        } else {
            auto auth = authenticate_remote_session(cookies);
            if (!auth) {
                std::vector<std::string> extra;
                if (cookies.count("brimstone_session") > 0) {
                    const std::string origin = get_public_origin();
                    const bool is_https = (http::to_lower_ascii(origin).rfind("https://", 0) == 0);
                    extra.push_back(make_cookie_header("brimstone_session", "", 0, is_https));
                }
                send_response(sock, 200, "OK", "application/json",
                              "{\"ok\":true,\"authenticated\":false}", extra);
                closesocket(sock);
                return;
            }

            BotStatusData st = get_bot_status_for_request();
            if (!st.ok) {
                send_response(sock, 502, "Bad Gateway", "application/json",
                              "{\"ok\":false,\"authenticated\":true,\"error\":\"" +
                              json::escape(st.error_message) + "\"}");
                closesocket(sock);
                return;
            }

            std::ostringstream out;
            out << "{\"ok\":true,"
                << "\"authenticated\":true,"
                << "\"user\":{"
                << "\"id\":\"" << json::escape(auth->user.id) << "\","
                << "\"username\":\"" << json::escape(auth->user.username) << "\","
                << "\"display_name\":\"" << json::escape(auth->user.display_name) << "\","
                << "\"avatar\":\"" << json::escape(auth->user.avatar) << "\""
                << "},"
                << "\"bot\":{"
                << "\"id\":\"" << json::escape(st.bot.id) << "\","
                << "\"username\":\"" << json::escape(st.bot.username) << "\","
                << "\"avatar\":\"" << json::escape(st.bot.avatar) << "\""
                << "},"
                << "\"guilds\":[";

            bool first = true;
            for (const auto& g : st.guilds) {
                if (!g.id.empty() && !g.name.empty()) {
                    settings_.set_guild_name(g.id, g.name);
                }
                if (auth->admin_guild_ids.count(g.id) == 0) {
                    continue;
                }
                if (!first) {
                    out << ",";
                }
                first = false;
                out << "{"
                    << "\"id\":\"" << json::escape(g.id) << "\","
                    << "\"name\":\"" << json::escape(g.name) << "\","
                    << "\"icon\":\"" << json::escape(g.icon) << "\""
                    << "}";
            }
            out << "]}";
            send_response(sock, 200, "OK", "application/json", out.str());
        }
    } else if (path.rfind("/api/guilds/", 0) == 0 && path.size() > 21 &&
               path.compare(path.size() - 9, 9, "/settings") == 0) {
        const std::string guild_id = path.substr(12, path.size() - 12 - 9);
        if (guild_id.empty() || guild_id.find('/') != std::string::npos) {
            send_response(sock, 404, "Not Found", "application/json", "{\"error\":\"Not Found.\"}");
        } else if (method == "GET") {
            if (mode_ == HttpServerMode::Remote) {
                auto auth = authenticate_remote_session(cookies);
                if (!auth) {
                    send_response(sock, 401, "Unauthorized", "application/json",
                                  "{\"error\":\"Authentication required.\",\"authenticated\":false}");
                    closesocket(sock);
                    return;
                }
                if (auth->admin_guild_ids.count(guild_id) == 0) {
                    send_response(sock, 403, "Forbidden", "application/json",
                                  "{\"error\":\"You do not have Administrator access to this server.\"}");
                    closesocket(sock);
                    return;
                }
                BotStatusData st = get_bot_status_for_request();
                if (!st.ok) {
                    send_response(sock, 502, "Bad Gateway", "application/json",
                                  "{\"error\":\"" + json::escape(st.error_message) + "\"}");
                    closesocket(sock);
                    return;
                }
                const bool bot_in_guild = std::any_of(st.guilds.begin(), st.guilds.end(), [&](const DiscordGuild& g) {
                    return g.id == guild_id;
                });
                if (!bot_in_guild) {
                    send_response(sock, 403, "Forbidden", "application/json",
                                  "{\"error\":\"You do not have Administrator access to this server.\"}");
                    closesocket(sock);
                    return;
                }
            }
            if (auto lit = query_params.find("lease"); lit != query_params.end() && !lit->second.empty()) {
                touch_settings_tls_lease(lit->second, 45);
            }
            handle_guild_settings_get(static_cast<uintptr_t>(sock), guild_id);
        } else {
            send_response(sock, 405, "Method Not Allowed", "application/json", "{\"error\":\"Method not allowed.\"}");
        }
    } else if (path.rfind("/api/guilds/", 0) == 0 && path.size() > 27 &&
               path.compare(path.size() - 15, 15, "/reaction-users") == 0) {
        const std::string guild_id = path.substr(12, path.size() - 12 - 15);
        if (guild_id.empty() || guild_id.find('/') != std::string::npos) {
            send_response(sock, 404, "Not Found", "application/json", "{\"error\":\"Not Found.\"}");
        } else if (method == "GET") {
            if (mode_ == HttpServerMode::Remote) {
                auto auth = authenticate_remote_session(cookies);
                if (!auth) {
                    send_response(sock, 401, "Unauthorized", "application/json",
                                  "{\"error\":\"Authentication required.\",\"authenticated\":false}");
                    closesocket(sock);
                    return;
                }
                if (auth->admin_guild_ids.count(guild_id) == 0) {
                    send_response(sock, 403, "Forbidden", "application/json",
                                  "{\"error\":\"You do not have Administrator access to this server.\"}");
                    closesocket(sock);
                    return;
                }
                BotStatusData st = get_bot_status_for_request();
                if (!st.ok) {
                    send_response(sock, 502, "Bad Gateway", "application/json",
                                  "{\"error\":\"" + json::escape(st.error_message) + "\"}");
                    closesocket(sock);
                    return;
                }
                const bool bot_in_guild = std::any_of(st.guilds.begin(), st.guilds.end(), [&](const DiscordGuild& g) {
                    return g.id == guild_id;
                });
                if (!bot_in_guild) {
                    send_response(sock, 403, "Forbidden", "application/json",
                                  "{\"error\":\"You do not have Administrator access to this server.\"}");
                    closesocket(sock);
                    return;
                }
            }
            if (auto lit = query_params.find("lease"); lit != query_params.end() && !lit->second.empty()) {
                touch_settings_tls_lease(lit->second, 45);
            }
            handle_reaction_users_get(static_cast<uintptr_t>(sock), guild_id, query_params);
        } else {
            send_response(sock, 405, "Method Not Allowed", "application/json", "{\"error\":\"Method not allowed.\"}");
        }
    } else if (path == "/api/tls-keepalive") {
        if (method == "POST") {
            if (mode_ == HttpServerMode::Remote) {
                auto auth = authenticate_remote_session(cookies);
                if (!auth) {
                    send_response(sock, 401, "Unauthorized", "application/json",
                                  "{\"error\":\"Authentication required.\",\"authenticated\":false}");
                    closesocket(sock);
                    return;
                }
            }
            const std::string lease_id = json::get_string(body, "lease_id").value_or("");
            const std::string action = json::get_string(body, "action").value_or("keepalive");
            if (!lease_id.empty()) {
                if (action == "release") {
                    release_settings_tls_lease(lease_id);
                } else {
                    touch_settings_tls_lease(lease_id, 45);
                }
            }
            send_response(sock, 200, "OK", "application/json", "{\"ok\":true}");
        } else {
            send_response(sock, 405, "Method Not Allowed", "application/json", "{\"error\":\"Method not allowed.\"}");
        }
    } else if (path.rfind("/api/guilds/", 0) == 0 && path.size() > 26 &&
               path.compare(path.size() - 14, 14, "/reaction-role") == 0) {
        const std::string guild_id = path.substr(12, path.size() - 12 - 14);
        if (guild_id.empty() || guild_id.find('/') != std::string::npos) {
            send_response(sock, 404, "Not Found", "application/json", "{\"error\":\"Not Found.\"}");
        } else if (method == "POST") {
            std::string actor_label;
            if (mode_ == HttpServerMode::Remote) {
                auto auth = authenticate_remote_session(cookies);
                if (!auth) {
                    send_response(sock, 401, "Unauthorized", "application/json",
                                  "{\"error\":\"Authentication required.\",\"authenticated\":false}");
                    closesocket(sock);
                    return;
                }
                if (auth->admin_guild_ids.count(guild_id) == 0) {
                    send_response(sock, 403, "Forbidden", "application/json",
                                  "{\"error\":\"You do not have Administrator access to this server.\"}");
                    closesocket(sock);
                    return;
                }
                BotStatusData st = get_bot_status_for_request();
                if (!st.ok) {
                    send_response(sock, 502, "Bad Gateway", "application/json",
                                  "{\"error\":\"" + json::escape(st.error_message) + "\"}");
                    closesocket(sock);
                    return;
                }
                const bool bot_in_guild = std::any_of(st.guilds.begin(), st.guilds.end(), [&](const DiscordGuild& g) {
                    return g.id == guild_id;
                });
                if (!bot_in_guild) {
                    send_response(sock, 403, "Forbidden", "application/json",
                                  "{\"error\":\"You do not have Administrator access to this server.\"}");
                    closesocket(sock);
                    return;
                }
                actor_label = auth->user.username + " (" + auth->user.id + ")";
            }
            handle_reaction_role_post(static_cast<uintptr_t>(sock), guild_id, body, actor_label);
        } else {
            send_response(sock, 405, "Method Not Allowed", "application/json", "{\"error\":\"Method not allowed.\"}");
        }
    } else {
        send_response(sock, 404, "Not Found", "text/plain; charset=utf-8", "Not Found");
    }

    closesocket(sock);
}

} // namespace brimstone::bot
