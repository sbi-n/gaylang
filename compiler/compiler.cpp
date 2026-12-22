#include "compiler/compiler.h"

#include "compiler/builtins.h"
#include "compiler/codegen/emitter.h"
#include "compiler/ir/lowering.h"
#include "compiler/ir/optimizer.h"
#include "compiler/semantic/resolver.h"
#include "compiler/syntax/lexer.h"
#include "compiler/syntax/parser.h"
#include "compiler/types/checker.h"

#include <algorithm>
#include <fstream>
#include <iterator>
#include <sstream>
#include <utility>

namespace gay {

namespace {

constexpr std::string_view SourceExtension = ".gay";

std::optional<std::string> readFile(const std::filesystem::path& path) {
    std::error_code ignored;
    if (!std::filesystem::is_regular_file(path, ignored)) return std::nullopt;
    std::ifstream file(path, std::ios::binary);
    if (!file) return std::nullopt;
    std::ostringstream content;
    content << file.rdbuf();
    return std::move(content).str();
}

}

Compiler::Compiler() {
    program_.classes.push_back(std::make_unique<ClassDescriptor>(types_.anyObject()->info->name));
    declareBuiltins();
}

void Compiler::declareBuiltins() {
    declareBuiltinTypes(types_, symbols_, builtinScope_);

    const SourceFile& source = addSource("<builtins>", builtinTypesSource());
    const Reporter report(diagnostics_, source);
    CompiledModule& module = builtinTypes_;
    module.ast = Parser(Lexer(report).tokenize(), report, ParseMode::File).parseModule();
    Resolver resolver(symbols_, report, [](const ImportStmt&) { return nullptr; });
    resolver.resolve(*module.ast, declareSignatureTypes(types_, symbols_, builtinScope_));
    TypeChecker(types_, report).check(*module.ast);
    module.exports = resolver.takeExports();
    builtinScope_.types.insert(module.exports.types.begin(), module.exports.types.end());

    declareBuiltinValues(types_, symbols_, *resolver.topLevelScope(), builtinScope_);
}

const SourceFile& Compiler::addSource(std::string name, std::string text) {
    return *sources_.emplace_back(std::make_unique<SourceFile>(std::move(name), std::move(text)));
}

// ─── Files ─────────────────────────────────────────────────

std::optional<std::vector<uint32_t>> Compiler::compileFile(const std::filesystem::path& path) {
    entryPoints_.clear();
    if (!compileModule(path)) {
        if (diagnostics_.all().empty()) {
            diagnostics_.add({Severity::Error, nullptr, {}, "Cannot open `" + path.string() + "`", ""});
        }
        return std::nullopt;
    }
    if (diagnostics_.hasErrors()) return std::nullopt;
    return entryPoints_;
}

const Compiler::CompiledModule* Compiler::compileModule(const std::filesystem::path& path) {
    std::error_code ignored;
    const std::filesystem::path key = std::filesystem::weakly_canonical(path, ignored);
    if (const auto known = modules_.find(key); known != modules_.end()) return &known->second;

    std::optional<std::string> text = readFile(path);
    if (!text) return nullptr;
    const SourceFile& source = addSource(path.lexically_normal().string(), std::move(*text));

    CompiledModule& module = modules_[key];
    newModules_.push_back(key);
    const bool isCompiled = compileSource(module, source, path.parent_path(), builtinScope_, false);
    module.state = isCompiled ? CompiledModule::State::Ready : CompiledModule::State::Failed;
    return &module;
}

const ModuleExports* Compiler::importModule(const ImportStmt& statement, const Reporter& report,
                                            const std::filesystem::path& directory) {
    std::filesystem::path path = directory / statement.path;
    if (path.extension() != SourceExtension) path += SourceExtension;

    const CompiledModule* module = compileModule(path);
    if (!module) {
        report.error(statement.pathSpan, "Cannot find file: " + path.lexically_normal().string());
        return nullptr;
    }
    if (module->state == CompiledModule::State::Failed) return nullptr; // the problems of that file are already reported
    if (module->state == CompiledModule::State::Compiling) {
        report.error(statement.pathSpan, "Circular import",
                     "whichever file runs first would read names that have no value yet; move the shared parts to another file");
        return nullptr;
    }
    return &module->exports;
}

// ─── REPL ────────────────────────────────────────────────────

std::optional<Compiler::ReplLine> Compiler::compileReplLine(std::string text) {
    diagnostics_ = {};
    entryPoints_.clear();
    newModules_.clear();
    const SourceFile& source = addSource("<repl>", std::move(text));
    const Scope& outer = replScopes_.empty() ? builtinScope_ : *replScopes_.back();

    CompiledModule& line = *replLines_.emplace_back(std::make_unique<CompiledModule>());
    if (!compileSource(line, source, std::filesystem::current_path(), outer, true)) {
        discardNewModules();
        return std::nullopt;
    }

    replScopes_.push_back(line.topLevel);
    nativeForRepl_ = line.ast->main.native;
    ReplLine result{entryPoints_, ""};
    const Expr* echo = line.ast->echo;
    if (echo && echo->type != types_.null() && echo->type != types_.never()) result.resultType = types_.toString(echo->type);
    return result;
}

void Compiler::discardReplLine() {
    replScopes_.pop_back();
    discardNewModules();
}

void Compiler::discardNewModules() {
    // Code that already ran may refer to them, so they are not deleted.
    for (const std::filesystem::path& path : std::exchange(newModules_, {})) {
        discardedModules_.push_back(modules_.extract(path));
    }
}

// ─── Pipeline ───────────────────────────────────────────

bool Compiler::compileSource(CompiledModule& module, const SourceFile& source, const std::filesystem::path& directory,
                             const Scope& outer, bool isRepl) {
    const Reporter report(diagnostics_, source);
    const size_t errorsBefore = diagnostics_.errorCount();
    const auto hasFailed = [&] { return diagnostics_.errorCount() > errorsBefore; };

    std::vector<Token> tokens = Lexer(report).tokenize();
    if (hasFailed()) return false; // for example, a string that is not closed swallows the rest of the line
    module.ast = Parser(std::move(tokens), report, isRepl ? ParseMode::Repl : ParseMode::File).parseModule();
    if (hasFailed()) return false; // after a syntax error, most later errors would be wrong
    std::optional<NativeAttribute>& native = module.ast->main.native;
    if (!native) native = isRepl ? nativeForRepl_ : nativeForFiles_;

    Resolver resolver(symbols_, report, [&](const ImportStmt& statement) {
        return importModule(statement, report, directory);
    });
    if (isRepl) resolver.keepTopLevelAlive();
    resolver.resolve(*module.ast, outer);
    module.topLevel = resolver.topLevelScope();
    module.exports = resolver.takeExports();

    TypeChecker(types_, report).check(*module.ast);
    if (hasFailed()) return false;

    generate(*module.ast, source, isRepl);
    return !hasFailed();
}

void Compiler::generate(const Module& module, const SourceFile& source, bool isRepl) {
    const auto firstIndex = static_cast<uint32_t>(program_.functions.size());
    const auto firstClass = static_cast<uint32_t>(program_.classes.size());
    ir::LoweredModule lowered = ir::Lowering(types_, source, firstIndex, firstClass).lower(module, isRepl);
    std::ranges::move(lowered.classes, std::back_inserter(program_.classes));
    program_.functions.resize(firstIndex + lowered.functions.size());
    for (ir::Function& function : lowered.functions) {
        inliner_.run(function);
        ir::prepareForBytecode(function);
        if (irListener_) irListener_(ir::print(function));

        std::unique_ptr<FunctionCode> code = codegen::emit(function);
        if (!code) {
            const std::string message = "`" + function.name + "` is too large";
            diagnostics_.add({Severity::Error, &source, function.span, message, "split the function"});
            program_.functions.resize(firstIndex);
            program_.classes.resize(firstClass);
            return;
        }
        program_.functions[function.index] = std::move(code);
    }
    entryPoints_.push_back(firstIndex);
}

}
