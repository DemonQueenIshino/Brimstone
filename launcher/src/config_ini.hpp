#pragma once

#include <string>

namespace brimstone {

struct BotConfig {
    std::string bot_token;
    std::string application_id;
    std::string bot_executable; // Optional: external bot binary to launch when connected

    bool has_token() const noexcept {
        return !bot_token.empty();
    }

    bool operator==(const BotConfig& other) const noexcept {
        return bot_token == other.bot_token &&
               application_id == other.application_id &&
               bot_executable == other.bot_executable;
    }

    bool operator!=(const BotConfig& other) const noexcept {
        return !(*this == other);
    }
};

// Loads configuration from an INI file. Returns empty BotConfig if file does not exist.
BotConfig load_ini(const std::string& path);

// Saves configuration to an INI file.
// Returns true on success, false on I/O failure.
bool save_ini(const std::string& path, const BotConfig& config);

// Updates the INI file ONLY when `token_is_valid` is true AND the new credentials
// differ from `existing` (or the file does not exist yet).
// Returns true if the file was written, false if skipped or failed.
bool save_ini_if_valid_and_changed(
    const std::string& path,
    const BotConfig& existing,
    const BotConfig& updated,
    bool token_is_valid,
    bool file_exists);

// Trims leading and trailing whitespace (spaces, tabs, CR, LF).
std::string trim_whitespace(const std::string& s);

} // namespace brimstone
