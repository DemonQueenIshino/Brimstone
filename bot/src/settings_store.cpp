#include "settings_store.hpp"

#include <cctype>
#include <fstream>

namespace brimstone::bot {

namespace {

std::string trim_s(const std::string& s) {
    size_t start = 0;
    while (start < s.size() && std::isspace(static_cast<unsigned char>(s[start]))) {
        ++start;
    }
    size_t end = s.size();
    while (end > start && std::isspace(static_cast<unsigned char>(s[end - 1]))) {
        --end;
    }
    return s.substr(start, end - start);
}

} // namespace

SettingsStore::SettingsStore(std::string ini_path)
    : ini_path_(std::move(ini_path)) {
    std::lock_guard<std::mutex> lock(mutex_);
    load_locked();
}

GuildSettings SettingsStore::get(const std::string& guild_id) {
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = map_.find(guild_id);
    if (it != map_.end()) {
        return it->second;
    }
    return GuildSettings{};
}

bool SettingsStore::save(const std::string& guild_id, const GuildSettings& settings) {
    std::lock_guard<std::mutex> lock(mutex_);
    map_[guild_id] = settings;
    return flush_locked();
}

void SettingsStore::load_locked() {
    std::ifstream in(ini_path_, std::ios::binary);
    if (!in.is_open()) {
        return;
    }

    std::string current_guild;
    std::string line;
    while (std::getline(in, line)) {
        std::string t = trim_s(line);
        if (t.empty() || t[0] == ';' || t[0] == '#') {
            continue;
        }
        if (t.front() == '[' && t.back() == ']') {
            current_guild = trim_s(t.substr(1, t.size() - 2));
            continue;
        }
        if (current_guild.empty()) {
            continue;
        }
        size_t eq = t.find('=');
        if (eq == std::string::npos) {
            continue;
        }
        std::string key = trim_s(t.substr(0, eq));
        std::string val = trim_s(t.substr(eq + 1));

        GuildSettings& gs = map_[current_guild];
        if (key == "TestSetting1") {
            gs.test_setting_1 = (val == "1" || val == "true");
        } else if (key == "TestSetting2") {
            gs.test_setting_2 = (val == "1" || val == "true");
        }
    }
}

bool SettingsStore::flush_locked() {
    std::ofstream out(ini_path_, std::ios::binary | std::ios::trunc);
    if (!out.is_open()) {
        return false;
    }
    out << "; Brimstone Per-Guild Settings\n\n";
    for (const auto& [guild_id, gs] : map_) {
        out << "[" << guild_id << "]\n"
            << "TestSetting1=" << (gs.test_setting_1 ? "1" : "0") << "\n"
            << "TestSetting2=" << (gs.test_setting_2 ? "1" : "0") << "\n\n";
    }
    return out.good();
}

} // namespace brimstone::bot
