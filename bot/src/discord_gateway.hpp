#pragma once

#include <atomic>
#include <string>
#include <thread>

namespace brimstone::bot {

class SettingsStore;

// Connects to Discord Gateway v10 (wss://gateway.discord.gg/?v=10&encoding=json)
// and maintains heartbeats so the bot stays online while running.
class DiscordGateway {
public:
    DiscordGateway() = default;
    ~DiscordGateway();

    DiscordGateway(const DiscordGateway&) = delete;
    DiscordGateway& operator=(const DiscordGateway&) = delete;

    void start(const std::string& token, SettingsStore* settings);
    void stop();

private:
    void run_loop(std::string token);

    SettingsStore* settings_ = nullptr;
    std::atomic<bool> stop_requested_{false};
    void* stop_event_ = nullptr; // HANDLE
    void* active_ws_ = nullptr;  // HINTERNET
    std::thread worker_;
};

} // namespace brimstone::bot
