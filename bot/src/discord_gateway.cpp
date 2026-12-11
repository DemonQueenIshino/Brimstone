#include "discord_gateway.hpp"
#include "discord_api.hpp"
#include "json_utils.hpp"
#include "settings_store.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <winhttp.h>

#include <algorithm>
#include <iostream>
#include <mutex>
#include <utility>
#include <vector>

namespace brimstone::bot {

namespace {

constexpr wchar_t kDiscordUserAgent[] =
    L"DiscordBot (https://github.com/DemonQueenIshino/Brimstone, 1.0)";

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

} // namespace

DiscordGateway::~DiscordGateway() {
    stop();
}

void DiscordGateway::start(const std::string& token, const std::string& application_id, SettingsStore* settings) {
    stop();
    if (token.empty()) {
        std::cerr << "Cannot start Discord Gateway: bot token is empty.\n";
        return;
    }

    settings_ = settings;
    token_ = token;
    preferred_app_id_ = application_id;
    {
        std::lock_guard<std::mutex> lock(sync_mutex_);
        resolved_app_id_.clear();
        registered_guilds_.clear();
        pending_guilds_.clear();
        full_sync_pending_ = true; // Run full sync immediately on startup
    }
    {
        std::lock_guard<std::mutex> lock(reaction_mutex_);
        pending_reactions_.clear();
    }

    stop_requested_.store(false);
    stop_event_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    sync_worker_ = std::thread(&DiscordGateway::sync_loop, this);
    reaction_worker_ = std::thread(&DiscordGateway::reaction_loop, this);
    worker_ = std::thread(&DiscordGateway::run_loop, this, token);
}

void DiscordGateway::stop() {
    stop_requested_.store(true);
    if (stop_event_) {
        SetEvent(static_cast<HANDLE>(stop_event_));
    }
    sync_cv_.notify_all();
    reaction_cv_.notify_all();
    {
        std::lock_guard<std::mutex> lock(ws_mutex_);
        if (active_ws_) {
            WinHttpCloseHandle(static_cast<HINTERNET>(std::exchange(active_ws_, nullptr)));
        }
    }
    if (worker_.joinable()) {
        worker_.join();
    }
    if (sync_worker_.joinable()) {
        sync_worker_.join();
    }
    if (reaction_worker_.joinable()) {
        reaction_worker_.join();
    }
    if (stop_event_) {
        CloseHandle(static_cast<HANDLE>(stop_event_));
        stop_event_ = nullptr;
    }
}

void DiscordGateway::sync_commands_now() {
    if (stop_requested_.load()) {
        return;
    }
    {
        std::lock_guard<std::mutex> lock(sync_mutex_);
        full_sync_pending_ = true;
    }
    sync_cv_.notify_one();
}

void DiscordGateway::enqueue_guild_registration(const std::string& guild_id, const std::string& guild_name) {
    if (stop_requested_.load() || guild_id.empty()) {
        return;
    }
    {
        std::lock_guard<std::mutex> lock(sync_mutex_);
        if (registered_guilds_.count(guild_id) > 0) {
            return;
        }
        for (const auto& entry : pending_guilds_) {
            if (entry.first == guild_id) {
                return;
            }
        }
        pending_guilds_.emplace_back(guild_id, guild_name);
    }
    sync_cv_.notify_one();
}

void DiscordGateway::sync_loop() {
    while (!stop_requested_.load()) {
        bool do_full_sync = false;
        std::vector<std::pair<std::string, std::string>> guilds_to_check;
        std::string app_id;

        {
            std::unique_lock<std::mutex> lock(sync_mutex_);
            sync_cv_.wait(lock, [this]() {
                return stop_requested_.load() || full_sync_pending_ || !pending_guilds_.empty();
            });
            if (stop_requested_.load()) {
                break;
            }
            if (full_sync_pending_) {
                do_full_sync = true;
                full_sync_pending_ = false;
                pending_guilds_.clear();
            } else {
                guilds_to_check.swap(pending_guilds_);
                app_id = resolved_app_id_;
            }
        }

        if (do_full_sync) {
            CommandSyncResult res = register_context_menu_commands(token_, preferred_app_id_);
            std::lock_guard<std::mutex> lock(sync_mutex_);
            if (!res.application_id.empty()) {
                resolved_app_id_ = res.application_id;
            }
            for (const auto& gid : res.registered_guild_ids) {
                registered_guilds_.insert(gid);
            }
            continue;
        }

        if (!guilds_to_check.empty()) {
            if (app_id.empty()) {
                app_id = resolve_application_id(token_, preferred_app_id_);
                if (!app_id.empty()) {
                    std::lock_guard<std::mutex> lock(sync_mutex_);
                    if (resolved_app_id_.empty()) {
                        resolved_app_id_ = app_id;
                    }
                }
            }
            if (app_id.empty()) {
                continue;
            }

            for (const auto& [gid, gname] : guilds_to_check) {
                if (stop_requested_.load()) {
                    break;
                }
                {
                    std::lock_guard<std::mutex> lock(sync_mutex_);
                    if (registered_guilds_.count(gid) > 0) {
                        continue;
                    }
                }
                if (register_guild_context_menu_command(token_, app_id, gid, gname)) {
                    std::lock_guard<std::mutex> lock(sync_mutex_);
                    registered_guilds_.insert(gid);
                }
            }
        }
    }
}

void DiscordGateway::enqueue_reaction_event(ReactionEvent evt) {
    if (stop_requested_.load()) {
        return;
    }
    {
        std::lock_guard<std::mutex> lock(reaction_mutex_);
        pending_reactions_.push_back(std::move(evt));
    }
    reaction_cv_.notify_one();
}

void DiscordGateway::reaction_loop() {
    while (!stop_requested_.load()) {
        ReactionEvent evt;
        {
            std::unique_lock<std::mutex> lock(reaction_mutex_);
            reaction_cv_.wait(lock, [this]() {
                return stop_requested_.load() || !pending_reactions_.empty();
            });
            if (stop_requested_.load()) {
                break;
            }
            evt = std::move(pending_reactions_.front());
            pending_reactions_.pop_front();
        }

        MemberRolesResult member = fetch_member_roles(token_, evt.guild_id, evt.user_id);
        if (!member.ok || member.is_bot) {
            continue;
        }

        const bool has_role =
            std::find(member.roles.begin(), member.roles.end(), evt.role_id) != member.roles.end();

        if (evt.added) {
            if (has_role) {
                std::cout << "Reaction add ignored: user " << evt.user_id
                          << " already has role " << evt.role_id
                          << " (message " << evt.message_id
                          << ", emoji " << evt.emoji_key << ").\n";
                continue;
            }
            if (add_member_role(token_, evt.guild_id, evt.user_id, evt.role_id)) {
                std::cout << "Granted role " << evt.role_id
                          << " to user " << evt.user_id
                          << " in server " << evt.guild_id
                          << " (message " << evt.message_id
                          << ", emoji " << evt.emoji_key << ").\n";
            }
        } else {
            if (!has_role) {
                std::cout << "Reaction remove ignored: user " << evt.user_id
                          << " does not have role " << evt.role_id
                          << " (message " << evt.message_id
                          << ", emoji " << evt.emoji_key << ").\n";
                continue;
            }
            if (remove_member_role(token_, evt.guild_id, evt.user_id, evt.role_id)) {
                std::cout << "Removed role " << evt.role_id
                          << " from user " << evt.user_id
                          << " in server " << evt.guild_id
                          << " (message " << evt.message_id
                          << ", emoji " << evt.emoji_key << ").\n";
            }
        }
    }
}

void DiscordGateway::run_loop(std::string token) {
    while (!stop_requested_.load()) {
        std::cout << "Connecting to Discord Gateway (wss://gateway.discord.gg/?v=10&encoding=json)...\n";

        bool fatal_auth_error = false;
        {
            ScopedHInternetGw session(WinHttpOpen(
                kDiscordUserAgent,
                WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                WINHTTP_NO_PROXY_NAME,
                WINHTTP_NO_PROXY_BYPASS,
                0));
            if (!session) {
                std::cerr << "Gateway WinHttpOpen failed (" << GetLastError() << ").\n";
            } else {
                ScopedHInternetGw connect(WinHttpConnect(session, L"gateway.discord.gg", INTERNET_DEFAULT_HTTPS_PORT, 0));
                if (!connect) {
                    std::cerr << "Gateway WinHttpConnect failed (" << GetLastError() << ").\n";
                } else {
                    ScopedHInternetGw request(WinHttpOpenRequest(
                        connect,
                        L"GET",
                        L"/?v=10&encoding=json",
                        nullptr,
                        WINHTTP_NO_REFERER,
                        WINHTTP_DEFAULT_ACCEPT_TYPES,
                        WINHTTP_FLAG_SECURE));

                    if (!request ||
                        !WinHttpSetOption(request, WINHTTP_OPTION_UPGRADE_TO_WEB_SOCKET, nullptr, 0) ||
                        !WinHttpSendRequest(request, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) ||
                        !WinHttpReceiveResponse(request, nullptr)) {
                        if (!stop_requested_.load()) {
                            std::cerr << "Gateway WebSocket handshake failed (" << GetLastError() << ").\n";
                        }
                    } else {
                        HINTERNET ws = WinHttpWebSocketCompleteUpgrade(request, 0);
                        if (!ws) {
                            if (!stop_requested_.load()) {
                                std::cerr << "Gateway WebSocket upgrade failed (" << GetLastError() << ").\n";
                            }
                        } else {
                            bool accepted = false;
                            {
                                std::lock_guard<std::mutex> lock(ws_mutex_);
                                if (stop_requested_.load()) {
                                    WinHttpCloseHandle(ws);
                                } else {
                                    active_ws_ = ws;
                                    accepted = true;
                                }
                            }

                            if (accepted) {
                                HANDLE conn_stop = CreateEventW(nullptr, TRUE, FALSE, nullptr);
                                std::atomic<bool> conn_closing{false};
                                std::atomic<int64_t> last_seq{-1};
                                std::atomic<int64_t> heartbeat_ms{41250};

                                std::mutex send_mutex;
                                auto send_ws_text = [&](const std::string& payload) -> bool {
                                    std::lock_guard<std::mutex> send_lock(send_mutex);
                                    std::lock_guard<std::mutex> ws_lock(ws_mutex_);
                                    if (stop_requested_.load() || conn_closing.load() || !active_ws_) {
                                        return false;
                                    }
                                    DWORD err = WinHttpWebSocketSend(
                                        static_cast<HINTERNET>(active_ws_),
                                        WINHTTP_WEB_SOCKET_UTF8_MESSAGE_BUFFER_TYPE,
                                        const_cast<char*>(payload.data()),
                                        static_cast<DWORD>(payload.size()));
                                    return err == ERROR_SUCCESS;
                                };

                                std::thread hb_thread([&]() {
                                    HANDLE wait_handles[2] = {
                                        static_cast<HANDLE>(stop_event_),
                                        conn_stop
                                    };
                                    while (!stop_requested_.load() && !conn_closing.load()) {
                                        DWORD interval = static_cast<DWORD>(heartbeat_ms.load());
                                        if (interval < 5000) {
                                            interval = 5000;
                                        }
                                        DWORD wait_res = WaitForMultipleObjects(2, wait_handles, FALSE, interval);
                                        if (wait_res == WAIT_OBJECT_0 || wait_res == WAIT_OBJECT_0 + 1 ||
                                            stop_requested_.load() || conn_closing.load()) {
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
                                std::string bot_user_id;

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
                                        USHORT close_status = 0;
                                        char reason_buf[128]{};
                                        DWORD reason_consumed = 0;
                                        if (WinHttpWebSocketQueryCloseStatus(
                                                ws,
                                                &close_status,
                                                reason_buf,
                                                sizeof(reason_buf) - 1,
                                                &reason_consumed) == ERROR_SUCCESS) {
                                            std::string reason(reason_buf, reason_consumed);
                                            std::cerr << "Discord Gateway closed connection (code "
                                                      << close_status
                                                      << (reason.empty() ? "" : (": " + reason))
                                                      << ").\n";
                                            if (close_status == 4004) {
                                                fatal_auth_error = true;
                                            }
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
                                        if (auto d_obj = json::get_object(msg, "d")) {
                                            if (auto hb = json::get_int(*d_obj, "heartbeat_interval")) {
                                                heartbeat_ms.store(*hb);
                                            }
                                        }
                                        // Intents: GUILDS (1) | GUILD_MESSAGE_REACTIONS (1024) = 1025
                                        // Delivers READY, GUILD_CREATE, INTERACTION_CREATE,
                                        // MESSAGE_REACTION_ADD, and MESSAGE_REACTION_REMOVE.
                                        const std::string identify =
                                            "{\"op\":2,\"d\":{\"token\":\"" + json::escape(token) +
                                            "\",\"intents\":1025,\"properties\":{\"os\":\"windows\",\"browser\":\"brimstone\",\"device\":\"brimstone\"}}}";
                                        send_ws_text(identify);
                                    } else if (*op == 0) {
                                        const auto event_name = json::get_string(msg, "t");
                                        if (!event_name) {
                                            continue;
                                        }

                                        if (*event_name == "READY") {
                                            std::string ready_app_id;
                                            if (auto d_obj = json::get_object(msg, "d")) {
                                                if (auto app_obj = json::get_object(*d_obj, "application")) {
                                                    ready_app_id = json::get_string(*app_obj, "id").value_or("");
                                                }
                                                if (auto user_obj = json::get_object(*d_obj, "user")) {
                                                    bot_user_id = json::get_string(*user_obj, "id").value_or("");
                                                }
                                            }
                                            if (!ready_app_id.empty()) {
                                                std::lock_guard<std::mutex> lock(sync_mutex_);
                                                if (resolved_app_id_.empty()) {
                                                    resolved_app_id_ = ready_app_id;
                                                }
                                            }
                                            std::cout << "Discord Gateway READY (bot is online and listening for interactions and reactions).\n";
                                        } else if (*event_name == "GUILD_CREATE") {
                                            if (auto d_obj = json::get_object(msg, "d")) {
                                                const std::string gid = json::get_string(*d_obj, "id").value_or("");
                                                const std::string gname = json::get_string(*d_obj, "name").value_or("");
                                                const bool unavail = json::get_bool(*d_obj, "unavailable").value_or(false);
                                                if (!gid.empty() && !unavail) {
                                                    if (settings_ != nullptr && !gname.empty()) {
                                                        settings_->set_guild_name(gid, gname);
                                                    }
                                                    enqueue_guild_registration(gid, gname);
                                                }
                                            }
                                        } else if (*event_name == "INTERACTION_CREATE" && settings_ != nullptr) {
                                            auto data_obj = json::get_object(msg, "d");
                                            if (!data_obj) {
                                                continue;
                                            }
                                            const auto interaction_id = json::get_string(*data_obj, "id");
                                            const auto interaction_token = json::get_string(*data_obj, "token");
                                            const auto guild_id = json::get_string(*data_obj, "guild_id");
                                            const auto cmd_data = json::get_object(*data_obj, "data");
                                            if (!cmd_data || !interaction_id || !interaction_token) {
                                                continue;
                                            }

                                            const auto cmd_name = json::get_string(*cmd_data, "name");
                                            const auto target_msg_id = json::get_string(*cmd_data, "target_id");
                                            if (cmd_name && *cmd_name == "Set Reaction Message") {
                                                if (guild_id && target_msg_id && !target_msg_id->empty()) {
                                                    std::string channel_id = json::get_string(*data_obj, "channel_id").value_or("");
                                                    if (auto resolved = json::get_object(*cmd_data, "resolved")) {
                                                        if (auto messages = json::get_object(*resolved, "messages")) {
                                                            if (auto target_msg = json::get_object(*messages, *target_msg_id)) {
                                                                if (auto ch = json::get_string(*target_msg, "channel_id")) {
                                                                    channel_id = *ch;
                                                                }
                                                            }
                                                        }
                                                    }

                                                    settings_->add_reaction_message(*guild_id, *target_msg_id, channel_id);
                                                    std::cout << "Saved reaction role message " << *target_msg_id
                                                              << (channel_id.empty() ? "" : (" (channel " + channel_id + ")"))
                                                              << " for server " << *guild_id << ".\n";

                                                    std::string reply_text =
                                                        "Saved message `" + *target_msg_id + "` as a reaction role message.";
                                                    std::thread([id = *interaction_id, tok = *interaction_token, reply_text]() {
                                                        send_interaction_reply(id, tok, reply_text, true);
                                                    }).detach();
                                                } else {
                                                    std::cerr << "Received 'Set Reaction Message' outside a guild or without target_id.\n";
                                                }
                                            } else if (cmd_name && *cmd_name == "Remove Reaction Message") {
                                                if (guild_id && target_msg_id && !target_msg_id->empty()) {
                                                    const bool removed = settings_->remove_reaction_message(*guild_id, *target_msg_id);
                                                    if (removed) {
                                                        std::cout << "Removed reaction role message " << *target_msg_id
                                                                  << " from server " << *guild_id << ".\n";
                                                    } else {
                                                        std::cout << "Message " << *target_msg_id
                                                                  << " was not in the reaction role list for server " << *guild_id << ".\n";
                                                    }

                                                    std::string reply_text = removed
                                                        ? ("Removed message `" + *target_msg_id + "` from reaction role messages.")
                                                        : ("Message `" + *target_msg_id + "` is not currently set as a reaction role message.");
                                                    std::thread([id = *interaction_id, tok = *interaction_token, reply_text]() {
                                                        send_interaction_reply(id, tok, reply_text, true);
                                                    }).detach();
                                                } else {
                                                    std::cerr << "Received 'Remove Reaction Message' outside a guild or without target_id.\n";
                                                }
                                            }
                                        } else if ((*event_name == "MESSAGE_REACTION_ADD" ||
                                                    *event_name == "MESSAGE_REACTION_REMOVE") &&
                                                   settings_ != nullptr) {
                                            auto data_obj = json::get_object(msg, "d");
                                            if (!data_obj) {
                                                continue;
                                            }
                                            const std::string guild_id = json::get_string(*data_obj, "guild_id").value_or("");
                                            const std::string message_id = json::get_string(*data_obj, "message_id").value_or("");
                                            const std::string channel_id = json::get_string(*data_obj, "channel_id").value_or("");
                                            const std::string user_id = json::get_string(*data_obj, "user_id").value_or("");
                                            if (guild_id.empty() || message_id.empty() || user_id.empty()) {
                                                continue;
                                            }
                                            if (!bot_user_id.empty() && user_id == bot_user_id) {
                                                continue;
                                            }
                                            if (auto member_obj = json::get_object(*data_obj, "member")) {
                                                if (auto user_obj = json::get_object(*member_obj, "user")) {
                                                    if (json::get_bool(*user_obj, "bot").value_or(false)) {
                                                        continue;
                                                    }
                                                }
                                            }

                                            auto emoji_obj = json::get_object(*data_obj, "emoji");
                                            if (!emoji_obj) {
                                                continue;
                                            }
                                            const std::string emoji_id = json::get_string(*emoji_obj, "id").value_or("");
                                            const std::string emoji_name = json::get_string(*emoji_obj, "name").value_or("");
                                            if (emoji_id.empty() && emoji_name.empty()) {
                                                continue;
                                            }

                                            const std::string emoji_key = make_emoji_key(emoji_id, emoji_name);
                                            const std::string role_id = settings_->find_reaction_role_tie(
                                                guild_id, message_id, emoji_key, channel_id);
                                            if (role_id.empty()) {
                                                continue;
                                            }

                                            ReactionEvent evt;
                                            evt.added = (*event_name == "MESSAGE_REACTION_ADD");
                                            evt.guild_id = guild_id;
                                            evt.message_id = message_id;
                                            evt.user_id = user_id;
                                            evt.emoji_key = emoji_key;
                                            evt.role_id = role_id;
                                            enqueue_reaction_event(std::move(evt));
                                        }
                                    } else if (*op == 1) {
                                        int64_t seq = last_seq.load();
                                        std::string hb_payload = (seq >= 0)
                                            ? ("{\"op\":1,\"d\":" + std::to_string(seq) + "}")
                                            : "{\"op\":1,\"d\":null}";
                                        send_ws_text(hb_payload);
                                    } else if (*op == 7) {
                                        std::cout << "Discord Gateway requested reconnect (op 7).\n";
                                        break;
                                    } else if (*op == 9) {
                                        std::cerr << "Discord Gateway session invalidated (op 9); re-identifying...\n";
                                        break;
                                    }
                                }

                                conn_closing.store(true);
                                if (conn_stop) {
                                    SetEvent(conn_stop);
                                }
                                if (hb_thread.joinable()) {
                                    hb_thread.join();
                                }
                                if (conn_stop) {
                                    CloseHandle(conn_stop);
                                }
                                {
                                    std::lock_guard<std::mutex> lock(ws_mutex_);
                                    if (active_ws_) {
                                        WinHttpCloseHandle(static_cast<HINTERNET>(std::exchange(active_ws_, nullptr)));
                                    }
                                }
                            }
                        }
                    }
                }
            }
        }

        if (stop_requested_.load() || fatal_auth_error) {
            break;
        }

        std::cout << "Reconnecting to Discord Gateway in 3 seconds...\n";
        if (WaitForSingleObject(static_cast<HANDLE>(stop_event_), 3000) == WAIT_OBJECT_0) {
            break;
        }
    }
}

} // namespace brimstone::bot
