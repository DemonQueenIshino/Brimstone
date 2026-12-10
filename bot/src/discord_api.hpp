#pragma once

#include <string>
#include <vector>

namespace brimstone::bot {

struct BotInfo {
    std::string id;
    std::string username;
    std::string avatar;
};

struct DiscordGuild {
    std::string id;
    std::string name;
    std::string icon;
};

struct BotStatusData {
    bool ok = false;
    std::string error_message;
    BotInfo bot;
    std::vector<DiscordGuild> guilds;
};

// Fetches the bot's own profile and all servers it is a member of via Discord REST API.
BotStatusData fetch_bot_status(const std::string& bot_token);

} // namespace brimstone::bot
