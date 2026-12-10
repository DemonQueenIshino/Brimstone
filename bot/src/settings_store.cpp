#include "settings_store.hpp"

#include <algorithm>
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

std::string sanitize_single_line(std::string s) {
    for (char& c : s) {
        if (c == '\r' || c == '\n') {
            c = ' ';
        }
    }
    return s;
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
    GuildSettings clean = settings;
    if (clean.prefix.empty()) {
        clean.prefix = "!";
    }
    clean.prefix = sanitize_single_line(clean.prefix);
    clean.welcome_message = sanitize_single_line(clean.welcome_message);
    map_[guild_id] = std::move(clean);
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
        if (key == "Prefix") {
            gs.prefix = val.empty() ? "!" : val;
        } else if (key == "WelcomeEnabled") {
            gs.welcome_enabled = (val == "1" || val == "true");
        } else if (key == "WelcomeMessage") {
            gs.welcome_message = val;
        } else if (key == "ModLogEnabled") {
            gs.modlog_enabled = (val == "1" || val == "true");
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
            << "Prefix=" << gs.prefix << "\n"
            << "WelcomeEnabled=" << (gs.welcome_enabled ? "1" : "0") << "\n"
            << "WelcomeMessage=" << gs.welcome_message << "\n"
            << "ModLogEnabled=" << (gs.modlog_enabled ? "1" : "0") << "\n\n";
    }
    return out.good();
}

} // namespace brimstone::bot
