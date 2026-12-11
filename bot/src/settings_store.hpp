#pragma once

#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace brimstone::bot {

struct ReactionMessage {
    std::string id;
    std::string channel_id;
    // Per-message mapping: emoji_key -> role_id
    std::unordered_map<std::string, std::string> role_ties;
};

struct GuildSettings {
    std::vector<ReactionMessage> reaction_messages;
};

// Produces a stable, INI-safe key for a Discord emoji:
// - Custom emoji: its snowflake ID
// - Unicode emoji: "Unicode-U+XXXX-..."
std::string make_emoji_key(const std::string& emoji_id, const std::string& emoji_name);

class SettingsStore {
public:
    explicit SettingsStore(std::string ini_path);

    GuildSettings get(const std::string& guild_id);
    bool add_reaction_message(
        const std::string& guild_id,
        const std::string& message_id,
        const std::string& channel_id = "");
    bool remove_reaction_message(
        const std::string& guild_id,
        const std::string& message_id);
    bool set_reaction_role_tie(
        const std::string& guild_id,
        const std::string& message_id,
        const std::string& emoji_key,
        const std::string& role_id);

private:
    void load_locked();
    bool flush_locked();

    std::string ini_path_;
    std::mutex mutex_;
    std::unordered_map<std::string, GuildSettings> map_;
};

} // namespace brimstone::bot
