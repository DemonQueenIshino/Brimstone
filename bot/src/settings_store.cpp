#include "settings_store.hpp"

#include <algorithm>
#include <cctype>
#include <fstream>
#include <sstream>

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

std::vector<std::string> split_csv(const std::string& s) {
    std::vector<std::string> out;
    size_t pos = 0;
    while (pos < s.size()) {
        size_t comma = s.find(',', pos);
        std::string item = trim_s(comma == std::string::npos ? s.substr(pos) : s.substr(pos, comma - pos));
        if (!item.empty()) {
            out.push_back(std::move(item));
        }
        if (comma == std::string::npos) {
            break;
        }
        pos = comma + 1;
    }
    return out;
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

bool SettingsStore::add_reaction_message(const std::string& guild_id, const std::string& message_id) {
    if (guild_id.empty() || message_id.empty()) {
        return false;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    auto& ids = map_[guild_id].reaction_message_ids;
    if (std::find(ids.begin(), ids.end(), message_id) != ids.end()) {
        return true; // Already recorded
    }
    ids.push_back(message_id);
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

        if (key == "ReactionMessages") {
            map_[current_guild].reaction_message_ids = split_csv(val);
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
            << "ReactionMessages=";
        for (size_t i = 0; i < gs.reaction_message_ids.size(); ++i) {
            if (i > 0) {
                out << ",";
            }
            out << gs.reaction_message_ids[i];
        }
        out << "\n\n";
    }
    return out.good();
}

} // namespace brimstone::bot
