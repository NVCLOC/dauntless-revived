#pragma once
#include <string_view>

enum class ServerConsoleMode { Legacy, Hidden, Visible };

inline ServerConsoleMode ServerConsolePolicy(std::string_view value) {
    if (value == "1") return ServerConsoleMode::Visible;
    return ServerConsoleMode::Hidden;
}

#ifdef _WIN32
#include <Windows.h>
#include <cstdio>

inline void InitServerConsole() {
    char setting[2] = {};
    const DWORD length = GetEnvironmentVariableA("DR_SHOW_CONSOLE", setting, sizeof(setting));
    const auto mode = ServerConsolePolicy(length == 1 ? std::string_view(setting, 1) : std::string_view());

    if (mode == ServerConsoleMode::Visible) {
        AllocConsole();
        if (HWND window = GetConsoleWindow()) ShowWindow(window, SW_SHOW);
        FILE* stream = nullptr;
        freopen_s(&stream, "CONOUT$", "w", stdout);
        freopen_s(&stream, "CONOUT$", "w", stderr);
        freopen_s(&stream, "CONIN$", "r", stdin);
        return;
    }

    // Hidden mode (default): never allocate a console window so headless server
    // instances never flash or pop up a conhost window. If the parent process
    // redirected stdout/stderr to pipes, keep them intact; otherwise sink to NUL.
    const HANDLE stdOut = GetStdHandle(STD_OUTPUT_HANDLE);
    if (!stdOut || stdOut == INVALID_HANDLE_VALUE || GetFileType(stdOut) == FILE_TYPE_UNKNOWN) {
        FILE* stream = nullptr;
        freopen_s(&stream, "NUL", "w", stdout);
        freopen_s(&stream, "NUL", "w", stderr);
    }
    if (HWND window = GetConsoleWindow()) ShowWindow(window, SW_HIDE);
}
#endif
