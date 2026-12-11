#include "settings_store.hpp"

#include <cctype>
#include <cstdint>
#include <cstdio>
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
                ReactionMessage rm;
                rm.id = item;
                out.push_back(std::move(rm));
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

std::string make_emoji_key(const std::string& emoji_id, const std::string& emoji_name) {
    if (!emoji_id.empty()) {
        return emoji_id;
    }

    std::string out = "Unicode-";
    bool first = true;
    size_t i = 0;
    while (i < emoji_name.size()) {
        uint32_t cp = 0;
        unsigned char b0 = static_cast<unsigned char>(emoji_name[i]);
        if ((b0 & 0x80) == 0) {
            cp = b0;
            i += 1;
        } else if ((b0 & 0xE0) == 0xC0 && i + 1 < emoji_name.size()) {
            cp = ((b0 & 0x1Fu) << 6) | (static_cast<unsigned char>(emoji_name[i + 1]) & 0x3Fu);
            i += 2;
        } else if ((b0 & 0xF0) == 0xE0 && i + 2 < emoji_name.size()) {
            cp = ((b0 & 0x0Fu) << 12) |
                 ((static_cast<unsigned char>(emoji_name[i + 1]) & 0x3Fu) << 6) |
                 (static_cast<unsigned char>(emoji_name[i + 2]) & 0x3Fu);
            i += 3;
        } else if ((b0 & 0xF8) == 0xF0 && i + 3 < emoji_name.size()) {
            cp = ((b0 & 0x07u) << 18) |
                 ((static_cast<unsigned char>(emoji_name[i + 1]) & 0x3Fu) << 12) |
                 ((static_cast<unsigned char>(emoji_name[i + 2]) & 0x3Fu) << 6) |
                 (static_cast<unsigned char>(emoji_name[i + 3]) & 0x3Fu);
            i += 4;
        } else {
            cp = b0;
            i += 1;
        }

        if (!first) {
            out += "-";
        }
        first = false;
        char buf[16];
        std::snprintf(buf, sizeof(buf), "U+%04X", cp);
        out += buf;
    }
    return out;
}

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
    ReactionMessage rm;
    rm.id = message_id;
    rm.channel_id = channel_id;
    msgs.push_back(std::move(rm));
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

bool SettingsStore::set_reaction_role_tie(
    const std::string& guild_id,
    const std::string& message_id,
    const std::string& emoji_key,
    const std::string& role_id) {
    if (guild_id.empty() || message_id.empty() || emoji_key.empty()) {
        return false;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = map_.find(guild_id);
    if (it == map_.end()) {
        return false;
    }
    auto& msgs = it->second.reaction_messages;
    for (auto& m : msgs) {
        if (m.id == message_id) {
            if (role_id.empty()) {
                m.role_ties.erase(emoji_key);
            } else {
                m.role_ties[emoji_key] = role_id;
            }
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

    // Store ties temporarily so key order in the INI doesn't matter.
    // guild_id -> message_id -> (emoji_key -> role_id)
    std::unordered_map<
        std::string,
        std::unordered_map<std::string, std::unordered_map<std::string, std::string>>> ties_by_guild;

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
        } else if (key.rfind("Tie_", 0) == 0 && !val.empty()) {
            // Format: Tie_<message_id>_<emoji_key>=<role_id>
            const std::string rest = key.substr(4);
            const size_t sep = rest.find('_');
            if (sep != std::string::npos && sep > 0 && sep + 1 < rest.size()) {
                const std::string msg_id = rest.substr(0, sep);
                const std::string emoji_key = rest.substr(sep + 1);
                ties_by_guild[current_guild][msg_id][emoji_key] = val;
            }
        }
    }

    for (auto& [guild_id, gs] : map_) {
        auto git = ties_by_guild.find(guild_id);
        if (git == ties_by_guild.end()) {
            continue;
        }
        for (auto& rm : gs.reaction_messages) {
            auto mit = git->second.find(rm.id);
            if (mit != git->second.end()) {
                rm.role_ties = std::move(mit->second);
            }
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
        out << "\n";
        for (const auto& m : gs.reaction_messages) {
            for (const auto& [emoji_key, role_id] : m.role_ties) {
                if (!emoji_key.empty() && !role_id.empty()) {
                    out << "Tie_" << m.id << "_" << emoji_key << "=" << role_id << "\n";
                }
            }
        }
        out << "\n";
    }
    return out.good();
}

} // namespace brimstone::bot
