#pragma once

#include "config_ini.hpp"
#include "discord_client.hpp"

#include <atomic>
#include <functional>
#include <string>
#include <thread>

namespace brimstone {

class BotRunner {
public:
    using StatusCallback = std::function<void(const std::string& status_text, bool is_error)>;

    BotRunner() = default;
    ~BotRunner();

    BotRunner(const BotRunner&) = delete;
    BotRunner& operator=(const BotRunner&) = delete;

    // Starts either the configured external bot executable or the built-in
    // Discord Gateway client.
    void start(const BotConfig& config, StatusCallback on_status);

    // Stops the running bot (gateway or child process).
    void stop();

    bool is_running() const noexcept;

private:
    void monitor_process(void* process_handle, StatusCallback on_status);

    DiscordGatewayClient gateway_;
    std::atomic<bool> proc_running_{false};
    std::atomic<bool> stop_requested_{false};
    void* child_process_ = nullptr; // HANDLE
    std::thread proc_monitor_;
};

} // namespace brimstone
