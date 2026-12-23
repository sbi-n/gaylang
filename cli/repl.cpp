#include "cli/repl.h"

#include "compiler/compiler.h"
#include "compiler/syntax/lexer.h"
#include "support/terminal.h"
#include "vm/inspect.h"
#include "vm/vm.h"

#include <iostream>
#include <string>

namespace gay::cli {

namespace {

// Reads more lines while a bracket is still open.
bool isIncomplete(const std::string& text) {
    const SourceFile source("<repl>", text);
    Diagnostics ignored;
    int depth = 0;
    for (const Token& token : Lexer(Reporter(ignored, source)).tokenize()) {
        switch (token.kind) {
            case TokenKind::LeftParen:
            case TokenKind::LeftBracket:
            case TokenKind::LeftBrace:
            case TokenKind::TemplateHead: depth++; break;
            case TokenKind::RightParen:
            case TokenKind::RightBracket:
            case TokenKind::RightBrace:
            case TokenKind::TemplateTail: depth--; break;
            default: break;
        }
    }
    return depth > 0;
}

std::optional<std::string> readCode() {
    std::optional<std::string> code = terminal::readLine("> ");
    while (code && isIncomplete(*code)) {
        const std::optional<std::string> more = terminal::readLine("… ");
        if (!more) break;
        *code += "\n" + *more;
    }
    return code;
}

}

int runRepl() {
    std::cout << "gay-lang REPL. Press " << terminal::EndOfInputKeys << " to exit\n";
    Compiler compiler;
    VirtualMachine vm(terminal::writeLine, terminal::readLine, terminal::sleepFor);

    while (const auto code = readCode()) {
        const auto line = compiler.compileReplLine(*code);
        const std::string problems = render(compiler.diagnostics());
        if (!problems.empty()) std::cerr << problems << '\n';
        if (!line) continue;

        vm.load(compiler.program());
        try {
            Value result;
            for (const uint32_t entryPoint : line->entryPoints) result = vm.run(entryPoint);
            if (!line->resultType.empty()) std::cout << inspect(result) << "  : " << line->resultType << '\n';
        } catch (const RuntimeError& error) {
            std::cerr << render(error);
            compiler.discardReplLine();
        }
    }
    std::cout << '\n';
    return 0;
}

}
