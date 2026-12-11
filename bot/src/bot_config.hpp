#pragma once

#include <cstdint>
#include <string>

namespace brimstone::bot {

struct WebConfig {
    std::string bot_token;
    std::string application_id;
    uint16_t port = 8080;
    std::string web_root = "web";
    std::string settings_ini = "guild_settings.ini";
};

// Loads BotToken, ApplicationId, and optional [Web] Port from brimstone.ini, overriding
// with DISCORD_TOKEN / BRIMSTONE_APP_ID / DISCORD_APP_ID / BRIMSTONE_WEB_PORT env vars if set.
WebConfig load_web_config(const std::string& ini_path);

} // namespace brimstone::bot
