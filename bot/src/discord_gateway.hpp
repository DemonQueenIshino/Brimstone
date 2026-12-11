#pragma once

#include <atomic>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_set>
#include <utility>
#include <vector>

namespace brimstone::bot {

class SettingsStore;

// Connects to Discord Gateway v10 (wss://gateway.discord.gg/?v=10&encoding=json),
// automatically reconnects on transient drops, registers context menu commands,
// and handles INTERACTION_CREATE, MESSAGE_REACTION_ADD, and MESSAGE_REACTION_REMOVE events.
class DiscordGateway {
public:
    DiscordGateway() = default;
    ~DiscordGateway();

    DiscordGateway(const DiscordGateway&) = delete;
    DiscordGateway& operator=(const DiscordGateway&) = delete;

    void start(const std::string& token, const std::string& application_id, SettingsStore* settings);
    void stop();

    // Queues an immediate re-registration of context menu commands across all servers (non-blocking).
    void sync_commands_now();

private:
    struct ReactionEvent {
        bool added = false;
        std::string guild_id;
        std::string message_id;
        std::string user_id;
        std::string emoji_key;
        std::string role_id;
    };

    void run_loop(std::string token);
    void sync_loop();
    void reaction_loop();
    void enqueue_guild_registration(const std::string& guild_id, const std::string& guild_name);
    void enqueue_reaction_event(ReactionEvent evt);

    SettingsStore* settings_ = nullptr;
    std::string token_;
    std::string preferred_app_id_;

    std::mutex sync_mutex_;
    std::condition_variable sync_cv_;
    bool full_sync_pending_ = false;
    std::vector<std::pair<std::string, std::string>> pending_guilds_;
    std::string resolved_app_id_;
    std::unordered_set<std::string> registered_guilds_;
    std::thread sync_worker_;

    std::mutex reaction_mutex_;
    std::condition_variable reaction_cv_;
    std::deque<ReactionEvent> pending_reactions_;
    std::thread reaction_worker_;

    std::atomic<bool> stop_requested_{false};
    void* stop_event_ = nullptr; // HANDLE
    std::mutex ws_mutex_;
    void* active_ws_ = nullptr;  // HINTERNET
    std::thread worker_;
};

} // namespace brimstone::bot
