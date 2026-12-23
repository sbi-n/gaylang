#include "cli/command_line.h"

#include "cli/repl.h"
#include "compiler/compiler.h"
#include "support/terminal.h"
#include "vm/inspect.h"
#include "vm/vm.h"

#include <iostream>
#include <optional>

namespace gay::cli {

namespace {

enum ExitCode { Success = 0, ProgramFailed = 1, WrongUsage = 2, CompileFailed = 3 };

constexpr std::string_view Usage =
    "Usage:\n"
    "  gay_lang <file>                  run a file\n"
    "  gay_lang run <file>              run a file\n"
    "  gay_lang run --native <file>     run it as if every file began with `#게이티브`\n"
    "  gay_lang check <file>            only check types\n"
    "  gay_lang dump <file>             show the bytecode\n"
    "  gay_lang dump --ir <file>        show the optimized IR\n"
    "  gay_lang repl                    run line by line (default without arguments)\n"
    "  gay_lang help                    show this help\n";

int fail(std::string_view message) {
    std::cerr << message << "\n\n" << Usage;
    return WrongUsage;
}

std::optional<std::vector<uint32_t>> compile(Compiler& compiler, std::string_view path) {
    auto entryPoints = compiler.compileFile(path);
    const std::string problems = render(compiler.diagnostics());
    if (!problems.empty()) std::cerr << problems << '\n';
    return entryPoints;
}

int run(std::string_view path, bool isNative) {
    Compiler compiler;
    if (isNative) compiler.makeNative();
    const auto entryPoints = compile(compiler, path);
    if (!entryPoints) return CompileFailed;

    VirtualMachine vm(terminal::writeLine, terminal::readLine, terminal::sleepFor);
    vm.load(compiler.program());
    try {
        for (const uint32_t entryPoint : *entryPoints) vm.run(entryPoint);
    } catch (const RuntimeError& error) {
        std::cout.flush();
        std::cerr << render(error);
        return ProgramFailed;
    }
    return Success;
}

int check(std::string_view path) {
    Compiler compiler;
    if (!compile(compiler, path)) return CompileFailed;
    std::cout << "No problems found\n";
    return Success;
}

int dump(std::string_view path, bool showsIr) {
    Compiler compiler;
    if (showsIr) compiler.onIr([](const std::string& text) { std::cout << text << '\n'; });
    if (!compile(compiler, path)) return CompileFailed;
    if (showsIr) return Success;
    for (uint32_t i = 0; i < compiler.program().functions.size(); i++) {
        std::cout << disassemble(compiler.program(), i) << '\n';
    }
    return Success;
}

}

int runCommandLine(std::span<const std::string_view> arguments) {
    if (arguments.empty()) return runRepl();

    const std::string_view command = arguments[0];
    const auto rest = arguments.subspan(1);
    if (command == "help" || command == "--help" || command == "-h") {
        std::cout << Usage;
        return Success;
    }
    if (command == "repl") return rest.empty() ? runRepl() : fail("`repl` takes no arguments");
    if (command == "run" || command == "check" || command == "dump") {
        const std::string_view option = command == "run" ? "--native" : command == "dump" ? "--ir" : "";
        const bool hasOption = rest.size() == 2 && !option.empty() && rest[0] == option;
        if (rest.size() != 1 && !hasOption) return fail("Expected one file");
        if (command == "check") return check(rest[0]);
        return command == "run" ? run(rest.back(), hasOption) : dump(rest.back(), hasOption);
    }
    if (command.starts_with("-")) return fail("Unknown option: " + std::string(command));
    return arguments.size() == 1 ? run(command, false) : fail("Unknown command: " + std::string(command));
}

}
