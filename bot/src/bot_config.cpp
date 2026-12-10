#include "bot_config.hpp"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <fstream>

namespace brimstone::bot {

namespace {

std::string trim(const std::string& s) {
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

std::string to_lower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return s;
}

std::string get_env(const char* name) {
    const char* val = std::getenv(name);
    return val ? std::string(val) : std::string{};
}

} // namespace

WebConfig load_web_config(const std::string& ini_path) {
    WebConfig cfg;

    std::ifstream in(ini_path, std::ios::binary);
    if (in.is_open()) {
        std::string section;
        std::string line;
        while (std::getline(in, line)) {
            std::string t = trim(line);
            if (t.empty() || t[0] == ';' || t[0] == '#') {
                continue;
            }
            if (t.front() == '[' && t.back() == ']') {
                section = to_lower(trim(t.substr(1, t.size() - 2)));
                continue;
            }
            size_t eq = t.find('=');
            if (eq == std::string::npos) {
                continue;
            }
            std::string key = to_lower(trim(t.substr(0, eq)));
            std::string val = trim(t.substr(eq + 1));

            if (section == "discord") {
                if (key == "bottoken" || key == "token") {
                    cfg.bot_token = val;
                }
            } else if (section == "web") {
                if (key == "port" && !val.empty()) {
                    try {
                        int p = std::stoi(val);
                        if (p > 0 && p <= 65535) {
                            cfg.port = static_cast<uint16_t>(p);
                        }
                    } catch (...) {}
                }
            }
        }
    }

    if (auto v = get_env("DISCORD_TOKEN"); !v.empty()) {
        cfg.bot_token = v;
    }
    if (auto v = get_env("BRIMSTONE_WEB_PORT"); !v.empty()) {
        try {
            int p = std::stoi(v);
            if (p > 0 && p <= 65535) {
                cfg.port = static_cast<uint16_t>(p);
            }
        } catch (...) {}
    }

    return cfg;
}

} // namespace brimstone::bot
