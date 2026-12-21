#include "bot_config.hpp"
#include "discord_api.hpp"
#include "discord_gateway.hpp"
#include "http_server.hpp"
#include "log_window.hpp"
#include "settings_store.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <shellapi.h>

#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <memory>
#include <string>
#include <thread>

namespace {

std::filesystem::path get_exe_dir() {
    wchar_t buf[MAX_PATH]{};
    DWORD len = GetModuleFileNameW(nullptr, buf, MAX_PATH);
    if (len == 0 || len >= MAX_PATH) {
        return std::filesystem::current_path();
    }
    return std::filesystem::path(buf).parent_path();
}

void open_frontend_in_browser(uint16_t port) {
    std::wstring url = L"http://localhost:" + std::to_wstring(port);
    ShellExecuteW(nullptr, L"open", url.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
}

bool is_launched_by_launcher() {
    wchar_t buf[8]{};
    DWORD len = GetEnvironmentVariableW(L"BRIMSTONE_LAUNCHED_BY_LAUNCHER", buf, 8);
    return len == 1 && buf[0] == L'1';
}

HANDLE open_launcher_stop_event() {
    wchar_t buf[256]{};
    DWORD len = GetEnvironmentVariableW(L"BRIMSTONE_STOP_EVENT", buf, 256);
    if (len == 0 || len >= 256) {
        return nullptr;
    }
    return OpenEventW(SYNCHRONIZE, FALSE, buf);
}

} // namespace

int WINAPI wWinMain(HINSTANCE hInstance, HINSTANCE, PWSTR, int nCmdShow) {
    SetProcessDPIAware();

    if (!is_launched_by_launcher()) {
        MessageBoxW(nullptr, L"please run via launcher", L"Brimstone", MB_OK | MB_ICONERROR);
        return 1;
    }

    brimstone::bot::LogWindow log_window;
    if (!log_window.create(hInstance, nCmdShow)) {
        MessageBoxW(nullptr, L"Failed to create Brimstone Bot Live Logs window.", L"Brimstone Bot Error", MB_OK | MB_ICONERROR);
        return 1;
    }

    int exit_code = 0;
    {
        brimstone::bot::LogStreamRedirector cout_redir(std::cout, log_window, false);
        brimstone::bot::LogStreamRedirector cerr_redir(std::cerr, log_window, true);

        std::cout << "Starting Brimstone Bot...\n";

        const std::filesystem::path exe_dir = get_exe_dir();
        const std::string ini_path = (exe_dir / "brimstone.ini").u8string();

        brimstone::bot::WebConfig cfg = brimstone::bot::load_web_config(ini_path);
        cfg.web_root = (exe_dir / "web").u8string();
        cfg.settings_dir = (exe_dir / "guildsettings").u8string();

        if (!cfg.application_id.empty()) {
            std::cout << "Configured Application ID: " << cfg.application_id << "\n";
        }

        brimstone::bot::SettingsStore settings(cfg.settings_dir);
        brimstone::bot::DiscordGateway gateway;
        brimstone::bot::HttpServer server(cfg, settings, brimstone::bot::HttpServerMode::Local);

        if (!server.start_listening()) {
            std::string err = server.last_error();
            std::cerr << err << "\n";
            std::wstring werr(err.begin(), err.end());
            MessageBoxW(nullptr, werr.c_str(), L"Brimstone Bot Error", MB_OK | MB_ICONERROR);
            return 1;
        }

        std::unique_ptr<brimstone::bot::HttpServer> remote_server;
        std::thread remote_http_thread;
        uint16_t remote_port = 0;
        if (cfg.remote_enabled) {
            remote_server = std::make_unique<brimstone::bot::HttpServer>(
                cfg, settings, brimstone::bot::HttpServerMode::Remote, server.bound_port());
            if (remote_server->start_listening()) {
                remote_port = remote_server->bound_port();
                remote_http_thread = std::thread(&brimstone::bot::HttpServer::run, remote_server.get());
            } else {
                std::cerr << "Warning: could not start Remote Web UI ("
                          << remote_server->last_error() << ")\n";
                remote_server.reset();
            }
        }

        log_window.set_web_port(server.bound_port(), remote_port);
        log_window.set_on_sync_commands([&gateway]() {
            gateway.sync_commands_now();
        });

        HANDLE local_exit_event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        HANDLE launcher_stop_event = open_launcher_stop_event();
        std::thread stop_watcher;
        if (launcher_stop_event && local_exit_event) {
            stop_watcher = std::thread([launcher_stop_event, local_exit_event, &log_window]() {
                HANDLE handles[2] = { launcher_stop_event, local_exit_event };
                DWORD res = WaitForMultipleObjects(2, handles, FALSE, INFINITE);
                if (res == WAIT_OBJECT_0) {
                    log_window.request_close();
                }
            });
        }

        std::thread http_thread(&brimstone::bot::HttpServer::run, &server);
        gateway.start(cfg.bot_token, cfg.application_id, &settings);
        open_frontend_in_browser(server.bound_port());

        exit_code = log_window.run_message_loop();

        std::cout << "Shutting down Brimstone Bot...\n";

        // Failsafe watchdog so no hung WinHTTP or socket call can keep BrimstoneBot.exe alive after window close.
        std::thread([]() {
            Sleep(3000);
            ExitProcess(0);
        }).detach();

        if (local_exit_event) {
            SetEvent(local_exit_event);
        }
        if (stop_watcher.joinable()) {
            stop_watcher.join();
        }
        if (launcher_stop_event) {
            CloseHandle(launcher_stop_event);
        }
        if (local_exit_event) {
            CloseHandle(local_exit_event);
        }

        server.stop();
        if (remote_server) {
            remote_server->stop();
        }
        gateway.stop();
        if (http_thread.joinable()) {
            http_thread.join();
        }
        if (remote_http_thread.joinable()) {
            remote_http_thread.join();
        }
        brimstone::bot::shutdown_discord_api();
    }

    return exit_code;
}
