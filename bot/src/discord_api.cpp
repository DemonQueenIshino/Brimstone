#include "discord_api.hpp"
#include "json_utils.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <winhttp.h>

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

HttpResponse discord_get(const wchar_t* path, const std::wstring& auth_header) {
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
        L"GET",
        path,
        nullptr,
        WINHTTP_NO_REFERER,
        WINHTTP_DEFAULT_ACCEPT_TYPES,
        WINHTTP_FLAG_SECURE));
    if (!request) {
        resp.error = "WinHttpOpenRequest failed (" + std::to_string(GetLastError()) + ")";
        return resp;
    }

    WinHttpAddRequestHeaders(
        request,
        auth_header.c_str(),
        static_cast<DWORD>(auth_header.size()),
        WINHTTP_ADDREQ_FLAG_ADD | WINHTTP_ADDREQ_FLAG_REPLACE);

    if (!WinHttpSendRequest(request, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) ||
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

    const std::wstring auth_header = L"Authorization: Bot " + utf8_to_wide(bot_token) + L"\r\n";

    HttpResponse me_resp = discord_get(L"/api/v10/users/@me", auth_header);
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

    HttpResponse guilds_resp = discord_get(L"/api/v10/users/@me/guilds", auth_header);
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

} // namespace brimstone::bot
