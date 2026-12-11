#pragma once

#include <cctype>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace brimstone::bot::json {

inline std::string escape(const std::string& s) {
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
        ++val_pos;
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

inline std::optional<bool> get_bool(const std::string& json, const std::string& key) {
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
        if (json.compare(val_pos, 4, "true") == 0) {
            return true;
        }
        if (json.compare(val_pos, 5, "false") == 0) {
            return false;
        }
        pos = val_pos;
    }
    return std::nullopt;
}

// Splits a top-level JSON array of objects into individual object JSON substrings.
inline std::vector<std::string> split_object_array(const std::string& json) {
    std::vector<std::string> objects;
    bool in_string = false;
    bool escaped = false;
    int brace_depth = 0;
    size_t obj_start = std::string::npos;

    for (size_t i = 0; i < json.size(); ++i) {
        char c = json[i];
        if (in_string) {
            if (escaped) {
                escaped = false;
            } else if (c == '\\') {
                escaped = true;
            } else if (c == '"') {
                in_string = false;
            }
            continue;
        }

        if (c == '"') {
            in_string = true;
            continue;
        }
        if (c == '{') {
            if (brace_depth == 0) {
                obj_start = i;
            }
            ++brace_depth;
        } else if (c == '}') {
            if (brace_depth > 0) {
                --brace_depth;
                if (brace_depth == 0 && obj_start != std::string::npos) {
                    objects.push_back(json.substr(obj_start, i - obj_start + 1));
                    obj_start = std::string::npos;
                }
            }
        }
    }
    return objects;
}

// Extracts the raw JSON substring for a nested object value matching `key`.
inline std::optional<std::string> get_object(const std::string& json, const std::string& key) {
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
        if (json[val_pos] != '{') {
            pos = val_pos;
            continue;
        }
        bool in_string = false;
        bool escaped = false;
        int depth = 0;
        for (size_t i = val_pos; i < json.size(); ++i) {
            char c = json[i];
            if (in_string) {
                if (escaped) {
                    escaped = false;
                } else if (c == '\\') {
                    escaped = true;
                } else if (c == '"') {
                    in_string = false;
                }
                continue;
            }
            if (c == '"') {
                in_string = true;
            } else if (c == '{') {
                ++depth;
            } else if (c == '}') {
                --depth;
                if (depth == 0) {
                    return json.substr(val_pos, i - val_pos + 1);
                }
            }
        }
        return std::nullopt;
    }
    return std::nullopt;
}

} // namespace brimstone::bot::json
