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

struct CommandSyncResult {
    std::string application_id;
    std::vector<std::string> registered_guild_ids;
};

// Fetches the bot's own profile and all servers it is a member of via Discord REST API.
BotStatusData fetch_bot_status(const std::string& bot_token);

// Resolves the authoritative Application ID via GET /api/v10/oauth2/applications/@me,
// cross-checking any user-configured Application ID.
std::string resolve_application_id(
    const std::string& bot_token,
    const std::string& preferred_app_id = {},
    const std::string& fallback_bot_id = {});

// Registers the "Set Reaction Message" Message Context Menu command (type 3) in a single guild.
bool register_guild_context_menu_command(
    const std::string& bot_token,
    const std::string& app_id,
    const std::string& guild_id,
    const std::string& guild_name = {});

// Registers the "Set Reaction Message" Message Context Menu command (type 3)
// on every guild the bot is currently in so it appears immediately under Apps.
CommandSyncResult register_context_menu_commands(
    const std::string& bot_token,
    const std::string& preferred_app_id = {});

// Replies to a Discord interaction callback (ephemeral message confirmation).
bool send_interaction_reply(
    const std::string& interaction_id,
    const std::string& interaction_token,
    const std::string& content,
    bool ephemeral = true);

// Fetches a single Discord message's live text content via GET /api/v10/channels/{channel_id}/messages/{message_id}.
std::string fetch_message_content(
    const std::string& bot_token,
    const std::string& channel_id,
    const std::string& message_id);

struct MessageUserRef {
    std::string id;
    std::string display_name;
};

struct ReactionRef {
    std::string emoji_id;
    std::string emoji_name;
    bool animated = false;
    int count = 0;
    std::vector<std::string> users;
};

struct MessageRenderData {
    bool ok = false;
    std::string content;
    std::vector<MessageUserRef> mentions;
    std::vector<ReactionRef> reactions;
};

struct RoleInfo {
    std::string id;
    std::string name;
    unsigned int color = 0;
};

struct ChannelInfo {
    std::string id;
    std::string name;
    int type = 0;
};

// Fetches message content and mentioned user names.
MessageRenderData fetch_message_data(
    const std::string& bot_token,
    const std::string& channel_id,
    const std::string& message_id);

// Fetches guild roles (id, name, color) via GET /api/v10/guilds/{guild_id}/roles.
std::vector<RoleInfo> fetch_guild_roles(
    const std::string& bot_token,
    const std::string& guild_id);

// Fetches guild channels (id, name) via GET /api/v10/guilds/{guild_id}/channels.
std::vector<ChannelInfo> fetch_guild_channels(
    const std::string& bot_token,
    const std::string& guild_id);

struct MemberRolesResult {
    bool ok = false;
    bool is_bot = false;
    std::vector<std::string> roles;
};

// Fetches a member's current role IDs via GET /api/v10/guilds/{guild_id}/members/{user_id}.
MemberRolesResult fetch_member_roles(
    const std::string& bot_token,
    const std::string& guild_id,
    const std::string& user_id);

// Grants a role via PUT /api/v10/guilds/{guild_id}/members/{user_id}/roles/{role_id}.
bool add_member_role(
    const std::string& bot_token,
    const std::string& guild_id,
    const std::string& user_id,
    const std::string& role_id);

// Removes a role via DELETE /api/v10/guilds/{guild_id}/members/{user_id}/roles/{role_id}.
bool remove_member_role(
    const std::string& bot_token,
    const std::string& guild_id,
    const std::string& user_id,
    const std::string& role_id);

} // namespace brimstone::bot
