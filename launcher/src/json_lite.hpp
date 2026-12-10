#pragma once

#include <cctype>
#include <cstdint>
#include <optional>
#include <string>

namespace brimstone::json {

inline std::string escape_string(const std::string& s) {
    std::string out;
    out.reserve(s.size() + 8);
    for (unsigned char c : s) {
        switch (c) {
            case '"':  out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\b': out += "\\b"; break;
            case '\f': out += "\\f"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (c < 0x20) {
                    char buf[7];
                    snprintf(buf, sizeof(buf), "\\u%04x", c);
                    out += buf;
                } else {
                    out += static_cast<char>(c);
                }
                break;
        }
    }
    return out;
}

// Extracts a top-level or nested string value for a given key from JSON text.
// Sufficient for Discord REST / Gateway payloads without external dependencies.
inline std::optional<std::string> get_string(const std::string& json, const std::string& key) {
    const std::string needle = "\"" + key + "\"";
    size_t pos = 0;
    while ((pos = json.find(needle, pos)) != std::string::npos) {
        size_t after_key = pos + needle.size();
        while (after_key < json.size() && std::isspace(static_cast<unsigned char>(json[after_key]))) {
            ++after_key;
        }
        if (after_key >= json.size() || json[after_key] != ':') {
            pos = after_key;
            continue;
        }
        size_t val_pos = after_key + 1;
        while (val_pos < json.size() && std::isspace(static_cast<unsigned char>(json[val_pos]))) {
            ++val_pos;
        }
        if (val_pos >= json.size()) {
            return std::nullopt;
        }
        if (json[val_pos] != '"') {
            pos = val_pos;
            continue;
        }
        ++val_pos; // skip opening quote
        std::string result;
        while (val_pos < json.size()) {
            char c = json[val_pos++];
            if (c == '"') {
                return result;
            }
            if (c == '\\' && val_pos < json.size()) {
                char esc = json[val_pos++];
                switch (esc) {
                    case '"':  result += '"'; break;
                    case '\\': result += '\\'; break;
                    case '/':  result += '/'; break;
                    case 'b':  result += '\b'; break;
                    case 'f':  result += '\f'; break;
                    case 'n':  result += '\n'; break;
                    case 'r':  result += '\r'; break;
                    case 't':  result += '\t'; break;
                    default:   result += esc; break;
                }
            } else {
                result += c;
            }
        }
        return std::nullopt;
    }
    return std::nullopt;
}

// Extracts an integer value for a given key from JSON text.
inline std::optional<int64_t> get_int(const std::string& json, const std::string& key) {
    const std::string needle = "\"" + key + "\"";
    size_t pos = 0;
    while ((pos = json.find(needle, pos)) != std::string::npos) {
        size_t after_key = pos + needle.size();
        while (after_key < json.size() && std::isspace(static_cast<unsigned char>(json[after_key]))) {
            ++after_key;
        }
        if (after_key >= json.size() || json[after_key] != ':') {
            pos = after_key;
            continue;
        }
        size_t val_pos = after_key + 1;
        while (val_pos < json.size() && std::isspace(static_cast<unsigned char>(json[val_pos]))) {
            ++val_pos;
        }
        if (val_pos >= json.size()) {
            return std::nullopt;
        }
        if (json[val_pos] == '-' || std::isdigit(static_cast<unsigned char>(json[val_pos]))) {
            size_t end_pos = val_pos;
            if (json[end_pos] == '-') {
                ++end_pos;
            }
            while (end_pos < json.size() && std::isdigit(static_cast<unsigned char>(json[end_pos]))) {
                ++end_pos;
            }
            try {
                return std::stoll(json.substr(val_pos, end_pos - val_pos));
            } catch (...) {
                return std::nullopt;
            }
        }
        pos = val_pos;
    }
    return std::nullopt;
}

} // namespace brimstone::json
