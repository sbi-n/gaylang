#include "cli/command_line.h"
#include "cli/terminal.h"

#include <string_view>
#include <vector>

int main(int argc, char** argv) {
    gay::cli::prepareTerminal();
    const std::vector<std::string_view> arguments(argv + 1, argv + argc);
    return gay::cli::runCommandLine(arguments);
}
