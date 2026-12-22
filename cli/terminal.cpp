#include "cli/terminal.h"

#include <algorithm>
#include <chrono>
#include <iostream>
#include <thread>

#ifdef _WIN32
#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <cstdio>
#include <cstdlib>
#endif

namespace gay::cli {

#ifdef _WIN32

namespace {

std::optional<DWORD> consoleMode(DWORD stream) {
    DWORD mode;
    if (!GetConsoleMode(GetStdHandle(stream), &mode)) return std::nullopt; // a file or a pipe
    return mode;
}

// Characters outside of ASCII only arrive as UTF-16.
std::optional<std::string> readFromConsole() {
    std::wstring line;
    while (!line.ends_with(L'\n')) {
        wchar_t part[4096];
        DWORD length = 0;
        if (!ReadConsoleW(GetStdHandle(STD_INPUT_HANDLE), part, DWORD(std::size(part)), &length, nullptr)) break;
        if (length == 0) break;
        line.append(part, length);
    }
    constexpr wchar_t CtrlZ = 26;
    if (line.empty() || line.front() == CtrlZ) return std::nullopt;

    line.resize(line.find_last_not_of(L"\r\n") + 1);
    const auto convert = [&](char* out, int size) {
        return WideCharToMultiByte(CP_UTF8, 0, line.data(), int(line.size()), out, size, nullptr, nullptr);
    };
    std::string text(convert(nullptr, 0), '\0');
    convert(text.data(), int(text.size()));
    return text;
}

}

void prepareTerminal() {
    // Without a buffer, a character could be written in two parts.
    constexpr size_t BufferSize = 1 << 16;
    std::setvbuf(stdout, nullptr, _IOFBF, BufferSize);
    std::setvbuf(stderr, nullptr, _IOFBF, BufferSize);

    // The console belongs to the shell as well, so the old settings come back at the end.
    static const UINT codePage = GetConsoleOutputCP();
    static const std::optional<DWORD> mode = consoleMode(STD_OUTPUT_HANDLE);
    SetConsoleOutputCP(CP_UTF8);
    if (mode) SetConsoleMode(GetStdHandle(STD_OUTPUT_HANDLE), *mode | ENABLE_VIRTUAL_TERMINAL_PROCESSING);
    std::atexit([] {
        std::cout.flush();
        SetConsoleOutputCP(codePage);
        if (mode) SetConsoleMode(GetStdHandle(STD_OUTPUT_HANDLE), *mode);
    });
}

#else

void prepareTerminal() {}

#endif

void writeLine(std::string_view line) {
    std::cout << line << '\n';
#ifdef _WIN32
    static const bool isConsole = consoleMode(STD_OUTPUT_HANDLE).has_value();
    if (isConsole) std::cout.flush(); // other systems do this at the end of every line
#endif
}

std::optional<std::string> readLine(std::string_view prompt) {
    std::cout << prompt << std::flush;
#ifdef _WIN32
    if (consoleMode(STD_INPUT_HANDLE)) return readFromConsole();
#endif
    std::string line;
    if (!std::getline(std::cin, line)) return std::nullopt;
    if (line.ends_with('\r')) line.pop_back(); // from a file with the line ends of Windows
    return line;
}

void sleepFor(double seconds) {
    constexpr double Longest = 1e9; // about 30 years; the clock cannot count much further in nanoseconds
    std::cout.flush();
    if (seconds > 0) std::this_thread::sleep_for(std::chrono::duration<double>(std::min(seconds, Longest)));
}

}
