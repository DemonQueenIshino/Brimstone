#pragma once

#include "bot_config.hpp"
#include "discord_api.hpp"
#include "settings_store.hpp"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>
#include <unordered_set>

namespace brimstone::bot {

enum class HttpServerMode {
    Local,
    Remote
};

class HttpServer {
public:
    HttpServer(
        WebConfig config,
        SettingsStore& settings,
        HttpServerMode mode = HttpServerMode::Local,
        uint16_t excluded_port = 0);
    ~HttpServer();

    HttpServer(const HttpServer&) = delete;
    HttpServer& operator=(const HttpServer&) = delete;

    // Binds the listening socket. Returns false on failure.
    bool start_listening();

    uint16_t bound_port() const noexcept { return bound_port_; }
    HttpServerMode mode() const noexcept { return mode_; }
    const std::string& last_error() const noexcept { return last_error_; }

    // Accepts and serves HTTP requests until stop() is called.
    void run();

    void stop();

private:
    struct PendingOAuthState {
        std::string code_verifier;
        std::string redirect_uri;
        std::string return_to;
        std::chrono::steady_clock::time_point expires_at;
    };

    struct RemoteSession {
        std::string access_token;
        DiscordUserInfo user;
        std::unordered_set<std::string> admin_guild_ids;
        std::chrono::steady_clock::time_point guilds_fetched_at;
        std::chrono::steady_clock::time_point expires_at;
    };

    struct AuthenticatedRemoteUser {
        DiscordUserInfo user;
        std::unordered_set<std::string> admin_guild_ids;
    };

    void handle_client(uintptr_t client_sock);
    BotStatusData get_bot_status_for_request();
    std::string get_client_id();
    std::optional<AuthenticatedRemoteUser> authenticate_remote_session(
        const std::unordered_map<std::string, std::string>& cookies);
    void handle_guild_settings_get(uintptr_t sock, const std::string& guild_id);
    void handle_reaction_users_get(
        uintptr_t sock,
        const std::string& guild_id,
        const std::unordered_map<std::string, std::string>& query_params);
    void handle_reaction_role_post(
        uintptr_t sock,
        const std::string& guild_id,
        const std::string& body,
        const std::string& actor_label);

    WebConfig config_;
    SettingsStore& settings_;
    HttpServerMode mode_ = HttpServerMode::Local;
    uint16_t excluded_port_ = 0;
    uint16_t bound_port_ = 0;
    std::atomic<bool> stop_requested_{false};
    uintptr_t listen_sock_ = static_cast<uintptr_t>(-1);
    bool wsa_initialized_ = false;
    std::string last_error_;

    std::mutex bot_cache_mutex_;
    bool has_cached_bot_status_ = false;
    BotStatusData cached_bot_status_;
    std::chrono::steady_clock::time_point bot_status_cached_at_{};

    std::mutex oauth_mutex_;
    std::string cached_client_id_;
    std::unordered_map<std::string, PendingOAuthState> pending_states_;
    std::unordered_map<std::string, RemoteSession> sessions_;
};

} // namespace brimstone::bot
