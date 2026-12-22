#pragma once

#include <span>
#include <string_view>

namespace gay::cli {

// Returns the exit code of the program.
int runCommandLine(std::span<const std::string_view> arguments);

}
