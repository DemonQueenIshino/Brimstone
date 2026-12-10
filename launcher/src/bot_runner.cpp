#include "bot_runner.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <filesystem>

namespace brimstone {

namespace {

std::wstring utf8_to_wide_br(const std::string& s) {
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

std::filesystem::path get_activator_dir() {
    wchar_t buf[MAX_PATH]{};
    DWORD len = GetModuleFileNameW(nullptr, buf, MAX_PATH);
    if (len == 0 || len >= MAX_PATH) {
        return std::filesystem::current_path();
    }
    return std::filesystem::path(buf).parent_path();
}

} // namespace

BotRunner::~BotRunner() {
    stop();
}

bool BotRunner::is_running() const noexcept {
    return gateway_.is_running() || proc_running_.load();
}

void BotRunner::start(const BotConfig& config, StatusCallback on_status) {
    stop();
    stop_requested_.store(false);

    const std::filesystem::path exe_dir = get_activator_dir();
    std::filesystem::path target_exe;

    if (!config.bot_executable.empty()) {
        target_exe = std::filesystem::u8path(config.bot_executable);
        if (target_exe.is_relative()) {
            target_exe = exe_dir / target_exe;
        }
    } else {
        target_exe = exe_dir / L"BrimstoneBot.exe";
    }

    std::error_code ec;
    if (!std::filesystem::exists(target_exe, ec)) {
        if (config.bot_executable.empty()) {
            // Fallback to built-in gateway only if BrimstoneBot.exe is not present alongside launcher.
            gateway_.start(config.bot_token, std::move(on_status));
            return;
        }
        if (on_status) {
            on_status("Bot executable not found: " + target_exe.u8string(), true);
        }
        return;
    }

    // Launch BrimstoneBot.exe with launcher marker and credentials in environment variables.
    SetEnvironmentVariableW(L"BRIMSTONE_LAUNCHED_BY_LAUNCHER", L"1");
    SetEnvironmentVariableW(L"DISCORD_TOKEN", utf8_to_wide_br(config.bot_token).c_str());
    if (!config.application_id.empty()) {
        SetEnvironmentVariableW(L"DISCORD_APP_ID", utf8_to_wide_br(config.application_id).c_str());
        SetEnvironmentVariableW(L"BRIMSTONE_APP_ID", utf8_to_wide_br(config.application_id).c_str());
    }

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};

    std::wstring cmd = L"\"" + target_exe.wstring() + L"\"";
    std::wstring cwd = target_exe.parent_path().wstring();
    if (!CreateProcessW(
            nullptr,
            cmd.data(),
            nullptr,
            nullptr,
            FALSE,
            CREATE_NO_WINDOW,
            nullptr,
            cwd.c_str(),
            &si,
            &pi)) {
        if (on_status) {
            on_status("Failed to launch bot executable (error " + std::to_string(GetLastError()) + ").", true);
        }
        return;
    }

    CloseHandle(pi.hThread);
    child_process_ = pi.hProcess;
    proc_running_.store(true);

    if (on_status) {
        on_status("Connected & Running (BrimstoneBot.exe)", false);
    }

    proc_monitor_ = std::thread(&BotRunner::monitor_process, this, pi.hProcess, std::move(on_status));
}

void BotRunner::stop() {
    stop_requested_.store(true);
    gateway_.stop();

    if (child_process_) {
        HANDLE proc = static_cast<HANDLE>(child_process_);
        TerminateProcess(proc, 0);
    }
    if (proc_monitor_.joinable()) {
        proc_monitor_.join();
    }
    if (child_process_) {
        CloseHandle(static_cast<HANDLE>(child_process_));
        child_process_ = nullptr;
    }
    proc_running_.store(false);
}

void BotRunner::monitor_process(void* process_handle, StatusCallback on_status) {
    HANDLE proc = static_cast<HANDLE>(process_handle);
    WaitForSingleObject(proc, INFINITE);

    DWORD exit_code = 0;
    GetExitCodeProcess(proc, &exit_code);
    proc_running_.store(false);

    if (!stop_requested_.load() && on_status) {
        on_status("Bot process exited unexpectedly (code " + std::to_string(exit_code) + ").", true);
    }
}

} // namespace brimstone
