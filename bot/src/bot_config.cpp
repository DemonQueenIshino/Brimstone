#include "bot_config.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <algorithm>
#include <cctype>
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

std::string unquote(std::string val) {
    if (val.size() >= 2 &&
        ((val.front() == '"' && val.back() == '"') ||
         (val.front() == '\'' && val.back() == '\''))) {
        return val.substr(1, val.size() - 2);
    }
    return val;
}

std::string to_lower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return s;
}

std::string get_env_utf8(const wchar_t* name) {
    wchar_t buf[512]{};
    DWORD len = GetEnvironmentVariableW(name, buf, 512);
    if (len == 0 || len >= 512) {
        return {};
    }
    int utf8_len = WideCharToMultiByte(CP_UTF8, 0, buf, static_cast<int>(len), nullptr, 0, nullptr, nullptr);
    if (utf8_len <= 0) {
        return {};
    }
    std::string out(static_cast<size_t>(utf8_len), '\0');
    WideCharToMultiByte(CP_UTF8, 0, buf, static_cast<int>(len), out.data(), utf8_len, nullptr, nullptr);
    return out;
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
            std::string val = unquote(trim(t.substr(eq + 1)));

            if (section == "discord") {
                if (key == "bottoken" || key == "token") {
                    cfg.bot_token = val;
                } else if (key == "applicationid" || key == "clientid") {
                    cfg.application_id = val;
                } else if (key == "clientsecret" || key == "oauthclientsecret") {
                    cfg.oauth_client_secret = val;
                }
            } else if (section == "web") {
                if (key == "port" && !val.empty()) {
                    try {
                        int p = std::stoi(val);
                        if (p > 0 && p <= 65535) {
                            cfg.port = static_cast<uint16_t>(p);
                        }
                    } catch (...) {}
                } else if (key == "remoteenabled" && !val.empty()) {
                    std::string lv = to_lower(val);
                    if (lv == "0" || lv == "false" || lv == "no" || lv == "off") {
                        cfg.remote_enabled = false;
                    } else if (lv == "1" || lv == "true" || lv == "yes" || lv == "on") {
                        cfg.remote_enabled = true;
                    }
                } else if (key == "remoteport" && !val.empty()) {
                    try {
                        int p = std::stoi(val);
                        if (p == 0) {
                            cfg.remote_enabled = false;
                        } else if (p > 0 && p <= 65535) {
                            cfg.remote_port = static_cast<uint16_t>(p);
                        }
                    } catch (...) {}
                } else if (key == "remotebind" && !val.empty()) {
                    cfg.remote_bind = val;
                } else if (key == "publicurl" || key == "remoteurl" || key == "domain") {
                    cfg.remote_public_url = val;
                } else if (key == "redirecturi") {
                    cfg.remote_redirect_uri = val;
                } else if (key == "clientsecret") {
                    cfg.oauth_client_secret = val;
                }
            }
        }
    }

    if (auto v = get_env_utf8(L"DISCORD_TOKEN"); !v.empty()) {
        cfg.bot_token = v;
    }
    if (auto v = get_env_utf8(L"BRIMSTONE_APP_ID"); !v.empty()) {
        cfg.application_id = v;
    } else if (auto v2 = get_env_utf8(L"DISCORD_APP_ID"); !v2.empty()) {
        cfg.application_id = v2;
    }
    if (auto v = get_env_utf8(L"DISCORD_CLIENT_SECRET"); !v.empty()) {
        cfg.oauth_client_secret = v;
    }
    if (auto v = get_env_utf8(L"BRIMSTONE_WEB_PORT"); !v.empty()) {
        try {
            int p = std::stoi(v);
            if (p > 0 && p <= 65535) {
                cfg.port = static_cast<uint16_t>(p);
            }
        } catch (...) {}
    }
    if (auto v = get_env_utf8(L"BRIMSTONE_REMOTE_PORT"); !v.empty()) {
        try {
            int p = std::stoi(v);
            if (p == 0) {
                cfg.remote_enabled = false;
            } else if (p > 0 && p <= 65535) {
                cfg.remote_port = static_cast<uint16_t>(p);
                cfg.remote_enabled = true;
            }
        } catch (...) {}
    }
    if (auto v = get_env_utf8(L"BRIMSTONE_REMOTE_BIND"); !v.empty()) {
        cfg.remote_bind = v;
    }
    if (auto v = get_env_utf8(L"BRIMSTONE_PUBLIC_URL"); !v.empty()) {
        cfg.remote_public_url = v;
    }
    if (auto v = get_env_utf8(L"BRIMSTONE_REDIRECT_URI"); !v.empty()) {
        cfg.remote_redirect_uri = v;
    }

    return cfg;
}

} // namespace brimstone::bot
