#include "discord_client.hpp"
#include "json_lite.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <winhttp.h>

#include <chrono>
#include <mutex>
#include <vector>

namespace brimstone {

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

std::string format_win32_error(DWORD err) {
    LPSTR msg_buf = nullptr;
    DWORD len = FormatMessageA(
        FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
        nullptr,
        err,
        MAKELANGID(LANG_NEUTRAL, SUBLANG_DEFAULT),
        reinterpret_cast<LPSTR>(&msg_buf),
        0,
        nullptr);
    std::string result;
    if (len > 0 && msg_buf != nullptr) {
        result.assign(msg_buf, len);
        while (!result.empty() && (result.back() == '\r' || result.back() == '\n')) {
            result.pop_back();
        }
        LocalFree(msg_buf);
    } else {
        result = "Windows error " + std::to_string(err);
    }
    return result;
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

} // namespace

TokenValidationResult validate_discord_token(const std::string& token) {
    TokenValidationResult res;
    if (token.empty()) {
        res.error_message = "Bot token cannot be empty.";
        return res;
    }

    ScopedHInternet session(WinHttpOpen(
        L"BrimstoneActivator/1.0",
        WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
        WINHTTP_NO_PROXY_NAME,
        WINHTTP_NO_PROXY_BYPASS,
        0));
    if (!session) {
        res.error_message = "WinHttpOpen failed: " + format_win32_error(GetLastError());
        return res;
    }

    WinHttpSetTimeouts(session, 10000, 10000, 10000, 15000);

    ScopedHInternet connect(WinHttpConnect(session, L"discord.com", INTERNET_DEFAULT_HTTPS_PORT, 0));
    if (!connect) {
        res.error_message = "WinHttpConnect failed: " + format_win32_error(GetLastError());
        return res;
    }

    ScopedHInternet request(WinHttpOpenRequest(
        connect,
        L"GET",
        L"/api/v10/users/@me",
        nullptr,
        WINHTTP_NO_REFERER,
        WINHTTP_DEFAULT_ACCEPT_TYPES,
        WINHTTP_FLAG_SECURE));
    if (!request) {
        res.error_message = "WinHttpOpenRequest failed: " + format_win32_error(GetLastError());
        return res;
    }

    const std::wstring auth_header = L"Authorization: Bot " + utf8_to_wide(token) + L"\r\n";
    WinHttpAddRequestHeaders(
        request,
        auth_header.c_str(),
        static_cast<DWORD>(auth_header.size()),
        WINHTTP_ADDREQ_FLAG_ADD | WINHTTP_ADDREQ_FLAG_REPLACE);

    if (!WinHttpSendRequest(request, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0)) {
        res.error_message = "Network error contacting Discord API: " + format_win32_error(GetLastError());
        return res;
    }

    if (!WinHttpReceiveResponse(request, nullptr)) {
        res.error_message = "Failed to receive response from Discord API: " + format_win32_error(GetLastError());
        return res;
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
        res.http_status = static_cast<int>(status_code);
    }

    std::string body;
    DWORD available = 0;
    while (WinHttpQueryDataAvailable(request, &available) && available > 0) {
        std::vector<char> buf(available);
        DWORD bytes_read = 0;
        if (WinHttpReadData(request, buf.data(), available, &bytes_read) && bytes_read > 0) {
            body.append(buf.data(), bytes_read);
        } else {
            break;
        }
    }

    if (res.http_status == 200) {
        res.valid = true;
        res.bot_id = json::get_string(body, "id").value_or("");
        res.bot_username = json::get_string(body, "username").value_or("");
        res.bot_discriminator = json::get_string(body, "discriminator").value_or("");
    } else if (res.http_status == 401) {
        res.error_message = "Invalid or revoked Discord bot token (HTTP 401).";
    } else if (res.http_status == 403) {
        res.error_message = "Access forbidden by Discord API (HTTP 403).";
    } else if (res.http_status == 429) {
        res.error_message = "Rate limited by Discord API (HTTP 429). Please wait and retry.";
    } else {
        res.error_message = "Discord API returned HTTP " + std::to_string(res.http_status) + ".";
    }

    return res;
}

DiscordGatewayClient::~DiscordGatewayClient() {
    stop();
}

void DiscordGatewayClient::start(const std::string& token, StatusCallback on_status) {
    stop();
    stop_requested_.store(false);
    stop_event_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    running_.store(true);
    worker_ = std::thread(&DiscordGatewayClient::run_loop, this, token, std::move(on_status));
}

void DiscordGatewayClient::stop() {
    stop_requested_.store(true);
    if (stop_event_) {
        SetEvent(static_cast<HANDLE>(stop_event_));
    }
    if (active_ws_) {
        WinHttpWebSocketClose(static_cast<HINTERNET>(active_ws_), WINHTTP_WEB_SOCKET_SUCCESS_CLOSE_STATUS, nullptr, 0);
        WinHttpCloseHandle(static_cast<HINTERNET>(active_ws_));
        active_ws_ = nullptr;
    }
    if (worker_.joinable()) {
        worker_.join();
    }
    if (stop_event_) {
        CloseHandle(static_cast<HANDLE>(stop_event_));
        stop_event_ = nullptr;
    }
    running_.store(false);
}

void DiscordGatewayClient::run_loop(std::string token, StatusCallback on_status) {
    auto notify = [&](const std::string& msg, bool err) {
        if (on_status) {
            on_status(msg, err);
        }
    };

    ScopedHInternet session(WinHttpOpen(
        L"BrimstoneActivator/1.0",
        WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
        WINHTTP_NO_PROXY_NAME,
        WINHTTP_NO_PROXY_BYPASS,
        0));
    if (!session) {
        notify("Gateway init failed: " + format_win32_error(GetLastError()), true);
        running_.store(false);
        return;
    }

    ScopedHInternet connect(WinHttpConnect(session, L"gateway.discord.gg", INTERNET_DEFAULT_HTTPS_PORT, 0));
    if (!connect) {
        notify("Gateway connect failed: " + format_win32_error(GetLastError()), true);
        running_.store(false);
        return;
    }

    ScopedHInternet request(WinHttpOpenRequest(
        connect,
        L"GET",
        L"/?v=10&encoding=json",
        nullptr,
        WINHTTP_NO_REFERER,
        WINHTTP_DEFAULT_ACCEPT_TYPES,
        WINHTTP_FLAG_SECURE));
    if (!request) {
        notify("Gateway request failed: " + format_win32_error(GetLastError()), true);
        running_.store(false);
        return;
    }

    if (!WinHttpSetOption(request, WINHTTP_OPTION_UPGRADE_TO_WEB_SOCKET, nullptr, 0)) {
        notify("WebSocket upgrade option failed: " + format_win32_error(GetLastError()), true);
        running_.store(false);
        return;
    }

    if (!WinHttpSendRequest(request, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) ||
        !WinHttpReceiveResponse(request, nullptr)) {
        if (!stop_requested_.load()) {
            notify("Gateway handshake failed: " + format_win32_error(GetLastError()), true);
        }
        running_.store(false);
        return;
    }

    HINTERNET ws = WinHttpWebSocketCompleteUpgrade(request, 0);
    if (!ws) {
        if (!stop_requested_.load()) {
            notify("WebSocket upgrade failed: " + format_win32_error(GetLastError()), true);
        }
        running_.store(false);
        return;
    }

    active_ws_ = ws;
    notify("Gateway connected, authenticating...", false);

    std::mutex send_mutex;
    auto send_ws_text = [&](const std::string& payload) -> bool {
        std::lock_guard<std::mutex> lock(send_mutex);
        if (stop_requested_.load() || !active_ws_) {
            return false;
        }
        DWORD err = WinHttpWebSocketSend(
            ws,
            WINHTTP_WEB_SOCKET_UTF8_MESSAGE_BUFFER_TYPE,
            const_cast<char*>(payload.data()),
            static_cast<DWORD>(payload.size()));
        return err == ERROR_SUCCESS;
    };

    std::atomic<int64_t> last_seq{-1};
    std::atomic<int64_t> heartbeat_ms{41250};
    std::atomic<bool> ready_received{false};

    // Heartbeat thread
    std::thread hb_thread([&]() {
        // Wait for initial interval or stop event
        while (!stop_requested_.load()) {
            DWORD interval = static_cast<DWORD>(heartbeat_ms.load());
            if (interval < 5000) {
                interval = 5000;
            }
            DWORD wait_res = WaitForSingleObject(static_cast<HANDLE>(stop_event_), interval);
            if (wait_res == WAIT_OBJECT_0 || stop_requested_.load()) {
                break;
            }
            int64_t seq = last_seq.load();
            std::string hb_payload = (seq >= 0)
                ? ("{\"op\":1,\"d\":" + std::to_string(seq) + "}")
                : "{\"op\":1,\"d\":null}";
            if (!send_ws_text(hb_payload)) {
                break;
            }
        }
    });

    std::vector<char> rx_buf(65536);
    std::string frame_acc;

    while (!stop_requested_.load()) {
        DWORD bytes_read = 0;
        WINHTTP_WEB_SOCKET_BUFFER_TYPE buf_type{};
        DWORD err = WinHttpWebSocketReceive(
            ws,
            rx_buf.data(),
            static_cast<DWORD>(rx_buf.size()),
            &bytes_read,
            &buf_type);

        if (err != ERROR_SUCCESS || stop_requested_.load()) {
            break;
        }
        if (buf_type == WINHTTP_WEB_SOCKET_CLOSE_BUFFER_TYPE) {
            if (!stop_requested_.load()) {
                notify("Gateway closed connection.", true);
            }
            break;
        }

        frame_acc.append(rx_buf.data(), bytes_read);
        if (buf_type == WINHTTP_WEB_SOCKET_UTF8_FRAGMENT_BUFFER_TYPE ||
            buf_type == WINHTTP_WEB_SOCKET_BINARY_FRAGMENT_BUFFER_TYPE) {
            continue;
        }

        std::string msg = std::move(frame_acc);
        frame_acc.clear();

        if (auto seq = json::get_int(msg, "s")) {
            last_seq.store(*seq);
        }

        const auto op = json::get_int(msg, "op");
        if (!op) {
            continue;
        }

        if (*op == 10) {
            // Hello
            if (auto hb = json::get_int(msg, "heartbeat_interval")) {
                heartbeat_ms.store(*hb);
            }
            const std::string identify =
                "{\"op\":2,\"d\":{\"token\":\"" + json::escape_string(token) +
                "\",\"intents\":513,\"properties\":{\"os\":\"windows\",\"browser\":\"brimstone\",\"device\":\"brimstone\"}}}";
            send_ws_text(identify);
        } else if (*op == 0) {
            const auto event_name = json::get_string(msg, "t");
            if (event_name && *event_name == "READY") {
                ready_received.store(true);
                notify("Connected & Running (Gateway READY)", false);
            }
        } else if (*op == 1) {
            // Server requested immediate heartbeat
            int64_t seq = last_seq.load();
            std::string hb_payload = (seq >= 0)
                ? ("{\"op\":1,\"d\":" + std::to_string(seq) + "}")
                : "{\"op\":1,\"d\":null}";
            send_ws_text(hb_payload);
        } else if (*op == 9) {
            notify("Gateway session invalidated.", true);
            break;
        }
    }

    stop_requested_.store(true);
    if (stop_event_) {
        SetEvent(static_cast<HANDLE>(stop_event_));
    }
    if (hb_thread.joinable()) {
        hb_thread.join();
    }
    if (active_ws_) {
        WinHttpWebSocketClose(static_cast<HINTERNET>(active_ws_), WINHTTP_WEB_SOCKET_SUCCESS_CLOSE_STATUS, nullptr, 0);
        WinHttpCloseHandle(static_cast<HINTERNET>(active_ws_));
        active_ws_ = nullptr;
    }
    running_.store(false);
}

} // namespace brimstone
