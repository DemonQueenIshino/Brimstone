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

std::vector<ReactionMessage> parse_reaction_messages_csv(const std::string& s) {
    std::vector<ReactionMessage> out;
    size_t pos = 0;
    while (pos < s.size()) {
        size_t comma = s.find(',', pos);
        std::string item = trim_s(comma == std::string::npos ? s.substr(pos) : s.substr(pos, comma - pos));
        if (!item.empty()) {
            size_t colon = item.find(':');
            if (colon != std::string::npos) {
                ReactionMessage rm;
                rm.channel_id = trim_s(item.substr(0, colon));
                rm.id = trim_s(item.substr(colon + 1));
                if (!rm.id.empty()) {
                    out.push_back(std::move(rm));
                }
            } else {
                out.push_back(ReactionMessage{item, ""});
            }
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

bool SettingsStore::add_reaction_message(
    const std::string& guild_id,
    const std::string& message_id,
    const std::string& channel_id) {
    if (guild_id.empty() || message_id.empty()) {
        return false;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    auto& msgs = map_[guild_id].reaction_messages;
    for (auto& m : msgs) {
        if (m.id == message_id) {
            if (!channel_id.empty() && m.channel_id != channel_id) {
                m.channel_id = channel_id;
                return flush_locked();
            }
            return true;
        }
    }
    msgs.push_back(ReactionMessage{message_id, channel_id});
    return flush_locked();
}

bool SettingsStore::remove_reaction_message(
    const std::string& guild_id,
    const std::string& message_id) {
    if (guild_id.empty() || message_id.empty()) {
        return false;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = map_.find(guild_id);
    if (it == map_.end()) {
        return false;
    }
    auto& msgs = it->second.reaction_messages;
    for (auto mit = msgs.begin(); mit != msgs.end(); ++mit) {
        if (mit->id == message_id) {
            msgs.erase(mit);
            return flush_locked();
        }
    }
    return false;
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
            map_[current_guild].reaction_messages = parse_reaction_messages_csv(val);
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
        for (size_t i = 0; i < gs.reaction_messages.size(); ++i) {
            if (i > 0) {
                out << ",";
            }
            const auto& m = gs.reaction_messages[i];
            if (!m.channel_id.empty()) {
                out << m.channel_id << ":" << m.id;
            } else {
                out << m.id;
            }
        }
        out << "\n\n";
    }
    return out.good();
}

} // namespace brimstone::bot
