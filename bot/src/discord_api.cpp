#include "discord_api.hpp"
#include "http_utils.hpp"
#include "json_utils.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <winhttp.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <iostream>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

namespace brimstone::bot {

namespace {

constexpr wchar_t kDiscordUserAgent[] =
    L"DiscordBot (https://github.com/DemonQueenIshino/Brimstone, 1.0)";

std::wstring utf8_to_wide(const std::string& s) {
    if (s.empty()) {
        return {};
    }
    int len = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    if (len <= 0) {
        return {};
    }
    std::wstring out(static_cast<size_t>(len), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), out.data(), len);
    return out;
}

std::string get_env_str(const wchar_t* name) {
    wchar_t buf[256]{};
    DWORD len = GetEnvironmentVariableW(name, buf, 256);
    if (len == 0 || len >= 256) {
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

struct ScopedHInternet {
    HINTERNET handle = nullptr;
    explicit ScopedHInternet(HINTERNET h = nullptr) : handle(h) {}
    ~ScopedHInternet() {
        if (handle) {
            WinHttpCloseHandle(handle);
        }
    }
    ScopedHInternet(const ScopedHInternet&) = delete;
    ScopedHInternet& operator=(const ScopedHInternet&) = delete;
    operator HINTERNET() const { return handle; }
};

struct HttpResponse {
    int status = 0;
    std::string body;
    std::string error;
    bool transport_failed = false;
    double retry_after_sec = 0.0;
};

class DiscordTlsPool {
public:
    ~DiscordTlsPool() {
        shutdown();
    }

    void touch(const std::string& lease_id, int ttl_seconds) {
        if (lease_id.empty()) {
            return;
        }
        if (ttl_seconds < 5) {
            ttl_seconds = 5;
        }
        if (ttl_seconds > 300) {
            ttl_seconds = 300;
        }

        const auto now = std::chrono::steady_clock::now();
        std::lock_guard<std::mutex> lock(mutex_);
        if (shutting_down_) {
            return;
        }

        prune_expired_locked(now);
        while (leases_.size() >= 256 && leases_.find(lease_id) == leases_.end()) {
            auto oldest = std::min_element(
                leases_.begin(),
                leases_.end(),
                [](const auto& a, const auto& b) {
                    return a.second < b.second;
                });
            if (oldest != leases_.end()) {
                leases_.erase(oldest);
            } else {
                break;
            }
        }

        leases_[lease_id] = now + std::chrono::seconds(ttl_seconds);
        ensure_open_locked();
        if (!reaper_.joinable()) {
            reaper_ = std::thread(&DiscordTlsPool::reaper_loop, this);
        }
        cv_.notify_all();
    }

    void release(const std::string& lease_id) {
        if (lease_id.empty()) {
            return;
        }
        std::lock_guard<std::mutex> lock(mutex_);
        leases_.erase(lease_id);
        if (leases_.empty() && in_flight_ == 0) {
            close_handles_locked();
        }
        cv_.notify_all();
    }

    HINTERNET acquire_connect() {
        std::lock_guard<std::mutex> lock(mutex_);
        if (shutting_down_ || leases_.empty() || !connect_) {
            return nullptr;
        }
        ++in_flight_;
        return connect_;
    }

    void release_connect() {
        std::lock_guard<std::mutex> lock(mutex_);
        if (in_flight_ > 0) {
            --in_flight_;
        }
        if (in_flight_ == 0 && (leases_.empty() || shutting_down_)) {
            close_handles_locked();
        }
    }

    void shutdown() {
        std::thread to_join;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            shutting_down_ = true;
            leases_.clear();
            if (reaper_.joinable()) {
                to_join = std::move(reaper_);
            }
            cv_.notify_all();
        }
        if (to_join.joinable()) {
            to_join.join();
        }
        std::lock_guard<std::mutex> lock(mutex_);
        if (in_flight_ == 0) {
            close_handles_locked();
        }
    }

private:
    void ensure_open_locked() {
        if (session_ && connect_) {
            return;
        }
        close_handles_locked();
        HINTERNET sess = WinHttpOpen(
            kDiscordUserAgent,
            WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
            WINHTTP_NO_PROXY_NAME,
            WINHTTP_NO_PROXY_BYPASS,
            0);
        if (!sess) {
            return;
        }
        WinHttpSetTimeouts(sess, 10000, 10000, 10000, 15000);
        DWORD max_conns = 8;
        WinHttpSetOption(sess, WINHTTP_OPTION_MAX_CONNS_PER_SERVER, &max_conns, sizeof(max_conns));

        HINTERNET conn = WinHttpConnect(sess, L"discord.com", INTERNET_DEFAULT_HTTPS_PORT, 0);
        if (!conn) {
            WinHttpCloseHandle(sess);
            return;
        }
        session_ = sess;
        connect_ = conn;
    }

    void close_handles_locked() {
        if (connect_) {
            WinHttpCloseHandle(connect_);
            connect_ = nullptr;
        }
        if (session_) {
            WinHttpCloseHandle(session_);
            session_ = nullptr;
        }
    }

    void prune_expired_locked(std::chrono::steady_clock::time_point now) {
        for (auto it = leases_.begin(); it != leases_.end();) {
            if (now >= it->second) {
                it = leases_.erase(it);
            } else {
                ++it;
            }
        }
    }

    void reaper_loop() {
        std::unique_lock<std::mutex> lock(mutex_);
        while (!shutting_down_) {
            if (leases_.empty()) {
                cv_.wait(lock, [this]() { return shutting_down_ || !leases_.empty(); });
                continue;
            }
            auto next_exp = leases_.begin()->second;
            for (const auto& [id, exp] : leases_) {
                if (exp < next_exp) {
                    next_exp = exp;
                }
            }
            cv_.wait_until(lock, next_exp);
            if (shutting_down_) {
                break;
            }
            prune_expired_locked(std::chrono::steady_clock::now());
            if (leases_.empty() && in_flight_ == 0) {
                close_handles_locked();
            }
        }
    }

    std::mutex mutex_;
    std::condition_variable cv_;
    HINTERNET session_ = nullptr;
    HINTERNET connect_ = nullptr;
    int in_flight_ = 0;
    bool shutting_down_ = false;
    std::unordered_map<std::string, std::chrono::steady_clock::time_point> leases_;
    std::thread reaper_;
};

DiscordTlsPool g_tls_pool;

struct PooledConnectGuard {
    HINTERNET handle = nullptr;
    explicit PooledConnectGuard(HINTERNET h) : handle(h) {}
    ~PooledConnectGuard() {
        if (handle) {
            g_tls_pool.release_connect();
        }
    }
    PooledConnectGuard(const PooledConnectGuard&) = delete;
    PooledConnectGuard& operator=(const PooledConnectGuard&) = delete;
};

HttpResponse discord_request_on_connect(
    HINTERNET connect,
    const wchar_t* method,
    const wchar_t* path,
    const std::vector<std::wstring>& headers,
    const std::string& body_utf8) {
    HttpResponse resp;

    ScopedHInternet request(WinHttpOpenRequest(
        connect,
        method,
        path,
        nullptr,
        WINHTTP_NO_REFERER,
        WINHTTP_DEFAULT_ACCEPT_TYPES,
        WINHTTP_FLAG_SECURE));
    if (!request) {
        resp.error = "WinHttpOpenRequest failed (" + std::to_string(GetLastError()) + ")";
        resp.transport_failed = true;
        return resp;
    }

    for (const auto& hdr : headers) {
        if (!WinHttpAddRequestHeaders(
                request,
                hdr.c_str(),
                static_cast<DWORD>(hdr.size()),
                WINHTTP_ADDREQ_FLAG_ADD | WINHTTP_ADDREQ_FLAG_REPLACE)) {
            resp.error = "WinHttpAddRequestHeaders failed (" + std::to_string(GetLastError()) + ")";
            return resp;
        }
    }

    LPVOID body_ptr = body_utf8.empty() ? WINHTTP_NO_REQUEST_DATA : const_cast<char*>(body_utf8.data());
    DWORD body_len = static_cast<DWORD>(body_utf8.size());

    if (!WinHttpSendRequest(request, WINHTTP_NO_ADDITIONAL_HEADERS, 0, body_ptr, body_len, body_len, 0) ||
        !WinHttpReceiveResponse(request, nullptr)) {
        resp.error = "Discord API request failed (" + std::to_string(GetLastError()) + ")";
        resp.transport_failed = true;
        return resp;
    }

    DWORD status_code = 0;
    DWORD status_size = sizeof(status_code);
    if (WinHttpQueryHeaders(
            request,
            WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
            WINHTTP_HEADER_NAME_BY_INDEX,
            &status_code,
            &status_size,
            WINHTTP_NO_HEADER_INDEX)) {
        resp.status = static_cast<int>(status_code);
    }

    DWORD available = 0;
    while (WinHttpQueryDataAvailable(request, &available) && available > 0) {
        std::vector<char> buf(available);
        DWORD read = 0;
        if (WinHttpReadData(request, buf.data(), available, &read) && read > 0) {
            resp.body.append(buf.data(), read);
        } else {
            break;
        }
    }

    if (resp.status == 429) {
        double retry_sec = json::get_double(resp.body, "retry_after").value_or(0.0);
        if (retry_sec <= 0.0) {
            auto query_header_double = [&](DWORD info_level, LPCWSTR name) -> double {
                wchar_t hbuf[64]{};
                DWORD hsize = sizeof(hbuf);
                if (WinHttpQueryHeaders(
                        request,
                        info_level,
                        name,
                        hbuf,
                        &hsize,
                        WINHTTP_NO_HEADER_INDEX)) {
                    try {
                        return std::stod(std::wstring(hbuf));
                    } catch (...) {
                        return 0.0;
                    }
                }
                return 0.0;
            };
            retry_sec = query_header_double(WINHTTP_QUERY_CUSTOM, L"X-RateLimit-Reset-After");
            if (retry_sec <= 0.0) {
                retry_sec = query_header_double(WINHTTP_QUERY_RETRY_AFTER, WINHTTP_HEADER_NAME_BY_INDEX);
            }
        }
        if (retry_sec <= 0.0) {
            retry_sec = 1.0;
        }
        resp.retry_after_sec = retry_sec;
    }

    return resp;
}

HttpResponse discord_request(
    const wchar_t* method,
    const wchar_t* path,
    const std::vector<std::wstring>& headers,
    const std::string& body_utf8) {
    constexpr int kMaxAttempts = 4;
    HttpResponse resp;

    for (int attempt = 0; attempt < kMaxAttempts; ++attempt) {
        bool used_pooled = false;
        if (HINTERNET pooled = g_tls_pool.acquire_connect()) {
            used_pooled = true;
            {
                PooledConnectGuard guard(pooled);
                resp = discord_request_on_connect(pooled, method, path, headers, body_utf8);
            }
        }

        if (!used_pooled || resp.transport_failed) {
            // Either no pooled connection is active, or a reused keep-alive socket went stale.
            resp = HttpResponse{};
            ScopedHInternet session(WinHttpOpen(
                kDiscordUserAgent,
                WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                WINHTTP_NO_PROXY_NAME,
                WINHTTP_NO_PROXY_BYPASS,
                0));
            if (!session) {
                resp.error = "WinHttpOpen failed (" + std::to_string(GetLastError()) + ")";
                return resp;
            }

            WinHttpSetTimeouts(session, 10000, 10000, 10000, 15000);

            ScopedHInternet connect(WinHttpConnect(session, L"discord.com", INTERNET_DEFAULT_HTTPS_PORT, 0));
            if (!connect) {
                resp.error = "WinHttpConnect failed (" + std::to_string(GetLastError()) + ")";
                return resp;
            }

            resp = discord_request_on_connect(connect, method, path, headers, body_utf8);
        }

        if (resp.status == 429 && attempt + 1 < kMaxAttempts) {
            double wait_s = (resp.retry_after_sec > 0.0) ? resp.retry_after_sec : 1.0;
            if (wait_s < 0.25) {
                wait_s = 0.25;
            }
            if (wait_s > 15.0) {
                wait_s = 15.0;
            }
            const auto wait_ms = static_cast<long long>(std::ceil((wait_s + 0.05) * 1000.0));
            std::this_thread::sleep_for(std::chrono::milliseconds(wait_ms));
            continue;
        }

        return resp;
    }

    return resp;
}

} // namespace

void touch_settings_tls_lease(const std::string& lease_id, int ttl_seconds) {
    g_tls_pool.touch(lease_id, ttl_seconds);
}

void release_settings_tls_lease(const std::string& lease_id) {
    g_tls_pool.release(lease_id);
}

void shutdown_discord_api() {
    g_tls_pool.shutdown();
}

BotStatusData fetch_bot_status(const std::string& bot_token) {
    BotStatusData out;
    if (bot_token.empty()) {
        out.error_message = "Bot token is not configured.";
        return out;
    }

    const std::vector<std::wstring> headers = {
        L"Authorization: Bot " + utf8_to_wide(bot_token)
    };

    HttpResponse me_resp = discord_request(L"GET", L"/api/v10/users/@me", headers, "");
    if (!me_resp.error.empty()) {
        out.error_message = me_resp.error;
        return out;
    }
    if (me_resp.status != 200) {
        out.error_message = "Discord /users/@me returned HTTP " + std::to_string(me_resp.status) + ".";
        return out;
    }

    out.bot.id = json::get_string(me_resp.body, "id").value_or("");
    out.bot.username = json::get_string(me_resp.body, "username").value_or("Brimstone");
    out.bot.avatar = json::get_string(me_resp.body, "avatar").value_or("");

    HttpResponse guilds_resp = discord_request(L"GET", L"/api/v10/users/@me/guilds", headers, "");
    if (!guilds_resp.error.empty()) {
        out.error_message = guilds_resp.error;
        return out;
    }
    if (guilds_resp.status != 200) {
        out.error_message = "Discord /users/@me/guilds returned HTTP " + std::to_string(guilds_resp.status) + ".";
        return out;
    }

    for (const auto& obj : json::split_object_array(guilds_resp.body)) {
        DiscordGuild g;
        g.id = json::get_string(obj, "id").value_or("");
        g.name = json::get_string(obj, "name").value_or("");
        g.icon = json::get_string(obj, "icon").value_or("");
        if (!g.id.empty()) {
            out.guilds.push_back(std::move(g));
        }
    }

    out.ok = true;
    return out;
}

std::string resolve_application_id(
    const std::string& bot_token,
    const std::string& preferred_app_id,
    const std::string& fallback_bot_id) {
    std::string configured = preferred_app_id;
    if (configured.empty()) {
        configured = get_env_str(L"BRIMSTONE_APP_ID");
    }
    if (configured.empty()) {
        configured = get_env_str(L"DISCORD_APP_ID");
    }

    const std::vector<std::wstring> headers = {
        L"Authorization: Bot " + utf8_to_wide(bot_token)
    };
    HttpResponse app_resp = discord_request(L"GET", L"/api/v10/oauth2/applications/@me", headers, "");
    std::string oauth_app_id;
    if (app_resp.error.empty() && app_resp.status == 200) {
        oauth_app_id = json::get_string(app_resp.body, "id").value_or("");
    } else if (!app_resp.error.empty()) {
        std::cerr << "[WARN] Could not query /oauth2/applications/@me: " << app_resp.error << "\n";
    } else {
        std::cerr << "[WARN] /oauth2/applications/@me returned HTTP " << app_resp.status << ".\n";
    }

    if (!oauth_app_id.empty()) {
        if (!configured.empty() && configured != oauth_app_id) {
            std::cerr << "[WARN] Configured Application ID (" << configured
                      << ") does not match token's Application ID (" << oauth_app_id
                      << "); using " << oauth_app_id << ".\n";
        }
        return oauth_app_id;
    }

    if (!configured.empty()) {
        return configured;
    }
    return fallback_bot_id;
}

bool register_guild_context_menu_command(
    const std::string& bot_token,
    const std::string& app_id,
    const std::string& guild_id,
    const std::string& guild_name) {
    if (bot_token.empty() || app_id.empty() || guild_id.empty()) {
        return false;
    }

    const std::string label = guild_name.empty() ? guild_id : (guild_name + " [" + guild_id + "]");
    const std::vector<std::wstring> headers = {
        L"Authorization: Bot " + utf8_to_wide(bot_token),
        L"Content-Type: application/json"
    };

    // Type 3 = MESSAGE context menu commands (right-click message -> Apps)
    const std::string payload =
        R"([{"name":"Set Reaction Message","type":3},{"name":"Remove Reaction Message","type":3}])";
    const std::string path_utf8 =
        "/api/v10/applications/" + app_id + "/guilds/" + guild_id + "/commands";
    const std::wstring path_wide = utf8_to_wide(path_utf8);

    HttpResponse resp = discord_request(L"PUT", path_wide.c_str(), headers, payload);
    if (!resp.error.empty()) {
        std::cerr << "Failed to register reaction context commands in " << label
                  << ": " << resp.error << "\n";
        return false;
    }

    if (resp.status == 200 || resp.status == 201) {
        std::cout << "[OK] Registered 'Set Reaction Message' & 'Remove Reaction Message' in " << label << ".\n";
        return true;
    }

    std::cerr << "Failed to register reaction context commands in " << label
              << " (HTTP " << resp.status << "): " << resp.body << "\n";
    if (resp.status == 403) {
        std::cerr << "  -> Hint: Re-invite the bot to this server with BOTH 'bot' and "
                  << "'applications.commands' OAuth2 scopes, then click 'Sync Commands'.\n";
    }
    return false;
}

CommandSyncResult register_context_menu_commands(
    const std::string& bot_token,
    const std::string& preferred_app_id) {
    CommandSyncResult result;

    BotStatusData status = fetch_bot_status(bot_token);
    if (!status.ok) {
        std::cerr << "Could not register context menu commands: " << status.error_message << "\n";
        return result;
    }

    result.application_id = resolve_application_id(bot_token, preferred_app_id, status.bot.id);
    if (result.application_id.empty()) {
        std::cerr << "Could not determine Discord Application ID for command registration.\n";
        return result;
    }

    std::cout << "Syncing 'Set Reaction Message' command (Bot: " << status.bot.username
              << ", App ID: " << result.application_id << ") across "
              << status.guilds.size() << " server(s)...\n";

    if (status.guilds.empty()) {
        std::cout << "[WARN] Bot is not in any servers yet. Invite it with 'bot' and 'applications.commands' scopes.\n";
        return result;
    }

    for (const auto& g : status.guilds) {
        if (register_guild_context_menu_command(bot_token, result.application_id, g.id, g.name)) {
            result.registered_guild_ids.push_back(g.id);
        }
    }

    std::cout << "Command sync finished: " << result.registered_guild_ids.size()
              << "/" << status.guilds.size() << " server(s) registered.\n";
    return result;
}

bool send_interaction_reply(
    const std::string& interaction_id,
    const std::string& interaction_token,
    const std::string& content,
    bool ephemeral) {
    if (interaction_id.empty() || interaction_token.empty()) {
        return false;
    }

    const std::string path_utf8 =
        "/api/v10/interactions/" + interaction_id + "/" + interaction_token + "/callback";
    const std::wstring path_wide = utf8_to_wide(path_utf8);
    const std::string payload =
        "{\"type\":4,\"data\":{\"content\":\"" + json::escape(content) +
        (ephemeral ? "\",\"flags\":64}}" : "\"}}");

    const std::vector<std::wstring> headers = {
        L"Content-Type: application/json"
    };

    HttpResponse resp = discord_request(
        L"POST",
        path_wide.c_str(),
        headers,
        payload);

    if (!resp.error.empty()) {
        std::cerr << "Failed to send interaction reply: " << resp.error << "\n";
        return false;
    }
    if (resp.status != 200 && resp.status != 204) {
        std::cerr << "Interaction callback returned HTTP " << resp.status << ": " << resp.body << "\n";
        return false;
    }
    return true;
}

std::string fetch_message_content(
    const std::string& bot_token,
    const std::string& channel_id,
    const std::string& message_id) {
    return fetch_message_data(bot_token, channel_id, message_id).content;
}

MessageRenderData fetch_message_data(
    const std::string& bot_token,
    const std::string& channel_id,
    const std::string& message_id) {
    MessageRenderData out;
    if (bot_token.empty() || channel_id.empty() || message_id.empty()) {
        return out;
    }

    const std::string path_utf8 =
        "/api/v10/channels/" + channel_id + "/messages/" + message_id;
    const std::vector<std::wstring> headers = {
        L"Authorization: Bot " + utf8_to_wide(bot_token)
    };

    HttpResponse resp = discord_request(L"GET", utf8_to_wide(path_utf8).c_str(), headers, "");
    if (!resp.error.empty() || resp.status != 200) {
        return out;
    }

    out.content = json::get_string(resp.body, "content").value_or("");

    auto extract_array = [&](const std::string& key) -> std::string {
        const std::string needle = "\"" + key + "\"";
        size_t pos = resp.body.find(needle);
        if (pos == std::string::npos) {
            return {};
        }
        size_t colon = resp.body.find(':', pos + needle.size());
        if (colon == std::string::npos) {
            return {};
        }
        size_t bracket = colon + 1;
        while (bracket < resp.body.size() && std::isspace(static_cast<unsigned char>(resp.body[bracket]))) {
            ++bracket;
        }
        if (bracket >= resp.body.size() || resp.body[bracket] != '[') {
            return {};
        }
        bool in_str = false;
        bool esc = false;
        int depth = 0;
        for (size_t i = bracket; i < resp.body.size(); ++i) {
            char c = resp.body[i];
            if (in_str) {
                if (esc) { esc = false; }
                else if (c == '\\') { esc = true; }
                else if (c == '"') { in_str = false; }
                continue;
            }
            if (c == '"') { in_str = true; }
            else if (c == '[') { ++depth; }
            else if (c == ']') {
                --depth;
                if (depth == 0) {
                    return resp.body.substr(bracket, i - bracket + 1);
                }
            }
        }
        return {};
    };

    // Extract "mentions" array: [{ "id": "...", "username": "...", "global_name": "..." }, ...]
    if (const std::string mentions_json = extract_array("mentions"); !mentions_json.empty()) {
        for (const auto& uobj : json::split_object_array(mentions_json)) {
            MessageUserRef u;
            u.id = json::get_string(uobj, "id").value_or("");
            std::string gname = json::get_string(uobj, "global_name").value_or("");
            std::string uname = json::get_string(uobj, "username").value_or("");
            u.display_name = !gname.empty() ? gname : uname;
            if (!u.id.empty() && !u.display_name.empty()) {
                out.mentions.push_back(std::move(u));
            }
        }
    }

    // Extract "reactions" array: [{ "count": 1, "emoji": { "id": "...", "name": "...", "animated": false } }, ...]
    // User lists are lazy-loaded separately via fetch_reaction_users().
    if (const std::string reactions_json = extract_array("reactions"); !reactions_json.empty()) {
        for (const auto& robj : json::split_object_array(reactions_json)) {
            ReactionRef rx;
            if (auto cnt = json::get_int(robj, "count")) {
                rx.count = static_cast<int>(*cnt);
            }
            if (auto emoji_obj = json::get_object(robj, "emoji")) {
                rx.emoji_id = json::get_string(*emoji_obj, "id").value_or("");
                rx.emoji_name = json::get_string(*emoji_obj, "name").value_or("");
                rx.animated = json::get_bool(*emoji_obj, "animated").value_or(false);
            }
            if (!rx.emoji_name.empty() || !rx.emoji_id.empty()) {
                out.reactions.push_back(std::move(rx));
            }
        }
    }

    out.ok = true;
    return out;
}

ReactionUsersResult fetch_reaction_users(
    const std::string& bot_token,
    const std::string& channel_id,
    const std::string& message_id,
    const std::string& emoji_id,
    const std::string& emoji_name) {
    ReactionUsersResult out;
    if (bot_token.empty() || channel_id.empty() || message_id.empty() ||
        (emoji_id.empty() && emoji_name.empty())) {
        return out;
    }

    const std::string emoji_param = emoji_id.empty()
        ? http::url_encode(emoji_name)
        : http::url_encode(emoji_name + ":" + emoji_id);
    const std::string rx_path =
        "/api/v10/channels/" + channel_id + "/messages/" + message_id +
        "/reactions/" + emoji_param + "?limit=100";
    const std::vector<std::wstring> headers = {
        L"Authorization: Bot " + utf8_to_wide(bot_token)
    };

    HttpResponse users_resp =
        discord_request(L"GET", utf8_to_wide(rx_path).c_str(), headers, "");
    if (!users_resp.error.empty() || users_resp.status != 200) {
        std::cerr << "Failed to fetch reaction users for message " << message_id
                  << " emoji " << (emoji_id.empty() ? emoji_name : (emoji_name + ":" + emoji_id))
                  << " (HTTP " << users_resp.status << ")"
                  << (users_resp.error.empty() ? "" : (": " + users_resp.error)) << "\n";
        return out;
    }

    for (const auto& uobj : json::split_object_array(users_resp.body)) {
        std::string gname = json::get_string(uobj, "global_name").value_or("");
        std::string uname = json::get_string(uobj, "username").value_or("");
        std::string display = !gname.empty() ? gname : uname;
        if (!display.empty()) {
            out.users.push_back(std::move(display));
        }
    }
    out.ok = true;
    return out;
}

std::vector<RoleInfo> fetch_guild_roles(
    const std::string& bot_token,
    const std::string& guild_id) {
    std::vector<RoleInfo> roles;
    if (bot_token.empty() || guild_id.empty()) {
        return roles;
    }

    const std::string path_utf8 = "/api/v10/guilds/" + guild_id + "/roles";
    const std::vector<std::wstring> headers = {
        L"Authorization: Bot " + utf8_to_wide(bot_token)
    };

    HttpResponse resp = discord_request(L"GET", utf8_to_wide(path_utf8).c_str(), headers, "");
    if (!resp.error.empty() || resp.status != 200) {
        return roles;
    }

    for (const auto& obj : json::split_object_array(resp.body)) {
        RoleInfo r;
        r.id = json::get_string(obj, "id").value_or("");
        r.name = json::get_string(obj, "name").value_or("");
        if (auto c = json::get_int(obj, "color")) {
            r.color = static_cast<unsigned int>(*c);
        }
        if (!r.id.empty() && !r.name.empty()) {
            roles.push_back(std::move(r));
        }
    }
    return roles;
}

std::vector<ChannelInfo> fetch_guild_channels(
    const std::string& bot_token,
    const std::string& guild_id) {
    std::vector<ChannelInfo> channels;
    if (bot_token.empty() || guild_id.empty()) {
        return channels;
    }

    const std::string path_utf8 = "/api/v10/guilds/" + guild_id + "/channels";
    const std::vector<std::wstring> headers = {
        L"Authorization: Bot " + utf8_to_wide(bot_token)
    };

    HttpResponse resp = discord_request(L"GET", utf8_to_wide(path_utf8).c_str(), headers, "");
    if (!resp.error.empty() || resp.status != 200) {
        return channels;
    }

    for (const auto& obj : json::split_object_array(resp.body)) {
        ChannelInfo ch;
        ch.id = json::get_string(obj, "id").value_or("");
        ch.name = json::get_string(obj, "name").value_or("");
        if (auto tp = json::get_int(obj, "type")) {
            ch.type = static_cast<int>(*tp);
        }
        if (!ch.id.empty() && !ch.name.empty()) {
            channels.push_back(std::move(ch));
        }
    }
    return channels;
}

MemberRolesResult fetch_member_roles(
    const std::string& bot_token,
    const std::string& guild_id,
    const std::string& user_id) {
    MemberRolesResult out;
    if (bot_token.empty() || guild_id.empty() || user_id.empty()) {
        return out;
    }

    const std::string path_utf8 = "/api/v10/guilds/" + guild_id + "/members/" + user_id;
    const std::vector<std::wstring> headers = {
        L"Authorization: Bot " + utf8_to_wide(bot_token)
    };

    HttpResponse resp = discord_request(L"GET", utf8_to_wide(path_utf8).c_str(), headers, "");
    if (!resp.error.empty() || resp.status != 200) {
        std::cerr << "Could not fetch member " << user_id << " in server " << guild_id
                  << " (HTTP " << resp.status << ")" << (resp.error.empty() ? "" : (": " + resp.error)) << "\n";
        return out;
    }

    out.ok = true;
    out.roles = json::get_string_array(resp.body, "roles").value_or(std::vector<std::string>{});
    if (auto user_obj = json::get_object(resp.body, "user")) {
        out.is_bot = json::get_bool(*user_obj, "bot").value_or(false);
    }
    return out;
}

namespace {

bool modify_member_role(
    const wchar_t* method,
    const std::string& bot_token,
    const std::string& guild_id,
    const std::string& user_id,
    const std::string& role_id) {
    if (bot_token.empty() || guild_id.empty() || user_id.empty() || role_id.empty()) {
        return false;
    }

    const bool is_put = (std::wstring(method) == L"PUT");
    const std::string path_utf8 =
        "/api/v10/guilds/" + guild_id + "/members/" + user_id + "/roles/" + role_id;
    std::vector<std::wstring> headers = {
        L"Authorization: Bot " + utf8_to_wide(bot_token),
        L"X-Audit-Log-Reason: Brimstone%20reaction%20role"
    };
    if (is_put) {
        headers.push_back(L"Content-Length: 0");
    }

    HttpResponse resp = discord_request(method, utf8_to_wide(path_utf8).c_str(), headers, "");
    if (resp.error.empty() && (resp.status == 204 || resp.status == 200)) {
        return true;
    }

    std::cerr << "Failed to " << (is_put ? "grant" : "remove")
              << " role " << role_id << " for user " << user_id << " in server " << guild_id
              << " (HTTP " << resp.status << ")" << (resp.error.empty() ? "" : (": " + resp.error))
              << (resp.body.empty() ? "" : (" " + resp.body)) << "\n";
    if (resp.status == 403) {
        std::cerr << "  Hint: the bot needs the 'Manage Roles' permission, and its highest role must be "
                     "above the role it is assigning.\n";
    }
    return false;
}

} // namespace

bool add_member_role(
    const std::string& bot_token,
    const std::string& guild_id,
    const std::string& user_id,
    const std::string& role_id) {
    return modify_member_role(L"PUT", bot_token, guild_id, user_id, role_id);
}

bool remove_member_role(
    const std::string& bot_token,
    const std::string& guild_id,
    const std::string& user_id,
    const std::string& role_id) {
    return modify_member_role(L"DELETE", bot_token, guild_id, user_id, role_id);
}

OAuthTokenResult exchange_oauth_code(
    const std::string& client_id,
    const std::string& client_secret,
    const std::string& code,
    const std::string& redirect_uri,
    const std::string& code_verifier) {
    OAuthTokenResult out;
    if (client_id.empty() || code.empty() || redirect_uri.empty() || code_verifier.empty()) {
        out.error_message = "Missing OAuth2 authorization parameters.";
        return out;
    }

    std::string form_body =
        "client_id=" + http::url_encode(client_id) +
        "&grant_type=authorization_code" +
        "&code=" + http::url_encode(code) +
        "&redirect_uri=" + http::url_encode(redirect_uri) +
        "&code_verifier=" + http::url_encode(code_verifier);
    if (!client_secret.empty()) {
        form_body += "&client_secret=" + http::url_encode(client_secret);
    }

    const std::vector<std::wstring> headers = {
        L"Content-Type: application/x-www-form-urlencoded"
    };

    HttpResponse resp = discord_request(L"POST", L"/api/v10/oauth2/token", headers, form_body);
    if (!resp.error.empty()) {
        out.error_message = resp.error;
        std::cerr << "Discord OAuth2 token exchange request error: " << resp.error << "\n";
        return out;
    }
    if (resp.status != 200) {
        std::string desc = json::get_string(resp.body, "error_description").value_or("");
        std::string err = json::get_string(resp.body, "error").value_or("");
        out.error_message = !desc.empty() ? desc
            : (!err.empty() ? ("Discord OAuth2 error: " + err)
                            : ("Discord OAuth2 token exchange failed (HTTP " + std::to_string(resp.status) + ")."));
        std::cerr << "Discord OAuth2 token exchange failed (HTTP " << resp.status << "): "
                  << (resp.body.empty() ? out.error_message : resp.body) << "\n";
        std::cerr << "  Hint: Make sure '" << redirect_uri
                  << "' is added under OAuth2 -> Redirects in the Discord Developer Portal.\n";
        return out;
    }

    out.access_token = json::get_string(resp.body, "access_token").value_or("");
    if (out.access_token.empty()) {
        out.error_message = "Discord OAuth2 token response was missing access_token.";
        return out;
    }
    int64_t exp = json::get_int(resp.body, "expires_in").value_or(604800);
    if (exp <= 0) {
        exp = 604800;
    }
    out.expires_in = static_cast<int>(exp);
    out.ok = true;
    return out;
}

OAuthUserProfileResult fetch_oauth_user(const std::string& bearer_token) {
    OAuthUserProfileResult out;
    if (bearer_token.empty()) {
        out.unauthorized = true;
        out.error_message = "Missing user access token.";
        return out;
    }

    const std::vector<std::wstring> headers = {
        L"Authorization: Bearer " + utf8_to_wide(bearer_token)
    };
    HttpResponse resp = discord_request(L"GET", L"/api/v10/users/@me", headers, "");
    if (!resp.error.empty()) {
        out.error_message = resp.error;
        return out;
    }
    if (resp.status == 401) {
        out.unauthorized = true;
        out.error_message = "Discord session expired or was revoked.";
        return out;
    }
    if (resp.status != 200) {
        out.error_message = "Discord /users/@me returned HTTP " + std::to_string(resp.status) + ".";
        return out;
    }

    out.user.id = json::get_string(resp.body, "id").value_or("");
    out.user.username = json::get_string(resp.body, "username").value_or("");
    std::string gname = json::get_string(resp.body, "global_name").value_or("");
    out.user.display_name = !gname.empty() ? gname : out.user.username;
    out.user.avatar = json::get_string(resp.body, "avatar").value_or("");
    if (out.user.id.empty()) {
        out.error_message = "Discord /users/@me response did not include a user ID.";
        return out;
    }
    out.ok = true;
    return out;
}

OAuthUserGuildsResult fetch_oauth_user_admin_guilds(const std::string& bearer_token) {
    OAuthUserGuildsResult out;
    if (bearer_token.empty()) {
        out.unauthorized = true;
        out.error_message = "Missing user access token.";
        return out;
    }

    const std::vector<std::wstring> headers = {
        L"Authorization: Bearer " + utf8_to_wide(bearer_token)
    };
    HttpResponse resp = discord_request(L"GET", L"/api/v10/users/@me/guilds", headers, "");
    if (!resp.error.empty()) {
        out.error_message = resp.error;
        return out;
    }
    if (resp.status == 401) {
        out.unauthorized = true;
        out.error_message = "Discord session expired or was revoked.";
        return out;
    }
    if (resp.status != 200) {
        out.error_message = "Discord /users/@me/guilds returned HTTP " + std::to_string(resp.status) + ".";
        return out;
    }

    for (const auto& obj : json::split_object_array(resp.body)) {
        const std::string id = json::get_string(obj, "id").value_or("");
        const bool owner = json::get_bool(obj, "owner").value_or(false);
        const std::string perm_str = json::get_string(obj, "permissions").value_or("");
        const int64_t perm_int = json::get_int(obj, "permissions").value_or(0);
        if (!id.empty() && http::has_discord_admin_permission(owner, perm_str, perm_int)) {
            out.admin_guild_ids.push_back(id);
        }
    }
    out.ok = true;
    return out;
}

} // namespace brimstone::bot
