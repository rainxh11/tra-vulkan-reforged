#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <string>

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int)
{
    wchar_t path[32768];
    const DWORD length = GetModuleFileNameW(nullptr, path, ARRAYSIZE(path));
    if (!length || length >= ARRAYSIZE(path)) {
        MessageBoxW(nullptr, L"Cannot locate the setup launcher folder.",
                    L"Tomb Raider: Anniversary Setup", MB_OK | MB_ICONERROR);
        return 1;
    }

    const std::wstring location(path, length);
    const auto separator = location.find_last_of(L"\\/");
    const auto directory = location.substr(0, separator + 1);
    const auto executable = directory + L"tra.exe";
    std::wstring command = L"\"" + executable + L"\" -setup";
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION process{};
    if (!CreateProcessW(executable.c_str(), command.data(), nullptr, nullptr, FALSE,
                        0, nullptr, directory.c_str(), &startup, &process)) {
        MessageBoxW(nullptr, L"Cannot start tra.exe -setup. Keep setup_launcher.exe beside tra.exe.",
                    L"Tomb Raider: Anniversary Setup", MB_OK | MB_ICONERROR);
        return 1;
    }
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
    return 0;
}
