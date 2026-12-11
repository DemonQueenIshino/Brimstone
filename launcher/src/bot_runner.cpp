#include "bot_runner.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <filesystem>
#include <utility>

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
    if (job_handle_) {
        CloseHandle(static_cast<HANDLE>(job_handle_));
        job_handle_ = nullptr;
    }
}

bool BotRunner::is_running() const noexcept {
    return gateway_.is_running() || proc_running_.load();
}

void BotRunner::start(const BotConfig& config, const std::string& resolved_app_id, StatusCallback on_status) {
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
            gateway_.start(config.bot_token, [cb = std::move(on_status)](const std::string& msg, bool err) {
                if (cb) {
                    cb(msg, err, false);
                }
            });
            return;
        }
        if (on_status) {
            on_status("Bot executable not found: " + target_exe.u8string(), true, false);
        }
        return;
    }

    // Ensure a Job Object exists with KILL_ON_JOB_CLOSE so BrimstoneBot.exe always
    // terminates if the launcher exits or is killed.
    if (!job_handle_) {
        HANDLE job = CreateJobObjectW(nullptr, nullptr);
        if (job) {
            JOBOBJECT_EXTENDED_LIMIT_INFORMATION jeli{};
            jeli.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
            if (SetInformationJobObject(job, JobObjectExtendedLimitInformation, &jeli, sizeof(jeli))) {
                job_handle_ = job;
            } else {
                CloseHandle(job);
            }
        }
    }

    const uint64_t seq = ++launch_seq_;
    const std::wstring stop_event_name =
        L"Local\\BrimstoneBotStop_" + std::to_wstring(GetCurrentProcessId()) + L"_" + std::to_wstring(seq);
    child_stop_event_ = CreateEventW(nullptr, TRUE, FALSE, stop_event_name.c_str());

    // Launch BrimstoneBot.exe with launcher marker, stop event, and validated credentials.
    SetEnvironmentVariableW(L"BRIMSTONE_LAUNCHED_BY_LAUNCHER", L"1");
    SetEnvironmentVariableW(L"BRIMSTONE_STOP_EVENT", stop_event_name.c_str());
    SetEnvironmentVariableW(L"DISCORD_TOKEN", utf8_to_wide_br(config.bot_token).c_str());

    const std::string effective_app_id =
        !config.application_id.empty() ? config.application_id : resolved_app_id;
    if (!effective_app_id.empty()) {
        const std::wstring wapp = utf8_to_wide_br(effective_app_id);
        SetEnvironmentVariableW(L"DISCORD_APP_ID", wapp.c_str());
        SetEnvironmentVariableW(L"BRIMSTONE_APP_ID", wapp.c_str());
    } else {
        SetEnvironmentVariableW(L"DISCORD_APP_ID", nullptr);
        SetEnvironmentVariableW(L"BRIMSTONE_APP_ID", nullptr);
    }

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_SHOWNORMAL;
    PROCESS_INFORMATION pi{};

    std::wstring cmd = L"\"" + target_exe.wstring() + L"\"";
    std::wstring cwd = target_exe.parent_path().wstring();
    if (!CreateProcessW(
            nullptr,
            cmd.data(),
            nullptr,
            nullptr,
            FALSE,
            0, // Do NOT pass CREATE_NO_WINDOW so BrimstoneBot's live log window is visible
            nullptr,
            cwd.c_str(),
            &si,
            &pi)) {
        const DWORD err = GetLastError();
        if (child_stop_event_) {
            CloseHandle(static_cast<HANDLE>(child_stop_event_));
            child_stop_event_ = nullptr;
        }
        if (on_status) {
            on_status("Failed to launch bot executable (error " + std::to_string(err) + ").", true, false);
        }
        return;
    }

    if (job_handle_) {
        AssignProcessToJobObject(static_cast<HANDLE>(job_handle_), pi.hProcess);
    }

    CloseHandle(pi.hThread);
    child_process_ = pi.hProcess;
    proc_running_.store(true);

    if (on_status) {
        on_status("Connected & Running (Live Logs window open)", false, false);
    }

    proc_monitor_ = std::thread(&BotRunner::monitor_process, this, pi.hProcess, std::move(on_status));
}

void BotRunner::stop() {
    stop_requested_.store(true);
    gateway_.stop();

    if (child_stop_event_) {
        SetEvent(static_cast<HANDLE>(child_stop_event_));
    }

    if (child_process_) {
        HANDLE proc = static_cast<HANDLE>(child_process_);
        // Allow BrimstoneBot.exe a moment to close its log window and sockets cleanly
        if (WaitForSingleObject(proc, 2000) != WAIT_OBJECT_0) {
            TerminateProcess(proc, 0);
        }
    }
    if (proc_monitor_.joinable()) {
        proc_monitor_.join();
    }
    if (child_process_) {
        CloseHandle(static_cast<HANDLE>(child_process_));
        child_process_ = nullptr;
    }
    if (child_stop_event_) {
        CloseHandle(static_cast<HANDLE>(child_stop_event_));
        child_stop_event_ = nullptr;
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
        if (exit_code == 0) {
            // User closed the Live Logs window directly — end launcher too so all bot processes exit.
            on_status("Bot log window closed.", false, true);
        } else {
            on_status("Bot process exited unexpectedly (code " + std::to_string(exit_code) + ").", true, false);
        }
    }
}

} // namespace brimstone
