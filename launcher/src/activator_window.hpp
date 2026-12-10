#pragma once

#include "bot_runner.hpp"
#include "config_ini.hpp"
#include "discord_client.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <atomic>
#include <string>
#include <thread>

namespace brimstone {

class ActivatorWindow {
public:
    explicit ActivatorWindow(std::string ini_path);
    ~ActivatorWindow();

    ActivatorWindow(const ActivatorWindow&) = delete;
    ActivatorWindow& operator=(const ActivatorWindow&) = delete;

    // Creates and shows the popup window. Returns false on failure.
    bool create(HINSTANCE hInstance, int nCmdShow);

    // Runs the Win32 message loop until the window is closed.
    int run_message_loop();

private:
    enum class ScreenMode {
        Login,
        Running
    };

    enum ControlId : int {
        IDC_HEADER_TITLE = 1001,
        IDC_SUBTITLE,
        IDC_TOKEN_LABEL,
        IDC_TOKEN_EDIT,
        IDC_SHOW_TOKEN_CHK,
        IDC_APPID_LABEL,
        IDC_APPID_EDIT,
        IDC_CONNECT_BTN,
        IDC_STATUS_TEXT,

        IDC_RUNNING_BOT_INFO,
        IDC_RUNNING_STATUS,
        IDC_RUNNING_INI_INFO,
        IDC_STOP_START_BTN,
        IDC_CHANGE_TOKEN_BTN
    };

    static constexpr UINT WM_APP_VALIDATION_DONE = WM_APP + 1;
    static constexpr UINT WM_APP_BOT_STATUS = WM_APP + 2;

    static LRESULT CALLBACK wnd_proc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
    LRESULT handle_message(UINT msg, WPARAM wParam, LPARAM lParam);

    void create_controls();
    void update_layout_visibility();
    void set_status_text(const std::string& text, bool is_error, bool is_success = false);
    void begin_validation(const BotConfig& candidate, bool from_startup);
    void on_connect_clicked();
    void on_stop_start_clicked();
    void on_change_token_clicked();
    void on_show_token_toggled();

    std::string ini_path_;
    bool ini_exists_ = false;
    BotConfig saved_config_;
    TokenValidationResult last_identity_;
    BotRunner bot_runner_;

    HWND hwnd_ = nullptr;
    HFONT font_regular_ = nullptr;
    HFONT font_title_ = nullptr;
    HBRUSH bg_brush_ = nullptr;

    // Login screen controls
    HWND lbl_title_ = nullptr;
    HWND lbl_subtitle_ = nullptr;
    HWND lbl_token_ = nullptr;
    HWND edit_token_ = nullptr;
    HWND chk_show_token_ = nullptr;
    HWND lbl_appid_ = nullptr;
    HWND edit_appid_ = nullptr;
    HWND btn_connect_ = nullptr;
    HWND lbl_status_ = nullptr;

    // Running screen controls
    HWND lbl_bot_info_ = nullptr;
    HWND lbl_running_status_ = nullptr;
    HWND lbl_ini_info_ = nullptr;
    HWND btn_stop_start_ = nullptr;
    HWND btn_change_token_ = nullptr;

    ScreenMode mode_ = ScreenMode::Login;
    bool status_is_error_ = false;
    bool status_is_success_ = false;
    std::atomic<bool> validating_{false};
    std::thread validation_thread_;
};

} // namespace brimstone
