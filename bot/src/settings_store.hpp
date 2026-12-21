#pragma once

#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace brimstone::bot {

struct ReactionMessage {
    std::string id;
    std::string channel_id; // Persisted as "Channel-<id>" in guildsettings/<guild_id>.ini
    // Per-message mapping: emoji_key -> role_id
    std::unordered_map<std::string, std::string> role_ties;
};

struct GuildSettings {
    std::string guild_name;
    std::vector<ReactionMessage> reaction_messages;
};

// Produces a stable, INI-safe key for a Discord emoji:
// - Custom emoji: its snowflake ID
// - Unicode emoji: "Unicode-U+XXXX-..."
std::string make_emoji_key(const std::string& emoji_id, const std::string& emoji_name);

class SettingsStore {
public:
    explicit SettingsStore(std::string settings_dir);

    GuildSettings get(const std::string& guild_id);
    void set_guild_name(const std::string& guild_id, const std::string& guild_name);
    void set_message_channel(
        const std::string& guild_id,
        const std::string& message_id,
        const std::string& channel_id);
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

    // Looks up the role ID tied to (guild_id, message_id, emoji_key), or empty string if none.
    // If the message is tracked and has no cached channel_id yet, stores channel_id in memory.
    std::string find_reaction_role_tie(
        const std::string& guild_id,
        const std::string& message_id,
        const std::string& emoji_key,
        const std::string& channel_id = "");

private:
    void load_all_locked();
    void load_guild_file_locked(const std::string& guild_id, const std::string& file_path);
    void migrate_legacy_ini_locked();
    bool flush_guild_locked(const std::string& guild_id);

    std::string settings_dir_;
    std::mutex mutex_;
    std::unordered_map<std::string, GuildSettings> map_;
};

} // namespace brimstone::bot
