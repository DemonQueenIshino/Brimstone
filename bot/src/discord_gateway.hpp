#pragma once

#include <atomic>
#include <string>
#include <thread>

namespace brimstone::bot {

// Connects to Discord Gateway v10 (wss://gateway.discord.gg/?v=10&encoding=json)
// and maintains heartbeats so the bot stays online while running.
class DiscordGateway {
public:
    DiscordGateway() = default;
    ~DiscordGateway();

    DiscordGateway(const DiscordGateway&) = delete;
    DiscordGateway& operator=(const DiscordGateway&) = delete;

    void start(const std::string& token);
    void stop();

private:
    void run_loop(std::string token);

    std::atomic<bool> stop_requested_{false};
    void* stop_event_ = nullptr; // HANDLE
    void* active_ws_ = nullptr;  // HINTERNET
    std::thread worker_;
};

} // namespace brimstone::bot
