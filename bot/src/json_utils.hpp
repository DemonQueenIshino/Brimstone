#pragma once

#include <cctype>
#include <cstdint>
#include <cstdio>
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
                    std::snprintf(buf, sizeof(buf), "\\u%04x", c);
                    out += buf;
                } else {
                    out += static_cast<char>(c);
                }
                break;
        }
    }
    return out;
}

namespace detail {

inline void append_utf8(std::string& out, uint32_t cp) {
    if (cp <= 0x7F) {
        out += static_cast<char>(cp);
    } else if (cp <= 0x7FF) {
        out += static_cast<char>(0xC0 | ((cp >> 6) & 0x1F));
        out += static_cast<char>(0x80 | (cp & 0x3F));
    } else if (cp <= 0xFFFF) {
        out += static_cast<char>(0xE0 | ((cp >> 12) & 0x0F));
        out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
        out += static_cast<char>(0x80 | (cp & 0x3F));
    } else if (cp <= 0x10FFFF) {
        out += static_cast<char>(0xF0 | ((cp >> 18) & 0x07));
        out += static_cast<char>(0x80 | ((cp >> 12) & 0x3F));
        out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
        out += static_cast<char>(0x80 | (cp & 0x3F));
    }
}

inline bool parse_hex4(const std::string& s, size_t pos, uint32_t& out) {
    if (pos + 4 > s.size()) {
        return false;
    }
    uint32_t val = 0;
    for (size_t i = 0; i < 4; ++i) {
        unsigned char c = static_cast<unsigned char>(s[pos + i]);
        val <<= 4;
        if (c >= '0' && c <= '9') {
            val |= static_cast<uint32_t>(c - '0');
        } else if (c >= 'a' && c <= 'f') {
            val |= static_cast<uint32_t>(c - 'a' + 10);
        } else if (c >= 'A' && c <= 'F') {
            val |= static_cast<uint32_t>(c - 'A' + 10);
        } else {
            return false;
        }
    }
    out = val;
    return true;
}

inline std::optional<std::string> parse_string_token(const std::string& json, size_t& pos) {
    if (pos >= json.size() || json[pos] != '"') {
        return std::nullopt;
    }
    ++pos;
    std::string result;
    while (pos < json.size()) {
        char c = json[pos++];
        if (c == '"') {
            return result;
        }
        if (c == '\\') {
            if (pos >= json.size()) {
                return std::nullopt;
            }
            char esc = json[pos++];
            switch (esc) {
                case '"':  result += '"'; break;
                case '\\': result += '\\'; break;
                case '/':  result += '/'; break;
                case 'b':  result += '\b'; break;
                case 'f':  result += '\f'; break;
                case 'n':  result += '\n'; break;
                case 'r':  result += '\r'; break;
                case 't':  result += '\t'; break;
                case 'u': {
                    uint32_t u1 = 0;
                    if (parse_hex4(json, pos, u1)) {
                        pos += 4;
                        if (u1 >= 0xD800 && u1 <= 0xDBFF && pos + 6 <= json.size() &&
                            json[pos] == '\\' && json[pos + 1] == 'u') {
                            uint32_t u2 = 0;
                            if (parse_hex4(json, pos + 2, u2) && u2 >= 0xDC00 && u2 <= 0xDFFF) {
                                pos += 6;
                                uint32_t cp = 0x10000 + (((u1 - 0xD800) << 10) | (u2 - 0xDC00));
                                append_utf8(result, cp);
                                break;
                            }
                        }
                        append_utf8(result, u1);
                    }
                    break;
                }
                default:
                    result += esc;
                    break;
            }
        } else {
            result += c;
        }
    }
    return std::nullopt;
}

inline void skip_ws(const std::string& json, size_t& pos) {
    while (pos < json.size() && std::isspace(static_cast<unsigned char>(json[pos]))) {
        ++pos;
    }
}

inline bool skip_value(const std::string& json, size_t& pos) {
    skip_ws(json, pos);
    if (pos >= json.size()) {
        return false;
    }
    char c = json[pos];
    if (c == '"') {
        return parse_string_token(json, pos).has_value();
    }
    if (c == '{' || c == '[') {
        int brace_depth = 0;
        int bracket_depth = 0;
        while (pos < json.size()) {
            char ch = json[pos];
            if (ch == '"') {
                if (!parse_string_token(json, pos).has_value()) {
                    return false;
                }
                continue;
            }
            if (ch == '{') {
                ++brace_depth;
            } else if (ch == '}') {
                --brace_depth;
            } else if (ch == '[') {
                ++bracket_depth;
            } else if (ch == ']') {
                --bracket_depth;
            }
            ++pos;
            if (brace_depth == 0 && bracket_depth == 0) {
                return true;
            }
        }
        return false;
    }
    while (pos < json.size()) {
        unsigned char ch = static_cast<unsigned char>(json[pos]);
        if (std::isspace(ch) || ch == ',' || ch == '}' || ch == ']') {
            break;
        }
        ++pos;
    }
    return true;
}

inline std::optional<size_t> find_top_level_key(const std::string& json, const std::string& key) {
    size_t pos = 0;
    skip_ws(json, pos);
    if (pos >= json.size() || json[pos] != '{') {
        return std::nullopt;
    }
    ++pos;

    while (pos < json.size()) {
        skip_ws(json, pos);
        if (pos >= json.size() || json[pos] == '}') {
            return std::nullopt;
        }
        auto parsed_key = parse_string_token(json, pos);
        if (!parsed_key) {
            return std::nullopt;
        }
        skip_ws(json, pos);
        if (pos >= json.size() || json[pos] != ':') {
            return std::nullopt;
        }
        ++pos;
        skip_ws(json, pos);
        if (pos >= json.size()) {
            return std::nullopt;
        }
        if (*parsed_key == key) {
            return pos;
        }
        if (!skip_value(json, pos)) {
            return std::nullopt;
        }
        skip_ws(json, pos);
        if (pos < json.size() && json[pos] == ',') {
            ++pos;
        } else {
            break;
        }
    }
    return std::nullopt;
}

} // namespace detail

// Extracts a top-level string value matching `key` from a JSON object.
inline std::optional<std::string> get_string(const std::string& json, const std::string& key) {
    auto val_pos = detail::find_top_level_key(json, key);
    if (!val_pos || *val_pos >= json.size() || json[*val_pos] != '"') {
        return std::nullopt;
    }
    size_t p = *val_pos;
    return detail::parse_string_token(json, p);
}

// Extracts a top-level integer value matching `key` from a JSON object.
inline std::optional<int64_t> get_int(const std::string& json, const std::string& key) {
    auto val_pos = detail::find_top_level_key(json, key);
    if (!val_pos || *val_pos >= json.size()) {
        return std::nullopt;
    }
    size_t p = *val_pos;
    if (json[p] != '-' && !std::isdigit(static_cast<unsigned char>(json[p]))) {
        return std::nullopt;
    }
    size_t end_pos = p + (json[p] == '-' ? 1 : 0);
    while (end_pos < json.size() && std::isdigit(static_cast<unsigned char>(json[end_pos]))) {
        ++end_pos;
    }
    try {
        return std::stoll(json.substr(p, end_pos - p));
    } catch (...) {
        return std::nullopt;
    }
}

// Extracts a top-level numeric (floating-point or integer) value matching `key` from a JSON object.
inline std::optional<double> get_double(const std::string& json, const std::string& key) {
    auto val_pos = detail::find_top_level_key(json, key);
    if (!val_pos || *val_pos >= json.size()) {
        return std::nullopt;
    }
    size_t p = *val_pos;
    if (json[p] != '-' && !std::isdigit(static_cast<unsigned char>(json[p]))) {
        return std::nullopt;
    }
    size_t end_pos = p;
    if (json[end_pos] == '-') {
        ++end_pos;
    }
    size_t int_start = end_pos;
    while (end_pos < json.size() && std::isdigit(static_cast<unsigned char>(json[end_pos]))) {
        ++end_pos;
    }
    if (end_pos == int_start) {
        return std::nullopt;
    }
    if (end_pos < json.size() && json[end_pos] == '.') {
        ++end_pos;
        size_t frac_start = end_pos;
        while (end_pos < json.size() && std::isdigit(static_cast<unsigned char>(json[end_pos]))) {
            ++end_pos;
        }
        if (end_pos == frac_start) {
            return std::nullopt;
        }
    }
    if (end_pos < json.size() && (json[end_pos] == 'e' || json[end_pos] == 'E')) {
        ++end_pos;
        if (end_pos < json.size() && (json[end_pos] == '+' || json[end_pos] == '-')) {
            ++end_pos;
        }
        size_t exp_start = end_pos;
        while (end_pos < json.size() && std::isdigit(static_cast<unsigned char>(json[end_pos]))) {
            ++end_pos;
        }
        if (end_pos == exp_start) {
            return std::nullopt;
        }
    }
    try {
        return std::stod(json.substr(p, end_pos - p));
    } catch (...) {
        return std::nullopt;
    }
}

// Extracts a top-level boolean value matching `key` from a JSON object.
inline std::optional<bool> get_bool(const std::string& json, const std::string& key) {
    auto val_pos = detail::find_top_level_key(json, key);
    if (!val_pos || *val_pos >= json.size()) {
        return std::nullopt;
    }
    if (json.compare(*val_pos, 4, "true") == 0) {
        return true;
    }
    if (json.compare(*val_pos, 5, "false") == 0) {
        return false;
    }
    return std::nullopt;
}

// Extracts the raw JSON substring for a top-level nested object value matching `key`.
inline std::optional<std::string> get_object(const std::string& json, const std::string& key) {
    auto val_pos = detail::find_top_level_key(json, key);
    if (!val_pos || *val_pos >= json.size() || json[*val_pos] != '{') {
        return std::nullopt;
    }
    size_t p = *val_pos;
    if (!detail::skip_value(json, p)) {
        return std::nullopt;
    }
    return json.substr(*val_pos, p - *val_pos);
}

// Splits a top-level JSON array of objects into individual object JSON substrings.
inline std::vector<std::string> split_object_array(const std::string& json) {
    std::vector<std::string> objects;
    size_t pos = 0;
    detail::skip_ws(json, pos);
    if (pos >= json.size() || json[pos] != '[') {
        return objects;
    }
    ++pos;

    while (pos < json.size()) {
        detail::skip_ws(json, pos);
        if (pos >= json.size() || json[pos] == ']') {
            break;
        }
        size_t elem_start = pos;
        bool is_obj = (json[pos] == '{');
        if (!detail::skip_value(json, pos)) {
            break;
        }
        if (is_obj) {
            objects.push_back(json.substr(elem_start, pos - elem_start));
        }
        detail::skip_ws(json, pos);
        if (pos < json.size() && json[pos] == ',') {
            ++pos;
        } else {
            break;
        }
    }
    return objects;
}

// Extracts a top-level array of strings matching `key` (non-string elements are skipped).
inline std::optional<std::vector<std::string>> get_string_array(const std::string& json, const std::string& key) {
    auto val_pos = detail::find_top_level_key(json, key);
    if (!val_pos || *val_pos >= json.size() || json[*val_pos] != '[') {
        return std::nullopt;
    }
    std::vector<std::string> out;
    size_t pos = *val_pos + 1;
    while (pos < json.size()) {
        detail::skip_ws(json, pos);
        if (pos >= json.size() || json[pos] == ']') {
            break;
        }
        if (json[pos] == '"') {
            auto s = detail::parse_string_token(json, pos);
            if (!s) {
                return std::nullopt;
            }
            out.push_back(std::move(*s));
        } else if (!detail::skip_value(json, pos)) {
            return std::nullopt;
        }
        detail::skip_ws(json, pos);
        if (pos < json.size() && json[pos] == ',') {
            ++pos;
        } else {
            break;
        }
    }
    return out;
}

} // namespace brimstone::bot::json
