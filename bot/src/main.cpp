#include "bot_config.hpp"
#include "discord_gateway.hpp"
#include "http_server.hpp"
#include "settings_store.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <shellapi.h>

#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <string>

namespace {

brimstone::bot::HttpServer* g_server = nullptr;
brimstone::bot::DiscordGateway* g_gateway = nullptr;

BOOL WINAPI console_ctrl_handler(DWORD ctrl_type) {
    if (ctrl_type == CTRL_C_EVENT || ctrl_type == CTRL_CLOSE_EVENT || ctrl_type == CTRL_BREAK_EVENT) {
        if (g_gateway) {
            g_gateway->stop();
        }
        if (g_server) {
            g_server->stop();
        }
        return TRUE;
    }
    return FALSE;
}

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

} // namespace

int main() {
    if (!is_launched_by_launcher()) {
        std::cerr << "please run via launcher\n";
        MessageBoxW(nullptr, L"please run via launcher", L"Brimstone", MB_OK | MB_ICONERROR);
        return 1;
    }

    const std::filesystem::path exe_dir = get_exe_dir();
    const std::string ini_path = (exe_dir / "brimstone.ini").u8string();

    brimstone::bot::WebConfig cfg = brimstone::bot::load_web_config(ini_path);
    cfg.web_root = (exe_dir / "web").u8string();
    cfg.settings_ini = (exe_dir / "guild_settings.ini").u8string();

    brimstone::bot::SettingsStore settings(cfg.settings_ini);
    brimstone::bot::DiscordGateway gateway;
    brimstone::bot::HttpServer server(cfg, settings);

    g_gateway = &gateway;
    g_server = &server;
    SetConsoleCtrlHandler(console_ctrl_handler, TRUE);

    if (!server.start_listening()) {
        std::string err = server.last_error();
        std::wstring werr(err.begin(), err.end());
        MessageBoxW(nullptr, werr.c_str(), L"Brimstone Bot Error", MB_OK | MB_ICONERROR);
        return 1;
    }

    gateway.start(cfg.bot_token, &settings);
    open_frontend_in_browser(server.bound_port());
    server.run();

    gateway.stop();
    g_gateway = nullptr;
    g_server = nullptr;
    return 0;
}
