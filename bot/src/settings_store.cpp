#include "settings_store.hpp"

#include <cctype>
#include <cstdint>
#include <cstdio>
#include <filesystem>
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
    return trim_s(s);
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

SettingsStore::SettingsStore(std::string settings_dir)
    : settings_dir_(std::move(settings_dir)) {
    std::lock_guard<std::mutex> lock(mutex_);
    std::error_code ec;
    std::filesystem::create_directories(std::filesystem::u8path(settings_dir_), ec);
    load_all_locked();
    migrate_legacy_ini_locked();
}

GuildSettings SettingsStore::get(const std::string& guild_id) {
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = map_.find(guild_id);
    if (it != map_.end()) {
        return it->second;
    }
    return GuildSettings{};
}

void SettingsStore::set_guild_name(const std::string& guild_id, const std::string& guild_name) {
    if (guild_id.empty() || guild_name.empty()) {
        return;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    std::string clean = sanitize_single_line(guild_name);
    auto& gs = map_[guild_id];
    const bool changed = (gs.guild_name != clean);
    gs.guild_name = std::move(clean);

    // If this guild already has a settings file on disk and its server name changed, update line 1.
    if (changed) {
        std::error_code ec;
        const auto file_path = std::filesystem::u8path(settings_dir_) / (guild_id + ".ini");
        if (std::filesystem::exists(file_path, ec)) {
            flush_guild_locked(guild_id);
        }
    }
}

void SettingsStore::set_message_channel(
    const std::string& guild_id,
    const std::string& message_id,
    const std::string& channel_id) {
    if (guild_id.empty() || message_id.empty() || channel_id.empty()) {
        return;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = map_.find(guild_id);
    if (it == map_.end()) {
        return;
    }
    for (auto& m : it->second.reaction_messages) {
        if (m.id == message_id) {
            if (m.channel_id != channel_id) {
                m.channel_id = channel_id;
                flush_guild_locked(guild_id);
            }
            return;
        }
    }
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
                return flush_guild_locked(guild_id);
            }
            return true;
        }
    }
    ReactionMessage rm;
    rm.id = message_id;
    rm.channel_id = channel_id;
    msgs.push_back(std::move(rm));
    return flush_guild_locked(guild_id);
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
            return flush_guild_locked(guild_id);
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
            return flush_guild_locked(guild_id);
        }
    }
    return false;
}

std::string SettingsStore::find_reaction_role_tie(
    const std::string& guild_id,
    const std::string& message_id,
    const std::string& emoji_key,
    const std::string& channel_id) {
    if (guild_id.empty() || message_id.empty() || emoji_key.empty()) {
        return {};
    }
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = map_.find(guild_id);
    if (it == map_.end()) {
        return {};
    }
    for (auto& m : it->second.reaction_messages) {
        if (m.id == message_id) {
            if (!channel_id.empty() && m.channel_id.empty()) {
                m.channel_id = channel_id;
                flush_guild_locked(guild_id);
            }
            auto tit = m.role_ties.find(emoji_key);
            if (tit != m.role_ties.end()) {
                return tit->second;
            }
            return {};
        }
    }
    return {};
}

void SettingsStore::load_all_locked() {
    std::error_code ec;
    const auto dir_path = std::filesystem::u8path(settings_dir_);
    if (!std::filesystem::exists(dir_path, ec) || !std::filesystem::is_directory(dir_path, ec)) {
        return;
    }

    for (const auto& entry : std::filesystem::directory_iterator(dir_path, ec)) {
        if (!entry.is_regular_file(ec)) {
            continue;
        }
        const auto p = entry.path();
        if (p.extension() != ".ini") {
            continue;
        }
        const std::string guild_id = p.stem().u8string();
        if (!guild_id.empty()) {
            load_guild_file_locked(guild_id, p.u8string());
        }
    }
}

void SettingsStore::load_guild_file_locked(const std::string& guild_id, const std::string& file_path) {
    std::ifstream in(file_path, std::ios::binary);
    if (!in.is_open()) {
        return;
    }

    GuildSettings gs;
    ReactionMessage* current_msg = nullptr;
    bool read_first_line = false;
    std::string current_section = "reaction roles";

    std::string line;
    while (std::getline(in, line)) {
        std::string t = trim_s(line);
        if (!read_first_line) {
            read_first_line = true;
            if (!t.empty() && t != "reaction roles:" &&
                t.rfind("Message-", 0) != 0 && t.rfind("Channel-", 0) != 0 && t.rfind("tie-emoji:", 0) != 0) {
                gs.guild_name = t;
                continue;
            }
        }

        if (t.empty()) {
            continue;
        }

        // Section header line (e.g. "reaction roles:")
        if (t.back() == ':' && t.rfind("tie-emoji:", 0) != 0 &&
            t.rfind("Message-", 0) != 0 && t.rfind("Channel-", 0) != 0) {
            current_section = trim_s(t.substr(0, t.size() - 1));
            current_msg = nullptr;
            continue;
        }

        if (current_section == "reaction roles") {
            if (t.rfind("Message-", 0) == 0) {
                const std::string msg_id = trim_s(t.substr(8));
                if (!msg_id.empty()) {
                    ReactionMessage rm;
                    rm.id = msg_id;
                    gs.reaction_messages.push_back(std::move(rm));
                    current_msg = &gs.reaction_messages.back();
                } else {
                    current_msg = nullptr;
                }
            } else if (t.rfind("Channel-", 0) == 0 && current_msg != nullptr) {
                const std::string ch_id = trim_s(t.substr(8));
                if (!ch_id.empty()) {
                    current_msg->channel_id = ch_id;
                }
            } else if (t.rfind("tie-emoji:", 0) == 0 && current_msg != nullptr) {
                const size_t role_pos = t.rfind("-role:");
                if (role_pos != std::string::npos && role_pos > 10 && role_pos + 6 < t.size()) {
                    const std::string emoji_key = trim_s(t.substr(10, role_pos - 10));
                    const std::string role_id = trim_s(t.substr(role_pos + 6));
                    if (!emoji_key.empty() && !role_id.empty()) {
                        current_msg->role_ties[emoji_key] = role_id;
                    }
                }
            }
        }
    }

    map_[guild_id] = std::move(gs);
}

void SettingsStore::migrate_legacy_ini_locked() {
    std::error_code ec;
    const auto dir_path = std::filesystem::u8path(settings_dir_);
    const auto legacy_path = dir_path.parent_path() / "guild_settings.ini";
    if (!std::filesystem::exists(legacy_path, ec) || !std::filesystem::is_regular_file(legacy_path, ec)) {
        return;
    }

    std::ifstream in(legacy_path, std::ios::binary);
    if (!in.is_open()) {
        return;
    }

    std::unordered_map<std::string, std::vector<ReactionMessage>> legacy_msgs;
    std::unordered_map<
        std::string,
        std::unordered_map<std::string, std::unordered_map<std::string, std::string>>> legacy_ties;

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
        const size_t eq = t.find('=');
        if (eq == std::string::npos) {
            continue;
        }
        const std::string key = trim_s(t.substr(0, eq));
        const std::string val = trim_s(t.substr(eq + 1));

        if (key == "ReactionMessages") {
            size_t pos = 0;
            while (pos < val.size()) {
                size_t comma = val.find(',', pos);
                std::string item = trim_s(comma == std::string::npos ? val.substr(pos) : val.substr(pos, comma - pos));
                if (!item.empty()) {
                    ReactionMessage rm;
                    size_t colon = item.find(':');
                    if (colon != std::string::npos) {
                        rm.channel_id = trim_s(item.substr(0, colon));
                        rm.id = trim_s(item.substr(colon + 1));
                    } else {
                        rm.id = item;
                    }
                    if (!rm.id.empty()) {
                        legacy_msgs[current_guild].push_back(std::move(rm));
                    }
                }
                if (comma == std::string::npos) {
                    break;
                }
                pos = comma + 1;
            }
        } else if (key.rfind("Tie_", 0) == 0 && !val.empty()) {
            const std::string rest = key.substr(4);
            const size_t sep = rest.find('_');
            if (sep != std::string::npos && sep > 0 && sep + 1 < rest.size()) {
                const std::string msg_id = rest.substr(0, sep);
                const std::string emoji_key = rest.substr(sep + 1);
                legacy_ties[current_guild][msg_id][emoji_key] = val;
            }
        }
    }
    in.close();

    bool all_flushed = true;
    for (auto& [guild_id, msgs] : legacy_msgs) {
        auto& gs = map_[guild_id];
        for (auto& lmsg : msgs) {
            // Attach any legacy ties for this message
            if (auto git = legacy_ties.find(guild_id); git != legacy_ties.end()) {
                if (auto mit = git->second.find(lmsg.id); mit != git->second.end()) {
                    for (const auto& [ek, rid] : mit->second) {
                        lmsg.role_ties[ek] = rid;
                    }
                }
            }

            // Merge into existing guild settings without duplicating message IDs
            ReactionMessage* existing = nullptr;
            for (auto& em : gs.reaction_messages) {
                if (em.id == lmsg.id) {
                    existing = &em;
                    break;
                }
            }
            if (existing == nullptr) {
                gs.reaction_messages.push_back(std::move(lmsg));
            } else {
                if (existing->channel_id.empty() && !lmsg.channel_id.empty()) {
                    existing->channel_id = lmsg.channel_id;
                }
                for (const auto& [ek, rid] : lmsg.role_ties) {
                    if (existing->role_ties.find(ek) == existing->role_ties.end()) {
                        existing->role_ties[ek] = rid;
                    }
                }
            }
        }
        if (!flush_guild_locked(guild_id)) {
            all_flushed = false;
        }
    }

    if (all_flushed) {
        std::filesystem::remove(legacy_path, ec);
    }
}

bool SettingsStore::flush_guild_locked(const std::string& guild_id) {
    std::error_code ec;
    const auto dir_path = std::filesystem::u8path(settings_dir_);
    std::filesystem::create_directories(dir_path, ec);

    const auto file_path = dir_path / (guild_id + ".ini");
    std::ofstream out(file_path, std::ios::binary | std::ios::trunc);
    if (!out.is_open()) {
        return false;
    }

    const auto& gs = map_[guild_id];
    const std::string header_name = gs.guild_name.empty() ? guild_id : gs.guild_name;
    out << header_name << "\n\n"
        << "reaction roles:\n";

    for (size_t i = 0; i < gs.reaction_messages.size(); ++i) {
        const auto& m = gs.reaction_messages[i];
        out << "Message-" << m.id << "\n";
        if (!m.channel_id.empty()) {
            out << "Channel-" << m.channel_id << "\n";
        }
        for (const auto& [emoji_key, role_id] : m.role_ties) {
            if (!emoji_key.empty() && !role_id.empty()) {
                out << "tie-emoji:" << emoji_key << "-role:" << role_id << "\n";
            }
        }
        if (i + 1 < gs.reaction_messages.size()) {
            out << "\n";
        }
    }

    return out.good();
}

} // namespace brimstone::bot
