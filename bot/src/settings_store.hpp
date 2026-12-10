#pragma once

#include <mutex>
#include <string>
#include <unordered_map>

namespace brimstone::bot {

struct GuildSettings {
    bool test_setting_1 = false;
    bool test_setting_2 = false;
};

class SettingsStore {
public:
    explicit SettingsStore(std::string ini_path);

    GuildSettings get(const std::string& guild_id);
    bool save(const std::string& guild_id, const GuildSettings& settings);

private:
    void load_locked();
    bool flush_locked();

    std::string ini_path_;
    std::mutex mutex_;
    std::unordered_map<std::string, GuildSettings> map_;
};

} // namespace brimstone::bot
