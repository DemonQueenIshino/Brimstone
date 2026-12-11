#pragma once

#include "config_ini.hpp"
#include "discord_client.hpp"

#include <atomic>
#include <cstdint>
#include <functional>
#include <string>
#include <thread>

namespace brimstone {

class BotRunner {
public:
    using StatusCallback = std::function<void(const std::string& status_text, bool is_error, bool user_closed_window)>;

    BotRunner() = default;
    ~BotRunner();

    BotRunner(const BotRunner&) = delete;
    BotRunner& operator=(const BotRunner&) = delete;

    // Starts either the configured external bot executable (showing its live log window)
    // or the built-in Discord Gateway client fallback.
    void start(const BotConfig& config, const std::string& resolved_app_id, StatusCallback on_status);

    // Stops the running bot (gateway or child process).
    void stop();

    bool is_running() const noexcept;

private:
    void monitor_process(void* process_handle, StatusCallback on_status);

    DiscordGatewayClient gateway_;
    std::atomic<bool> proc_running_{false};
    std::atomic<bool> stop_requested_{false};
    std::atomic<uint64_t> launch_seq_{0};
    void* job_handle_ = nullptr;       // HANDLE (Job Object with KILL_ON_JOB_CLOSE)
    void* child_stop_event_ = nullptr; // HANDLE (Named event for graceful child exit)
    void* child_process_ = nullptr;    // HANDLE
    std::thread proc_monitor_;
};

} // namespace brimstone
