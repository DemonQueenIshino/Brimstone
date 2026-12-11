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

// Registers the "Set Reaction Message" Message Context Menu command (type 3)
// on every guild the bot is currently in so it appears immediately under Apps.
void register_context_menu_commands(const std::string& bot_token);

// Replies to a Discord interaction callback (ephemeral message confirmation).
bool send_interaction_reply(
    const std::string& interaction_id,
    const std::string& interaction_token,
    const std::string& content,
    bool ephemeral = true);

} // namespace brimstone::bot
