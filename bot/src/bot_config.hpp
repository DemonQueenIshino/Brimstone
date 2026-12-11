#pragma once

#include <cstdint>
#include <string>

namespace brimstone::bot {

struct WebConfig {
    std::string bot_token;
    std::string application_id;
    std::string oauth_client_secret;
    uint16_t port = 8080;
    bool remote_enabled = true;
    uint16_t remote_port = 8081;
    std::string remote_bind = "0.0.0.0";
    std::string remote_public_url;
    std::string remote_redirect_uri;
    std::string web_root = "web";
    std::string settings_dir = "guildsettings";
};

// Loads BotToken, ApplicationId, optional OAuth ClientSecret, and [Web] settings from
// brimstone.ini, overriding with environment variables if set.
WebConfig load_web_config(const std::string& ini_path);

} // namespace brimstone::bot
