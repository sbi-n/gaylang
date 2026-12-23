#include "cli/command_line.h"
#include "support/terminal.h"

#include <string_view>
#include <vector>

int main(int argc, char** argv) {
    gay::terminal::prepare();
    const std::vector<std::string_view> arguments(argv + 1, argv + argc);
    return gay::cli::runCommandLine(arguments);
}
