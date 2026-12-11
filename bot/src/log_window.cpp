#include "log_window.hpp"

#include <commctrl.h>
#include <shellapi.h>

#include <cstdio>
#include <utility>
#include <vector>

namespace brimstone::bot {

namespace {

constexpr wchar_t kLogWindowClass[] = L"BrimstoneBotLogWindowClass";
constexpr int kDefaultWidth = 780;
constexpr int kDefaultHeight = 480;
constexpr int kMinWidth = 520;
constexpr int kMinHeight = 300;
constexpr int kToolbarHeight = 46;

std::wstring utf8_to_wide_lw(const std::string& s) {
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

std::string current_time_prefix() {
    SYSTEMTIME st{};
    GetLocalTime(&st);
    char buf[16];
    std::snprintf(buf, sizeof(buf), "[%02u:%02u:%02u] ", st.wHour, st.wMinute, st.wSecond);
    return std::string(buf);
}

std::string normalize_crlf(const std::string& s) {
    std::string out;
    out.reserve(s.size() + 4);
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '\r') {
            continue;
        }
        if (s[i] == '\n') {
            out += "\r\n";
        } else {
            out += s[i];
        }
    }
    return out;
}

} // namespace

LogWindow::~LogWindow() {
    if (font_ui_) {
        DeleteObject(font_ui_);
    }
    if (font_mono_) {
        DeleteObject(font_mono_);
    }
    if (bg_brush_) {
        DeleteObject(bg_brush_);
    }
    if (log_bg_brush_) {
        DeleteObject(log_bg_brush_);
    }
}

bool LogWindow::create(HINSTANCE hInstance, int nCmdShow) {
    INITCOMMONCONTROLSEX icex{};
    icex.dwSize = sizeof(icex);
    icex.dwICC = ICC_STANDARD_CLASSES;
    InitCommonControlsEx(&icex);

    bg_brush_ = CreateSolidBrush(RGB(28, 30, 36));
    log_bg_brush_ = CreateSolidBrush(RGB(14, 16, 20));

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = &LogWindow::wnd_proc;
    wc.hInstance = hInstance;
    wc.hIcon = LoadIconW(nullptr, IDI_APPLICATION);
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = bg_brush_;
    wc.lpszClassName = kLogWindowClass;
    wc.hIconSm = LoadIconW(nullptr, IDI_APPLICATION);

    RegisterClassExW(&wc);

    const DWORD style = WS_OVERLAPPEDWINDOW;
    RECT rc{0, 0, kDefaultWidth, kDefaultHeight};
    AdjustWindowRectEx(&rc, style, FALSE, 0);
    const int win_w = rc.right - rc.left;
    const int win_h = rc.bottom - rc.top;

    RECT work_area{};
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &work_area, 0);
    const int x = work_area.left + ((work_area.right - work_area.left) - win_w) / 2;
    const int y = work_area.top + ((work_area.bottom - work_area.top) - win_h) / 2;

    HWND created = CreateWindowExW(
        0,
        kLogWindowClass,
        L"Brimstone Bot \x2014 Live Logs",
        style,
        x, y, win_w, win_h,
        nullptr,
        nullptr,
        hInstance,
        this);

    if (!created) {
        return false;
    }

    ShowWindow(created, nCmdShow);
    UpdateWindow(created);
    return true;
}

int LogWindow::run_message_loop() {
    MSG msg{};
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    return static_cast<int>(msg.wParam);
}

void LogWindow::append_log(const std::string& line, bool is_error) {
    if (line.empty()) {
        return;
    }

    std::string formatted = current_time_prefix();
    if (is_error &&
        line.rfind("[ERROR]", 0) != 0 &&
        line.rfind("[WARN]", 0) != 0) {
        formatted += "[ERROR] ";
    }
    formatted += normalize_crlf(line);
    if (formatted.size() < 2 || formatted.substr(formatted.size() - 2) != "\r\n") {
        formatted += "\r\n";
    }

    HWND target = nullptr;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        pending_logs_ += formatted;
        if (hwnd_ && !flush_posted_) {
            flush_posted_ = true;
            target = hwnd_;
        }
    }
    if (target) {
        PostMessageW(target, WM_APP_FLUSH_LOGS, 0, 0);
    }
}

void LogWindow::set_web_port(uint16_t local_port, uint16_t remote_port) {
    HWND target = nullptr;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        web_port_ = local_port;
        remote_web_port_ = remote_port;
        target = hwnd_;
    }
    if (target) {
        PostMessageW(target, WM_APP_UPDATE_PORT, static_cast<WPARAM>(local_port), static_cast<LPARAM>(remote_port));
    }
}

void LogWindow::set_on_sync_commands(std::function<void()> callback) {
    std::lock_guard<std::mutex> lock(mutex_);
    on_sync_commands_ = std::move(callback);
}

void LogWindow::request_close() {
    HWND target = nullptr;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        target = hwnd_;
    }
    if (target) {
        PostMessageW(target, WM_CLOSE, 0, 0);
    }
}

LRESULT CALLBACK LogWindow::wnd_proc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    LogWindow* self = nullptr;
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
        self = static_cast<LogWindow*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        {
            std::lock_guard<std::mutex> lock(self->mutex_);
            self->hwnd_ = hwnd;
        }
    } else {
        self = reinterpret_cast<LogWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }

    if (self) {
        return self->handle_message(msg, wParam, lParam);
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

LRESULT LogWindow::handle_message(UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
        case WM_CREATE: {
            create_controls();
            RECT rc{};
            GetClientRect(hwnd_, &rc);
            layout_controls(rc.right - rc.left, rc.bottom - rc.top);

            uint16_t port = 0;
            uint16_t remote_port = 0;
            bool has_pending = false;
            {
                std::lock_guard<std::mutex> lock(mutex_);
                port = web_port_;
                remote_port = remote_web_port_;
                if (!pending_logs_.empty() && !flush_posted_) {
                    flush_posted_ = true;
                    has_pending = true;
                }
            }
            if (port != 0) {
                PostMessageW(hwnd_, WM_APP_UPDATE_PORT, static_cast<WPARAM>(port), static_cast<LPARAM>(remote_port));
            }
            if (has_pending) {
                PostMessageW(hwnd_, WM_APP_FLUSH_LOGS, 0, 0);
            }
            return 0;
        }

        case WM_SIZE: {
            const int client_w = LOWORD(lParam);
            const int client_h = HIWORD(lParam);
            layout_controls(client_w, client_h);
            return 0;
        }

        case WM_GETMINMAXINFO: {
            auto* mmi = reinterpret_cast<MINMAXINFO*>(lParam);
            mmi->ptMinTrackSize.x = kMinWidth;
            mmi->ptMinTrackSize.y = kMinHeight;
            return 0;
        }

        case WM_COMMAND: {
            const int id = LOWORD(wParam);
            const int code = HIWORD(wParam);
            if (code == BN_CLICKED) {
                if (id == IDC_CLEAR_LOGS_BTN) {
                    SetWindowTextW(edit_log_, L"");
                    return 0;
                }
                if (id == IDC_OPEN_WEB_BTN) {
                    uint16_t port = 0;
                    {
                        std::lock_guard<std::mutex> lock(mutex_);
                        port = web_port_;
                    }
                    if (port > 0) {
                        std::wstring url = L"http://localhost:" + std::to_wstring(port);
                        ShellExecuteW(nullptr, L"open", url.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
                    }
                    return 0;
                }
                if (id == IDC_SYNC_COMMANDS_BTN) {
                    std::function<void()> cb;
                    {
                        std::lock_guard<std::mutex> lock(mutex_);
                        cb = on_sync_commands_;
                    }
                    if (cb) {
                        cb();
                    }
                    return 0;
                }
            }
            break;
        }

        case WM_CTLCOLORSTATIC: {
            HDC hdc = reinterpret_cast<HDC>(wParam);
            HWND ctrl = reinterpret_cast<HWND>(lParam);
            if (ctrl == edit_log_) {
                SetTextColor(hdc, RGB(230, 234, 240));
                SetBkColor(hdc, RGB(14, 16, 20));
                return reinterpret_cast<LRESULT>(log_bg_brush_);
            }
            SetTextColor(hdc, RGB(220, 224, 232));
            SetBkMode(hdc, TRANSPARENT);
            return reinterpret_cast<LRESULT>(bg_brush_);
        }

        case WM_APP_FLUSH_LOGS:
            flush_pending_logs();
            return 0;

        case WM_APP_UPDATE_PORT: {
            const uint16_t port = static_cast<uint16_t>(wParam);
            const uint16_t remote_port = static_cast<uint16_t>(lParam);
            if (port > 0) {
                std::wstring text = (remote_port > 0)
                    ? (L"Brimstone Active \x2014 Local: http://localhost:" + std::to_wstring(port) +
                       L" | Remote: port " + std::to_wstring(remote_port))
                    : (L"Brimstone Active \x2014 Dashboard: http://localhost:" + std::to_wstring(port));
                SetWindowTextW(lbl_status_, text.c_str());
                EnableWindow(btn_open_web_, TRUE);
            }
            return 0;
        }

        case WM_CLOSE:
            DestroyWindow(hwnd_);
            return 0;

        case WM_DESTROY: {
            {
                std::lock_guard<std::mutex> lock(mutex_);
                hwnd_ = nullptr;
            }
            PostQuitMessage(0);
            return 0;
        }
    }

    return DefWindowProcW(hwnd_, msg, wParam, lParam);
}

void LogWindow::create_controls() {
    font_ui_ = CreateFontW(
        -14, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
        DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
        CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Segoe UI");

    font_mono_ = CreateFontW(
        -14, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
        DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
        CLEARTYPE_QUALITY, FIXED_PITCH | FF_MODERN, L"Consolas");

    lbl_status_ = CreateWindowExW(
        0, L"STATIC", L"Brimstone Bot \x2014 Starting...",
        WS_CHILD | WS_VISIBLE | SS_LEFTNOWORDWRAP,
        12, 14, 340, 20, hwnd_,
        reinterpret_cast<HMENU>(static_cast<INT_PTR>(IDC_HEADER_STATUS)),
        GetModuleHandleW(nullptr), nullptr);
    SendMessageW(lbl_status_, WM_SETFONT, reinterpret_cast<WPARAM>(font_ui_), TRUE);

    btn_sync_ = CreateWindowExW(
        0, L"BUTTON", L"Sync Commands",
        WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
        0, 9, 124, 28, hwnd_,
        reinterpret_cast<HMENU>(static_cast<INT_PTR>(IDC_SYNC_COMMANDS_BTN)),
        GetModuleHandleW(nullptr), nullptr);
    SendMessageW(btn_sync_, WM_SETFONT, reinterpret_cast<WPARAM>(font_ui_), TRUE);

    btn_open_web_ = CreateWindowExW(
        0, L"BUTTON", L"Open Dashboard",
        WS_CHILD | WS_VISIBLE | WS_TABSTOP | WS_DISABLED | BS_PUSHBUTTON,
        0, 9, 124, 28, hwnd_,
        reinterpret_cast<HMENU>(static_cast<INT_PTR>(IDC_OPEN_WEB_BTN)),
        GetModuleHandleW(nullptr), nullptr);
    SendMessageW(btn_open_web_, WM_SETFONT, reinterpret_cast<WPARAM>(font_ui_), TRUE);

    btn_clear_ = CreateWindowExW(
        0, L"BUTTON", L"Clear",
        WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
        0, 9, 72, 28, hwnd_,
        reinterpret_cast<HMENU>(static_cast<INT_PTR>(IDC_CLEAR_LOGS_BTN)),
        GetModuleHandleW(nullptr), nullptr);
    SendMessageW(btn_clear_, WM_SETFONT, reinterpret_cast<WPARAM>(font_ui_), TRUE);

    edit_log_ = CreateWindowExW(
        WS_EX_CLIENTEDGE, L"EDIT", L"",
        WS_CHILD | WS_VISIBLE | WS_VSCROLL | WS_TABSTOP |
            ES_MULTILINE | ES_AUTOVSCROLL | ES_READONLY,
        0, kToolbarHeight, kDefaultWidth, kDefaultHeight - kToolbarHeight, hwnd_,
        reinterpret_cast<HMENU>(static_cast<INT_PTR>(IDC_LOG_EDIT)),
        GetModuleHandleW(nullptr), nullptr);
    SendMessageW(edit_log_, WM_SETFONT, reinterpret_cast<WPARAM>(font_mono_), TRUE);
    SendMessageW(edit_log_, EM_SETLIMITTEXT, 0, 0);
}

void LogWindow::layout_controls(int client_w, int client_h) {
    if (!edit_log_) {
        return;
    }
    const int pad = 10;
    const int clear_w = 70;
    const int open_w = 126;
    const int sync_w = 126;
    const int btn_h = 28;
    const int btn_y = (kToolbarHeight - btn_h) / 2;

    int x_clear = client_w - pad - clear_w;
    int x_open = x_clear - 8 - open_w;
    int x_sync = x_open - 8 - sync_w;
    int lbl_w = x_sync - pad - 10;
    if (lbl_w < 80) {
        lbl_w = 80;
    }

    MoveWindow(lbl_status_, pad, 14, lbl_w, 20, TRUE);
    MoveWindow(btn_sync_, x_sync, btn_y, sync_w, btn_h, TRUE);
    MoveWindow(btn_open_web_, x_open, btn_y, open_w, btn_h, TRUE);
    MoveWindow(btn_clear_, x_clear, btn_y, clear_w, btn_h, TRUE);

    const int log_h = (client_h > kToolbarHeight) ? (client_h - kToolbarHeight) : 0;
    MoveWindow(edit_log_, 0, kToolbarHeight, client_w, log_h, TRUE);
}

void LogWindow::flush_pending_logs() {
    std::string chunk;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        chunk.swap(pending_logs_);
        flush_posted_ = false;
    }
    if (chunk.empty() || !edit_log_) {
        return;
    }

    // Trim oldest text if buffer grows very large (> 256 KB).
    int cur_len = GetWindowTextLengthW(edit_log_);
    if (cur_len > 262144) {
        SendMessageW(edit_log_, EM_SETSEL, 0, 65536);
        SendMessageW(edit_log_, EM_REPLACESEL, FALSE, reinterpret_cast<LPARAM>(L""));
        cur_len = GetWindowTextLengthW(edit_log_);
    }

    std::wstring wchunk = utf8_to_wide_lw(chunk);
    SendMessageW(edit_log_, EM_SETSEL, static_cast<WPARAM>(cur_len), static_cast<LPARAM>(cur_len));
    SendMessageW(edit_log_, EM_REPLACESEL, FALSE, reinterpret_cast<LPARAM>(wchunk.c_str()));
    SendMessageW(edit_log_, EM_SCROLLCARET, 0, 0);
}

LogStreamRedirector::LogStreamRedirector(std::ostream& stream, LogWindow& window, bool is_error)
    : stream_(stream), window_(window), is_error_(is_error) {
    prev_buf_ = stream_.rdbuf(this);
}

LogStreamRedirector::~LogStreamRedirector() {
    stream_.rdbuf(prev_buf_);
    std::lock_guard<std::mutex> lock(buf_mutex_);
    for (auto& [tid, rem] : line_buffers_) {
        if (!rem.empty()) {
            window_.append_log(rem, is_error_);
        }
    }
    line_buffers_.clear();
}

int LogStreamRedirector::overflow(int ch) {
    if (ch != traits_type::eof()) {
        char c = static_cast<char>(ch);
        append_chars(&c, 1);
    }
    return ch;
}

std::streamsize LogStreamRedirector::xsputn(const char* s, std::streamsize count) {
    if (count > 0) {
        append_chars(s, static_cast<size_t>(count));
    }
    return count;
}

int LogStreamRedirector::sync() {
    return 0;
}

void LogStreamRedirector::append_chars(const char* s, size_t count) {
    std::vector<std::string> ready_lines;
    {
        std::lock_guard<std::mutex> lock(buf_mutex_);
        std::string& buf = line_buffers_[std::this_thread::get_id()];
        for (size_t i = 0; i < count; ++i) {
            char c = s[i];
            if (c == '\r') {
                continue;
            }
            if (c == '\n') {
                if (!buf.empty()) {
                    ready_lines.push_back(std::move(buf));
                    buf.clear();
                }
            } else {
                buf += c;
            }
        }
    }
    for (const auto& line : ready_lines) {
        window_.append_log(line, is_error_);
    }
}

} // namespace brimstone::bot
