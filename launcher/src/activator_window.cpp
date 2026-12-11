#include "activator_window.hpp"

#include <commctrl.h>
#include <filesystem>

namespace brimstone {

namespace {

constexpr wchar_t kWindowClassName[] = L"BrimstoneActivatorWindowClass";
constexpr int kWindowWidth = 460;
constexpr int kWindowHeight = 325;

struct ValidationOutcome {
    TokenValidationResult result;
    BotConfig candidate;
    bool from_startup = false;
};

struct BotStatusUpdate {
    std::string text;
    bool is_error = false;
    bool user_closed_window = false;
};

std::wstring utf8_to_wide_aw(const std::string& s) {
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

std::string wide_to_utf8_aw(const std::wstring& w) {
    if (w.empty()) {
        return {};
    }
    int len = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    if (len <= 0) {
        return {};
    }
    std::string out(static_cast<size_t>(len), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), out.data(), len, nullptr, nullptr);
    return out;
}

std::string get_window_text_utf8(HWND hwnd) {
    int len = GetWindowTextLengthW(hwnd);
    if (len <= 0) {
        return {};
    }
    std::wstring buf(static_cast<size_t>(len) + 1, L'\0');
    int copied = GetWindowTextW(hwnd, buf.data(), len + 1);
    buf.resize(copied > 0 ? static_cast<size_t>(copied) : 0);
    return wide_to_utf8_aw(buf);
}

void set_window_text_utf8(HWND hwnd, const std::string& text) {
    SetWindowTextW(hwnd, utf8_to_wide_aw(text).c_str());
}

} // namespace

ActivatorWindow::ActivatorWindow(std::string ini_path)
    : ini_path_(std::move(ini_path)) {}

ActivatorWindow::~ActivatorWindow() {
    if (validation_thread_.joinable()) {
        validation_thread_.join();
    }
    bot_runner_.stop();
    if (font_regular_) {
        DeleteObject(font_regular_);
    }
    if (font_title_) {
        DeleteObject(font_title_);
    }
    if (bg_brush_) {
        DeleteObject(bg_brush_);
    }
}

bool ActivatorWindow::create(HINSTANCE hInstance, int nCmdShow) {
    INITCOMMONCONTROLSEX icex{};
    icex.dwSize = sizeof(icex);
    icex.dwICC = ICC_STANDARD_CLASSES;
    InitCommonControlsEx(&icex);

    bg_brush_ = CreateSolidBrush(RGB(245, 246, 248));

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = &ActivatorWindow::wnd_proc;
    wc.hInstance = hInstance;
    wc.hIcon = LoadIconW(nullptr, IDI_APPLICATION);
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = bg_brush_;
    wc.lpszClassName = kWindowClassName;
    wc.hIconSm = LoadIconW(nullptr, IDI_APPLICATION);

    if (!RegisterClassExW(&wc)) {
        return false;
    }

    const DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
    RECT rc{0, 0, kWindowWidth, kWindowHeight};
    AdjustWindowRectEx(&rc, style, FALSE, 0);

    const int win_w = rc.right - rc.left;
    const int win_h = rc.bottom - rc.top;

    RECT work_area{};
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &work_area, 0);
    const int x = work_area.left + ((work_area.right - work_area.left) - win_w) / 2;
    const int y = work_area.top + ((work_area.bottom - work_area.top) - win_h) / 2;

    hwnd_ = CreateWindowExW(
        0,
        kWindowClassName,
        L"Brimstone Bot Activator",
        style,
        x, y, win_w, win_h,
        nullptr,
        nullptr,
        hInstance,
        this);

    if (!hwnd_) {
        return false;
    }

    ShowWindow(hwnd_, nCmdShow);
    UpdateWindow(hwnd_);

    // Load saved INI config and auto-connect if a token is present.
    std::error_code ec;
    ini_exists_ = std::filesystem::exists(std::filesystem::u8path(ini_path_), ec);
    saved_config_ = load_ini(ini_path_);

    if (saved_config_.has_token()) {
        set_window_text_utf8(edit_appid_, saved_config_.application_id);
        begin_validation(saved_config_, true);
    } else {
        mode_ = ScreenMode::Login;
        update_layout_visibility();
        set_status_text("Enter your Discord bot token to connect.", false);
        SetFocus(edit_token_);
    }

    return true;
}

int ActivatorWindow::run_message_loop() {
    MSG msg{};
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        if (!IsDialogMessageW(hwnd_, &msg)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    }
    return static_cast<int>(msg.wParam);
}

LRESULT CALLBACK ActivatorWindow::wnd_proc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    ActivatorWindow* self = nullptr;
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
        self = static_cast<ActivatorWindow*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        self->hwnd_ = hwnd;
    } else {
        self = reinterpret_cast<ActivatorWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }

    if (self) {
        return self->handle_message(msg, wParam, lParam);
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

LRESULT ActivatorWindow::handle_message(UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
        case WM_CREATE:
            create_controls();
            return 0;

        case WM_COMMAND: {
            const int id = LOWORD(wParam);
            const int code = HIWORD(wParam);
            if (id == IDC_CONNECT_BTN && code == BN_CLICKED) {
                on_connect_clicked();
                return 0;
            }
            if (id == IDC_STOP_START_BTN && code == BN_CLICKED) {
                on_stop_start_clicked();
                return 0;
            }
            if (id == IDC_CHANGE_TOKEN_BTN && code == BN_CLICKED) {
                on_change_token_clicked();
                return 0;
            }
            if (id == IDC_SHOW_TOKEN_CHK && code == BN_CLICKED) {
                on_show_token_toggled();
                return 0;
            }
            break;
        }

        case WM_CTLCOLORSTATIC: {
            HDC hdc = reinterpret_cast<HDC>(wParam);
            HWND ctrl = reinterpret_cast<HWND>(lParam);
            SetBkMode(hdc, TRANSPARENT);
            if (ctrl == lbl_status_ || ctrl == lbl_running_status_) {
                if (status_is_error_) {
                    SetTextColor(hdc, RGB(180, 32, 32));
                } else if (status_is_success_) {
                    SetTextColor(hdc, RGB(22, 128, 57));
                } else {
                    SetTextColor(hdc, RGB(60, 65, 75));
                }
            } else if (ctrl == lbl_subtitle_ || ctrl == lbl_ini_info_) {
                SetTextColor(hdc, RGB(95, 102, 115));
            } else {
                SetTextColor(hdc, RGB(24, 28, 36));
            }
            return reinterpret_cast<LRESULT>(bg_brush_);
        }

        case WM_APP_VALIDATION_DONE: {
            std::unique_ptr<ValidationOutcome> outcome(reinterpret_cast<ValidationOutcome*>(lParam));
            validating_.store(false);
            EnableWindow(edit_token_, TRUE);
            EnableWindow(edit_appid_, TRUE);
            EnableWindow(btn_connect_, TRUE);
            EnableWindow(chk_show_token_, TRUE);

            if (outcome->result.valid) {
                last_identity_ = outcome->result;

                // Only update brimstone.ini when a new valid token (or updated app id)
                // is entered — never overwrite on startup validation or failed attempts.
                if (!outcome->from_startup) {
                    const bool wrote = save_ini_if_valid_and_changed(
                        ini_path_,
                        saved_config_,
                        outcome->candidate,
                        true,
                        ini_exists_);
                    if (wrote) {
                        ini_exists_ = true;
                    }
                    saved_config_ = outcome->candidate;
                }

                mode_ = ScreenMode::Running;
                update_layout_visibility();

                const std::string display_app_id = !last_identity_.application_id.empty()
                    ? last_identity_.application_id
                    : last_identity_.bot_id;
                const std::string bot_line = "Bot: " + last_identity_.display_tag() +
                    (display_app_id.empty() ? "" : ("  (App ID: " + display_app_id + ")"));
                set_window_text_utf8(lbl_bot_info_, bot_line);
                set_window_text_utf8(lbl_ini_info_, "Credentials: validated & stored in brimstone.ini");
                set_window_text_utf8(btn_stop_start_, "Stop");
                set_status_text("Status: Starting BrimstoneBot live log window...", false, false);

                bot_runner_.start(
                    saved_config_,
                    last_identity_.application_id,
                    [hwnd = hwnd_](const std::string& text, bool is_err, bool closed_by_user) {
                        auto* upd = new BotStatusUpdate{text, is_err, closed_by_user};
                        if (!PostMessageW(hwnd, WM_APP_BOT_STATUS, 0, reinterpret_cast<LPARAM>(upd))) {
                            delete upd;
                        }
                    });
            } else {
                // Invalid token or mismatched Application ID: switch/stay on Login screen and do NOT touch brimstone.ini.
                mode_ = ScreenMode::Login;
                update_layout_visibility();
                if (outcome->from_startup) {
                    set_status_text("Saved credentials failed: " + outcome->result.error_message, true);
                } else {
                    set_status_text(outcome->result.error_message, true);
                }
                SetFocus(edit_token_);
            }
            return 0;
        }

        case WM_APP_BOT_STATUS: {
            std::unique_ptr<BotStatusUpdate> upd(reinterpret_cast<BotStatusUpdate*>(lParam));
            if (upd->user_closed_window) {
                // Closing the bot's live log window terminates all Brimstone processes cleanly.
                DestroyWindow(hwnd_);
                return 0;
            }
            if (mode_ == ScreenMode::Running) {
                set_status_text("Status: " + upd->text, upd->is_error, !upd->is_error);
                if (upd->is_error && !bot_runner_.is_running()) {
                    set_window_text_utf8(btn_stop_start_, "Start");
                }
            }
            return 0;
        }

        case WM_DESTROY:
            if (validation_thread_.joinable()) {
                validation_thread_.join();
            }
            bot_runner_.stop();
            PostQuitMessage(0);
            return 0;
    }

    return DefWindowProcW(hwnd_, msg, wParam, lParam);
}

void ActivatorWindow::create_controls() {
    font_regular_ = CreateFontW(
        -15, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
        DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
        CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Segoe UI");

    font_title_ = CreateFontW(
        -22, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE,
        DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
        CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Segoe UI");

    auto make_ctrl = [&](const wchar_t* cls, const wchar_t* text, DWORD style, int x, int y, int w, int h, int id, HFONT font) -> HWND {
        HWND hWnd = CreateWindowExW(
            0, cls, text, WS_CHILD | style,
            x, y, w, h, hwnd_, reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)),
            GetModuleHandleW(nullptr), nullptr);
        SendMessageW(hWnd, WM_SETFONT, reinterpret_cast<WPARAM>(font), TRUE);
        return hWnd;
    };

    const int margin = 24;
    const int content_w = kWindowWidth - margin * 2;

    // Shared header
    lbl_title_ = make_ctrl(L"STATIC", L"Brimstone Bot Activator", WS_VISIBLE, margin, 20, content_w, 28, IDC_HEADER_TITLE, font_title_);
    lbl_subtitle_ = make_ctrl(L"STATIC", L"Discord Developer API Frontend", WS_VISIBLE, margin, 50, content_w, 20, IDC_SUBTITLE, font_regular_);

    // Login screen controls
    lbl_token_ = make_ctrl(L"STATIC", L"Bot Token (required):", 0, margin, 86, content_w, 20, IDC_TOKEN_LABEL, font_regular_);
    edit_token_ = CreateWindowExW(
        WS_EX_CLIENTEDGE, L"EDIT", L"",
        WS_CHILD | WS_TABSTOP | ES_AUTOHSCROLL | ES_PASSWORD,
        margin, 108, content_w, 26, hwnd_,
        reinterpret_cast<HMENU>(static_cast<INT_PTR>(IDC_TOKEN_EDIT)),
        GetModuleHandleW(nullptr), nullptr);
    SendMessageW(edit_token_, WM_SETFONT, reinterpret_cast<WPARAM>(font_regular_), TRUE);

    chk_show_token_ = make_ctrl(L"BUTTON", L"Show token", WS_TABSTOP | BS_AUTOCHECKBOX, margin, 138, 120, 22, IDC_SHOW_TOKEN_CHK, font_regular_);

    lbl_appid_ = make_ctrl(L"STATIC", L"Application ID (optional):", 0, margin, 168, content_w, 20, IDC_APPID_LABEL, font_regular_);
    edit_appid_ = CreateWindowExW(
        WS_EX_CLIENTEDGE, L"EDIT", L"",
        WS_CHILD | WS_TABSTOP | ES_AUTOHSCROLL,
        margin, 190, content_w, 26, hwnd_,
        reinterpret_cast<HMENU>(static_cast<INT_PTR>(IDC_APPID_EDIT)),
        GetModuleHandleW(nullptr), nullptr);
    SendMessageW(edit_appid_, WM_SETFONT, reinterpret_cast<WPARAM>(font_regular_), TRUE);

    btn_connect_ = make_ctrl(L"BUTTON", L"Connect && Start Bot", WS_TABSTOP | BS_DEFPUSHBUTTON, margin, 232, 160, 32, IDC_CONNECT_BTN, font_regular_);
    lbl_status_ = make_ctrl(L"STATIC", L"", 0, margin, 276, content_w, 34, IDC_STATUS_TEXT, font_regular_);

    // Running screen controls
    lbl_bot_info_ = make_ctrl(L"STATIC", L"Bot: -", 0, margin, 94, content_w, 22, IDC_RUNNING_BOT_INFO, font_regular_);
    lbl_running_status_ = make_ctrl(L"STATIC", L"Status: Connected & Running", 0, margin, 124, content_w, 38, IDC_RUNNING_STATUS, font_regular_);
    lbl_ini_info_ = make_ctrl(L"STATIC", L"Credentials: stored in brimstone.ini", 0, margin, 170, content_w, 20, IDC_RUNNING_INI_INFO, font_regular_);

    btn_stop_start_ = make_ctrl(L"BUTTON", L"Stop", WS_TABSTOP | BS_DEFPUSHBUTTON, margin, 214, 130, 34, IDC_STOP_START_BTN, font_regular_);
    btn_change_token_ = make_ctrl(L"BUTTON", L"Change Token", WS_TABSTOP | BS_PUSHBUTTON, margin + 146, 214, 150, 34, IDC_CHANGE_TOKEN_BTN, font_regular_);
}

void ActivatorWindow::update_layout_visibility() {
    const int show_login = (mode_ == ScreenMode::Login) ? SW_SHOW : SW_HIDE;
    const int show_running = (mode_ == ScreenMode::Running) ? SW_SHOW : SW_HIDE;

    ShowWindow(lbl_token_, show_login);
    ShowWindow(edit_token_, show_login);
    ShowWindow(chk_show_token_, show_login);
    ShowWindow(lbl_appid_, show_login);
    ShowWindow(edit_appid_, show_login);
    ShowWindow(btn_connect_, show_login);
    ShowWindow(lbl_status_, show_login);

    ShowWindow(lbl_bot_info_, show_running);
    ShowWindow(lbl_running_status_, show_running);
    ShowWindow(lbl_ini_info_, show_running);
    ShowWindow(btn_stop_start_, show_running);
    ShowWindow(btn_change_token_, show_running);

    if (mode_ == ScreenMode::Login) {
        set_window_text_utf8(lbl_subtitle_, "Enter your Discord bot credentials to connect");
    } else {
        set_window_text_utf8(lbl_subtitle_, "Brimstone is active on this server");
    }
}

void ActivatorWindow::set_status_text(const std::string& text, bool is_error, bool is_success) {
    status_is_error_ = is_error;
    status_is_success_ = is_success;
    HWND target = (mode_ == ScreenMode::Running) ? lbl_running_status_ : lbl_status_;
    set_window_text_utf8(target, text);
    InvalidateRect(target, nullptr, TRUE);
}

void ActivatorWindow::begin_validation(const BotConfig& candidate, bool from_startup) {
    if (validating_.load()) {
        return;
    }
    if (validation_thread_.joinable()) {
        validation_thread_.join();
    }

    validating_.store(true);
    mode_ = ScreenMode::Login;
    update_layout_visibility();

    EnableWindow(edit_token_, FALSE);
    EnableWindow(edit_appid_, FALSE);
    EnableWindow(btn_connect_, FALSE);
    EnableWindow(chk_show_token_, FALSE);

    set_status_text(
        from_startup ? "Validating saved credentials in brimstone.ini..." : "Validating credentials with Discord API...",
        false, false);

    validation_thread_ = std::thread([hwnd = hwnd_, candidate, from_startup]() {
        auto* outcome = new ValidationOutcome();
        outcome->candidate = candidate;
        outcome->from_startup = from_startup;
        outcome->result = validate_discord_token(candidate.bot_token, candidate.application_id);
        if (!PostMessageW(hwnd, WM_APP_VALIDATION_DONE, 0, reinterpret_cast<LPARAM>(outcome))) {
            delete outcome;
        }
    });
}

void ActivatorWindow::on_connect_clicked() {
    BotConfig candidate = saved_config_;
    candidate.bot_token = trim_whitespace(get_window_text_utf8(edit_token_));
    candidate.application_id = trim_whitespace(get_window_text_utf8(edit_appid_));

    if (candidate.bot_token.empty()) {
        set_status_text("Please enter a Discord bot token.", true);
        SetFocus(edit_token_);
        return;
    }

    begin_validation(candidate, false);
}

void ActivatorWindow::on_stop_start_clicked() {
    if (bot_runner_.is_running()) {
        bot_runner_.stop();
        set_window_text_utf8(btn_stop_start_, "Start");
        set_status_text("Status: Stopped", false, false);
    } else {
        set_window_text_utf8(btn_stop_start_, "Stop");
        set_status_text("Status: Starting BrimstoneBot live log window...", false, false);
        bot_runner_.start(
            saved_config_,
            last_identity_.application_id,
            [hwnd = hwnd_](const std::string& text, bool is_err, bool closed_by_user) {
                auto* upd = new BotStatusUpdate{text, is_err, closed_by_user};
                if (!PostMessageW(hwnd, WM_APP_BOT_STATUS, 0, reinterpret_cast<LPARAM>(upd))) {
                    delete upd;
                }
            });
    }
}

void ActivatorWindow::on_change_token_clicked() {
    if (bot_runner_.is_running()) {
        bot_runner_.stop();
    }
    mode_ = ScreenMode::Login;
    update_layout_visibility();

    // Clear the token input so the user must explicitly enter a new token;
    // brimstone.ini remains untouched unless a new valid token is submitted.
    set_window_text_utf8(edit_token_, "");
    set_window_text_utf8(edit_appid_, saved_config_.application_id);
    set_status_text("Enter a new valid token, or close to keep the existing INI.", false, false);
    SetFocus(edit_token_);
}

void ActivatorWindow::on_show_token_toggled() {
    const LRESULT checked = SendMessageW(chk_show_token_, BM_GETCHECK, 0, 0);
    const wchar_t mask_char = (checked == BST_CHECKED) ? 0 : L'\x25CF';
    SendMessageW(edit_token_, EM_SETPASSWORDCHAR, static_cast<WPARAM>(mask_char), 0);
    InvalidateRect(edit_token_, nullptr, TRUE);
}

} // namespace brimstone
