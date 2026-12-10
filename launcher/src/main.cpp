#include "activator_window.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <filesystem>
#include <string>

namespace {

std::string get_ini_path_next_to_exe() {
    wchar_t buf[MAX_PATH]{};
    DWORD len = GetModuleFileNameW(nullptr, buf, MAX_PATH);
    if (len == 0 || len >= MAX_PATH) {
        return "brimstone.ini";
    }
    std::filesystem::path exe_path(buf);
    std::filesystem::path ini_path = exe_path.parent_path() / L"brimstone.ini";
    return ini_path.u8string();
}

} // namespace

int WINAPI wWinMain(HINSTANCE hInstance, HINSTANCE, PWSTR, int nCmdShow) {
    SetProcessDPIAware();

    brimstone::ActivatorWindow window(get_ini_path_next_to_exe());
    if (!window.create(hInstance, nCmdShow)) {
        MessageBoxW(
            nullptr,
            L"Failed to initialize Brimstone Bot Activator window.",
            L"Brimstone Error",
            MB_OK | MB_ICONERROR);
        return 1;
    }

    return window.run_message_loop();
}
