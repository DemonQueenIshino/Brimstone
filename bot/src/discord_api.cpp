#include "discord_api.hpp"
#include "json_utils.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <winhttp.h>

#include <iostream>
#include <vector>

namespace brimstone::bot {

namespace {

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
};

HttpResponse discord_request(
    const wchar_t* method,
    const wchar_t* path,
    const std::vector<std::wstring>& headers,
    const std::string& body_utf8) {
    HttpResponse resp;

    ScopedHInternet session(WinHttpOpen(
        L"BrimstoneBot/1.0",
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
        return resp;
    }

    // Add each header individually so WINHTTP_ADDREQ_FLAG_REPLACE does not drop subsequent headers.
    for (const auto& hdr : headers) {
        WinHttpAddRequestHeaders(
            request,
            hdr.c_str(),
            static_cast<DWORD>(hdr.size()),
            WINHTTP_ADDREQ_FLAG_ADD | WINHTTP_ADDREQ_FLAG_REPLACE);
    }

    LPVOID body_ptr = body_utf8.empty() ? WINHTTP_NO_REQUEST_DATA : const_cast<char*>(body_utf8.data());
    DWORD body_len = static_cast<DWORD>(body_utf8.size());

    if (!WinHttpSendRequest(request, WINHTTP_NO_ADDITIONAL_HEADERS, 0, body_ptr, body_len, body_len, 0) ||
        !WinHttpReceiveResponse(request, nullptr)) {
        resp.error = "Discord API request failed (" + std::to_string(GetLastError()) + ")";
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

    return resp;
}

} // namespace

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

void register_context_menu_commands(const std::string& bot_token) {
    BotStatusData status = fetch_bot_status(bot_token);
    if (!status.ok) {
        std::cerr << "Could not register context menu commands: " << status.error_message << "\n";
        return;
    }

    std::string app_id = get_env_str(L"BRIMSTONE_APP_ID");
    if (app_id.empty()) {
        app_id = get_env_str(L"DISCORD_APP_ID");
    }
    if (app_id.empty()) {
        app_id = status.bot.id;
    }
    if (app_id.empty()) {
        return;
    }

    const std::vector<std::wstring> headers = {
        L"Authorization: Bot " + utf8_to_wide(bot_token),
        L"Content-Type: application/json"
    };

    // Type 3 = MESSAGE context menu command (right-click message -> Apps -> Set Reaction Message)
    const std::string payload = R"({"name":"Set Reaction Message","type":3})";

    for (const auto& g : status.guilds) {
        const std::string path_utf8 =
            "/api/v10/applications/" + app_id + "/guilds/" + g.id + "/commands";
        HttpResponse resp = discord_request(L"POST", utf8_to_wide(path_utf8).c_str(), headers, payload);
        if (resp.status == 200 || resp.status == 201) {
            std::cout << "Registered 'Set Reaction Message' context command in guild " << g.id << ".\n";
        } else {
            std::cerr << "Failed to register context command in guild " << g.id
                      << " (HTTP " << resp.status << "): " << resp.body << "\n";
        }
    }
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
    const std::string payload =
        "{\"type\":4,\"data\":{\"content\":\"" + json::escape(content) +
        (ephemeral ? "\",\"flags\":64}}" : "\"}}");

    const std::vector<std::wstring> headers = {
        L"Content-Type: application/json"
    };

    HttpResponse resp = discord_request(
        L"POST",
        utf8_to_wide(path_utf8).c_str(),
        headers,
        payload);

    return resp.error.empty() && (resp.status == 200 || resp.status == 204);
}

} // namespace brimstone::bot
