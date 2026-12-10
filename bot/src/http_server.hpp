#pragma once

#include "bot_config.hpp"
#include "settings_store.hpp"

#include <atomic>
#include <cstdint>

namespace brimstone::bot {

class HttpServer {
public:
    HttpServer(WebConfig config, SettingsStore& settings);
    ~HttpServer();

    HttpServer(const HttpServer&) = delete;
    HttpServer& operator=(const HttpServer&) = delete;

    // Binds the listening socket. Returns false on failure.
    bool start_listening();

    // Accepts and serves HTTP requests until stop() is called.
    void run();

    void stop();

private:
    void handle_client(uintptr_t client_sock);

    WebConfig config_;
    SettingsStore& settings_;
    std::atomic<bool> stop_requested_{false};
    uintptr_t listen_sock_ = static_cast<uintptr_t>(-1);
    bool wsa_initialized_ = false;
};

} // namespace brimstone::bot
