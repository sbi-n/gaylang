#pragma once

#include <optional>
#include <string>
#include <string_view>

namespace gay::cli {

#ifdef _WIN32
constexpr std::string_view EndOfInputKeys = "Ctrl+Z and Enter";
#else
constexpr std::string_view EndOfInputKeys = "Ctrl+D";
#endif

// Makes the console of Windows show UTF-8. Call this before anything is written.
void prepareTerminal();

void writeLine(std::string_view line);
// Shows the prompt and waits for a line. Empty at the end of the input, for example after Ctrl+D.
std::optional<std::string> readLine(std::string_view prompt);
// Everything written before can be seen during the wait.
void sleepFor(double seconds);

}
