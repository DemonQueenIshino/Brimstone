#pragma once

#include <atomic>
#include <functional>
#include <mutex>
#include <string>
#include <thread>

namespace brimstone {

struct TokenValidationResult {
    bool valid = false;
    int http_status = 0;
    std::string bot_id;
    std::string bot_username;
    std::string bot_discriminator;
    std::string application_id;
    std::string application_name;
    std::string error_message;

    std::string display_tag() const {
        if (bot_username.empty()) {
            return "Unknown Bot";
        }
        if (!bot_discriminator.empty() && bot_discriminator != "0") {
            return bot_username + "#" + bot_discriminator;
        }
        return bot_username;
    }
};

// Validates a Discord bot token against GET /api/v10/users/@me and resolves/verifies
// the Application ID against GET /api/v10/oauth2/applications/@me.
// If `expected_application_id` is non-empty, verifies it is a valid Snowflake matching the token's app.
TokenValidationResult validate_discord_token(
    const std::string& token,
    const std::string& expected_application_id = {});

// Built-in Discord Gateway v10 WebSocket client using WinHTTP.
// Keeps the bot online and handles heartbeats until stop() is called.
class DiscordGatewayClient {
public:
    using StatusCallback = std::function<void(const std::string& status_text, bool is_error)>;

    DiscordGatewayClient() = default;
    ~DiscordGatewayClient();

    DiscordGatewayClient(const DiscordGatewayClient&) = delete;
    DiscordGatewayClient& operator=(const DiscordGatewayClient&) = delete;

    // Starts the gateway connection on a background thread.
    void start(const std::string& token, StatusCallback on_status);

    // Signals the gateway thread to disconnect and waits for it to exit.
    void stop();

    bool is_running() const noexcept {
        return running_.load();
    }

private:
    void run_loop(std::string token, StatusCallback on_status);

    std::atomic<bool> running_{false};
    std::atomic<bool> stop_requested_{false};
    void* stop_event_ = nullptr; // HANDLE
    std::mutex ws_mutex_;
    void* active_ws_ = nullptr;  // HINTERNET (closed on stop to unblock receive)
    std::thread worker_;
};

} // namespace brimstone
