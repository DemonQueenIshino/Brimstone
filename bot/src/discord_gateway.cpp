#include "discord_gateway.hpp"
#include "json_utils.hpp"
#include "settings_store.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <winhttp.h>

#include <algorithm>
#include <cctype>
#include <iostream>
#include <mutex>
#include <vector>

namespace brimstone::bot {

namespace {

std::string trim_gw(const std::string& s) {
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

std::string to_lower_gw(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return s;
}

struct ScopedHInternetGw {
    HINTERNET handle = nullptr;
    explicit ScopedHInternetGw(HINTERNET h = nullptr) : handle(h) {}
    ~ScopedHInternetGw() {
        if (handle) {
            WinHttpCloseHandle(handle);
        }
    }
    ScopedHInternetGw(const ScopedHInternetGw&) = delete;
    ScopedHInternetGw& operator=(const ScopedHInternetGw&) = delete;
    operator HINTERNET() const { return handle; }
};

std::optional<int64_t> get_json_int(const std::string& json, const std::string& key) {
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

} // namespace

DiscordGateway::~DiscordGateway() {
    stop();
}

void DiscordGateway::start(const std::string& token, SettingsStore* settings) {
    stop();
    if (token.empty()) {
        return;
    }
    settings_ = settings;
    stop_requested_.store(false);
    stop_event_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    worker_ = std::thread(&DiscordGateway::run_loop, this, token);
}

void DiscordGateway::stop() {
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
}

void DiscordGateway::run_loop(std::string token) {
    ScopedHInternetGw session(WinHttpOpen(
        L"BrimstoneBot/1.0",
        WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
        WINHTTP_NO_PROXY_NAME,
        WINHTTP_NO_PROXY_BYPASS,
        0));
    if (!session) {
        return;
    }

    ScopedHInternetGw connect(WinHttpConnect(session, L"gateway.discord.gg", INTERNET_DEFAULT_HTTPS_PORT, 0));
    if (!connect) {
        return;
    }

    ScopedHInternetGw request(WinHttpOpenRequest(
        connect,
        L"GET",
        L"/?v=10&encoding=json",
        nullptr,
        WINHTTP_NO_REFERER,
        WINHTTP_DEFAULT_ACCEPT_TYPES,
        WINHTTP_FLAG_SECURE));
    if (!request) {
        return;
    }

    if (!WinHttpSetOption(request, WINHTTP_OPTION_UPGRADE_TO_WEB_SOCKET, nullptr, 0)) {
        return;
    }

    if (!WinHttpSendRequest(request, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) ||
        !WinHttpReceiveResponse(request, nullptr)) {
        return;
    }

    HINTERNET ws = WinHttpWebSocketCompleteUpgrade(request, 0);
    if (!ws) {
        return;
    }

    active_ws_ = ws;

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

    std::thread hb_thread([&]() {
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
            break;
        }

        frame_acc.append(rx_buf.data(), bytes_read);
        if (buf_type == WINHTTP_WEB_SOCKET_UTF8_FRAGMENT_BUFFER_TYPE ||
            buf_type == WINHTTP_WEB_SOCKET_BINARY_FRAGMENT_BUFFER_TYPE) {
            continue;
        }

        std::string msg = std::move(frame_acc);
        frame_acc.clear();

        if (auto seq = get_json_int(msg, "s")) {
            last_seq.store(*seq);
        }

        const auto op = get_json_int(msg, "op");
        if (!op) {
            continue;
        }

        if (*op == 10) {
            if (auto hb = get_json_int(msg, "heartbeat_interval")) {
                heartbeat_ms.store(*hb);
            }
            // Intents: GUILDS (1) | GUILD_MESSAGES (512) | MESSAGE_CONTENT (32768) = 33281
            const std::string identify =
                "{\"op\":2,\"d\":{\"token\":\"" + json::escape(token) +
                "\",\"intents\":33281,\"properties\":{\"os\":\"windows\",\"browser\":\"brimstone\",\"device\":\"brimstone\"}}}";
            send_ws_text(identify);
        } else if (*op == 0) {
            const auto event_name = json::get_string(msg, "t");
            if (event_name && *event_name == "READY") {
                std::cout << "Brimstone Discord Gateway READY (bot is online).\n";
            } else if (event_name && *event_name == "MESSAGE_CREATE" && settings_ != nullptr) {
                auto data_obj = json::get_object(msg, "d");
                if (!data_obj) {
                    continue;
                }
                const std::string content = to_lower_gw(trim_gw(json::get_string(*data_obj, "content").value_or("")));
                if (content == "/set-reaction-message") {
                    const auto guild_id = json::get_string(*data_obj, "guild_id");
                    const auto ref_obj = json::get_object(*data_obj, "message_reference");
                    if (guild_id && ref_obj) {
                        const auto target_msg_id = json::get_string(*ref_obj, "message_id");
                        if (target_msg_id && !target_msg_id->empty()) {
                            settings_->add_reaction_message(*guild_id, *target_msg_id);
                            std::cout << "Saved reaction role message " << *target_msg_id
                                      << " for guild " << *guild_id << ".\n";
                        }
                    }
                }
            }
        } else if (*op == 1) {
            int64_t seq = last_seq.load();
            std::string hb_payload = (seq >= 0)
                ? ("{\"op\":1,\"d\":" + std::to_string(seq) + "}")
                : "{\"op\":1,\"d\":null}";
            send_ws_text(hb_payload);
        } else if (*op == 9) {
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
}

} // namespace brimstone::bot
