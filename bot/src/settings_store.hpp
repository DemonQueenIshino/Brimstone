#pragma once

#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace brimstone::bot {

struct ReactionMessage {
    std::string id;
    std::string channel_id;
};

struct GuildSettings {
    std::vector<ReactionMessage> reaction_messages;
};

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

private:
    void load_locked();
    bool flush_locked();

    std::string ini_path_;
    std::mutex mutex_;
    std::unordered_map<std::string, GuildSettings> map_;
};

} // namespace brimstone::bot
