#pragma once

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <sstream>
#include <string>
#include <unordered_map>

namespace brimstone::bot::http {

inline std::string to_lower_ascii(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return s;
}

inline std::string trim_ascii(const std::string& s) {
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

inline std::string url_encode(const std::string& value) {
    std::string encoded;
    encoded.reserve(value.size() * 3);
    for (unsigned char c : value) {
        if ((c >= 'A' && c <= 'Z') ||
            (c >= 'a' && c <= 'z') ||
            (c >= '0' && c <= '9') ||
            c == '-' || c == '_' || c == '.' || c == '~') {
            encoded += static_cast<char>(c);
        } else {
            char hex[4];
            std::snprintf(hex, sizeof(hex), "%%%02X", c);
            encoded += hex;
        }
    }
    return encoded;
}

inline std::string url_decode(const std::string& value) {
    auto hex_val = [](char ch) -> int {
        if (ch >= '0' && ch <= '9') return ch - '0';
        if (ch >= 'a' && ch <= 'f') return ch - 'a' + 10;
        if (ch >= 'A' && ch <= 'F') return ch - 'A' + 10;
        return -1;
    };

    std::string out;
    out.reserve(value.size());
    for (size_t i = 0; i < value.size(); ++i) {
        char c = value[i];
        if (c == '+') {
            out += ' ';
        } else if (c == '%' && i + 2 < value.size()) {
            int hi = hex_val(value[i + 1]);
            int lo = hex_val(value[i + 2]);
            if (hi >= 0 && lo >= 0) {
                out += static_cast<char>((hi << 4) | lo);
                i += 2;
            } else {
                out += c;
            }
        } else {
            out += c;
        }
    }
    return out;
}

inline std::unordered_map<std::string, std::string> parse_query_params(const std::string& query) {
    std::unordered_map<std::string, std::string> params;
    size_t pos = 0;
    if (!query.empty() && query[0] == '?') {
        pos = 1;
    }
    while (pos < query.size()) {
        size_t amp = query.find('&', pos);
        if (amp == std::string::npos) {
            amp = query.size();
        }
        std::string pair = query.substr(pos, amp - pos);
        if (!pair.empty()) {
            size_t eq = pair.find('=');
            if (eq == std::string::npos) {
                params[url_decode(pair)] = "";
            } else {
                params[url_decode(pair.substr(0, eq))] = url_decode(pair.substr(eq + 1));
            }
        }
        pos = amp + 1;
    }
    return params;
}

inline std::unordered_map<std::string, std::string> parse_headers(const std::string& header_block) {
    std::unordered_map<std::string, std::string> headers;
    std::istringstream stream(header_block);
    std::string line;

    // Skip HTTP request line
    if (!std::getline(stream, line)) {
        return headers;
    }

    while (std::getline(stream, line)) {
        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }
        if (line.empty()) {
            continue;
        }
        size_t colon = line.find(':');
        if (colon == std::string::npos) {
            continue;
        }
        std::string name = to_lower_ascii(trim_ascii(line.substr(0, colon)));
        std::string value = trim_ascii(line.substr(colon + 1));
        if (name.empty()) {
            continue;
        }
        if (name == "cookie") {
            auto it = headers.find("cookie");
            if (it != headers.end() && !it->second.empty()) {
                it->second += "; " + value;
            } else {
                headers[name] = value;
            }
        } else {
            headers[name] = value;
        }
    }
    return headers;
}

inline std::unordered_map<std::string, std::string> parse_cookies(const std::string& cookie_header) {
    std::unordered_map<std::string, std::string> cookies;
    size_t pos = 0;
    while (pos < cookie_header.size()) {
        size_t semi = cookie_header.find(';', pos);
        if (semi == std::string::npos) {
            semi = cookie_header.size();
        }
        std::string part = trim_ascii(cookie_header.substr(pos, semi - pos));
        if (!part.empty()) {
            size_t eq = part.find('=');
            if (eq != std::string::npos) {
                std::string k = trim_ascii(part.substr(0, eq));
                std::string v = trim_ascii(part.substr(eq + 1));
                if (!k.empty()) {
                    cookies[std::move(k)] = std::move(v);
                }
            }
        }
        pos = semi + 1;
    }
    return cookies;
}

inline std::string sanitize_return_path(const std::string& next_param) {
    if (next_param.empty() || next_param[0] != '/') {
        return "/";
    }
    if (next_param.size() >= 2 && next_param[1] == '/') {
        return "/";
    }
    for (unsigned char c : next_param) {
        if (c < 0x20 || c == '\\' || c == 0x7F) {
            return "/";
        }
    }
    return next_param;
}

inline std::string normalize_configured_url(std::string url) {
    url = trim_ascii(url);
    while (!url.empty() && url.back() == '/') {
        url.pop_back();
    }
    if (url.empty()) {
        return {};
    }
    const std::string lower = to_lower_ascii(url);
    if (lower.rfind("http://", 0) != 0 && lower.rfind("https://", 0) != 0) {
        url = "https://" + url;
    }
    return url;
}

namespace detail {

inline std::string sanitize_host_chars(const std::string& raw) {
    std::string out;
    out.reserve(raw.size());
    for (unsigned char c : raw) {
        if ((c >= 'A' && c <= 'Z') ||
            (c >= 'a' && c <= 'z') ||
            (c >= '0' && c <= '9') ||
            c == '.' || c == '_' || c == ':' || c == '-' || c == '[' || c == ']') {
            out += static_cast<char>(c);
        }
    }
    return out;
}

inline bool is_loopback_host(const std::string& host_val) {
    std::string h = to_lower_ascii(trim_ascii(host_val));
    if (h.empty()) {
        return true;
    }
    if (h.front() == '[') {
        return h == "[::1]" || h.rfind("[::1]:", 0) == 0;
    }
    size_t colon = h.find(':');
    if (colon != std::string::npos) {
        h = h.substr(0, colon);
    }
    return h == "localhost" || h == "127.0.0.1";
}

inline std::string extract_origin_host_from_referer(const std::string& referer) {
    std::string r = trim_ascii(referer);
    std::string lower = to_lower_ascii(r);
    size_t start = 0;
    if (lower.rfind("https://", 0) == 0) {
        start = 8;
    } else if (lower.rfind("http://", 0) == 0) {
        start = 7;
    } else {
        return {};
    }
    size_t end = r.find_first_of("/?#", start);
    if (end == std::string::npos) {
        end = r.size();
    }
    return sanitize_host_chars(r.substr(start, end - start));
}

} // namespace detail

inline std::string detect_public_origin(
    const std::unordered_map<std::string, std::string>& headers,
    const std::string& configured_public_url,
    uint16_t fallback_port) {
    std::string configured = normalize_configured_url(configured_public_url);
    if (!configured.empty()) {
        return configured;
    }

    auto get_hdr = [&](const std::string& name) -> std::string {
        auto it = headers.find(name);
        return (it != headers.end()) ? it->second : std::string{};
    };

    auto first_comma_token = [](const std::string& val) -> std::string {
        size_t comma = val.find(',');
        return trim_ascii(comma == std::string::npos ? val : val.substr(0, comma));
    };

    std::string referer = get_hdr("referer");
    std::string raw_host = first_comma_token(get_hdr("x-forwarded-host"));
    if (raw_host.empty()) {
        raw_host = trim_ascii(get_hdr("host"));
    }

    std::string host = detail::sanitize_host_chars(raw_host);
    if (host.empty() || detail::is_loopback_host(host)) {
        std::string ref_host = detail::extract_origin_host_from_referer(referer);
        if (!ref_host.empty()) {
            host = std::move(ref_host);
        }
    }
    if (host.empty()) {
        host = "localhost:" + std::to_string(fallback_port);
    }

    std::string scheme = "http";
    std::string fwd_proto = to_lower_ascii(first_comma_token(get_hdr("x-forwarded-proto")));
    if (fwd_proto == "https" || fwd_proto == "http") {
        scheme = fwd_proto;
    } else {
        std::string cf_visitor = to_lower_ascii(get_hdr("cf-visitor"));
        std::string fwd_ssl = to_lower_ascii(trim_ascii(get_hdr("x-forwarded-ssl")));
        if (cf_visitor.find("https") != std::string::npos || fwd_ssl == "on") {
            scheme = "https";
        } else if (to_lower_ascii(trim_ascii(referer)).rfind("https://", 0) == 0) {
            scheme = "https";
        }
    }

    return scheme + "://" + host;
}

inline bool has_discord_admin_permission(
    bool is_owner,
    const std::string& permissions_str,
    int64_t permissions_int = 0) {
    constexpr uint64_t kPermAdmin = (1ULL << 3); // 0x8 (ADMINISTRATOR)
    if (is_owner) {
        return true;
    }
    if (!permissions_str.empty()) {
        uint64_t perms = 0;
        for (unsigned char c : permissions_str) {
            if (c < '0' || c > '9') {
                return false;
            }
            const uint64_t digit = static_cast<uint64_t>(c - '0');
            if (perms > (std::numeric_limits<uint64_t>::max() - digit) / 10ULL) {
                return false;
            }
            perms = perms * 10ULL + digit;
        }
        return (perms & kPermAdmin) != 0;
    }
    if (permissions_int > 0) {
        return (static_cast<uint64_t>(permissions_int) & kPermAdmin) != 0;
    }
    return false;
}

} // namespace brimstone::bot::http
