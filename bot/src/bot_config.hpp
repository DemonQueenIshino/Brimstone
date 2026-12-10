#pragma once

#include <cstdint>
#include <string>

namespace brimstone::bot {

struct WebConfig {
    std::string bot_token;
    uint16_t port = 8080;
    std::string web_root = "web";
    std::string settings_ini = "guild_settings.ini";
};

// Loads BotToken and optional [Web] Port from brimstone.ini, overriding with
// DISCORD_TOKEN / BRIMSTONE_WEB_PORT environment variables if set.
WebConfig load_web_config(const std::string& ini_path);

} // namespace brimstone::bot
