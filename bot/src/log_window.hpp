#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <cstdint>
#include <functional>
#include <iostream>
#include <mutex>
#include <streambuf>
#include <string>
#include <thread>
#include <unordered_map>

namespace brimstone::bot {

class LogWindow {
public:
    LogWindow() = default;
    ~LogWindow();

    LogWindow(const LogWindow&) = delete;
    LogWindow& operator=(const LogWindow&) = delete;

    bool create(HINSTANCE hInstance, int nCmdShow);
    int run_message_loop();

    // Thread-safe: appends a timestamped line to the live log view.
    void append_log(const std::string& line, bool is_error = false);

    // Thread-safe: updates the local and optional remote web UI ports displayed in the header bar.
    void set_web_port(uint16_t local_port, uint16_t remote_port = 0);

    // Sets callback invoked asynchronously when user clicks "Sync Commands".
    void set_on_sync_commands(std::function<void()> callback);

    // Thread-safe: requests the window to close and exit the message loop.
    void request_close();

private:
    enum ControlId : int {
        IDC_HEADER_STATUS = 2001,
        IDC_SYNC_COMMANDS_BTN,
        IDC_OPEN_WEB_BTN,
        IDC_CLEAR_LOGS_BTN,
        IDC_LOG_EDIT
    };

    static constexpr UINT WM_APP_FLUSH_LOGS = WM_APP + 10;
    static constexpr UINT WM_APP_UPDATE_PORT = WM_APP + 11;

    static LRESULT CALLBACK wnd_proc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
    LRESULT handle_message(UINT msg, WPARAM wParam, LPARAM lParam);

    void create_controls();
    void layout_controls(int client_w, int client_h);
    void flush_pending_logs();

    std::mutex mutex_;
    HWND hwnd_ = nullptr;
    std::string pending_logs_;
    bool flush_posted_ = false;
    uint16_t web_port_ = 0;
    uint16_t remote_web_port_ = 0;
    std::function<void()> on_sync_commands_;

    HFONT font_ui_ = nullptr;
    HFONT font_mono_ = nullptr;
    HBRUSH bg_brush_ = nullptr;
    HBRUSH log_bg_brush_ = nullptr;

    HWND lbl_status_ = nullptr;
    HWND btn_sync_ = nullptr;
    HWND btn_open_web_ = nullptr;
    HWND btn_clear_ = nullptr;
    HWND edit_log_ = nullptr;
};

// Redirects an std::ostream (such as std::cout or std::cerr) to LogWindow line-by-line,
// keeping per-thread line buffers so concurrent logs never interleave mid-line.
class LogStreamRedirector : private std::streambuf {
public:
    LogStreamRedirector(std::ostream& stream, LogWindow& window, bool is_error);
    ~LogStreamRedirector() override;

    LogStreamRedirector(const LogStreamRedirector&) = delete;
    LogStreamRedirector& operator=(const LogStreamRedirector&) = delete;

protected:
    int overflow(int ch) override;
    std::streamsize xsputn(const char* s, std::streamsize count) override;
    int sync() override;

private:
    void append_chars(const char* s, size_t count);

    std::ostream& stream_;
    std::streambuf* prev_buf_ = nullptr;
    LogWindow& window_;
    bool is_error_ = false;
    std::mutex buf_mutex_;
    std::unordered_map<std::thread::id, std::string> line_buffers_;
};

} // namespace brimstone::bot
