#include "compiler/compiler.h"

#include "compiler/builtins.h"
#include "compiler/codegen/emitter.h"
#include "compiler/ir/lowering.h"
#include "compiler/ir/optimizer.h"
#include "compiler/semantic/resolver.h"
#include "compiler/syntax/lexer.h"
#include "compiler/syntax/parser.h"
#include "compiler/types/checker.h"
#include "support/paths.h"

#include <algorithm>
#include <fstream>
#include <iterator>
#include <sstream>
#include <utility>

namespace gay {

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
    diagnostics_ = {};
    entryPoints_.clear();
    newModules_.clear();
    const Place file = placeOf(path);
    forget(keyOf(file));
    if (!compileModule(file)) addProblem("Cannot open `" + textOf(path) + "`");
    if (!diagnostics_.hasErrors()) return entryPoints_;
    discardNewModules();
    return std::nullopt;
}

std::filesystem::path Compiler::withExtension(std::filesystem::path path) {
    constexpr std::string_view SourceExtension = ".gay";
    if (path.extension() != SourceExtension) path += SourceExtension;
    return path;
}

Compiler::Place Compiler::placeOf(const std::filesystem::path& path) const {
    const std::filesystem::path normal = withExtension(path).lexically_normal();
    if (files_.contains(normal)) return {normal, true};
    return {path, false};
}

Compiler::Place Compiler::keyOf(const Place& file) {
    std::error_code ignored;
    return {file.isInMemory ? file.path.lexically_normal() : std::filesystem::weakly_canonical(file.path, ignored), file.isInMemory};
}

std::optional<std::string> Compiler::read(const Place& file) const {
    if (file.isInMemory) {
        const auto found = files_.find(file.path.lexically_normal());
        return found == files_.end() ? std::nullopt : std::optional(found->second);
    }
    std::error_code ignored;
    if (!std::filesystem::is_regular_file(file.path, ignored)) return std::nullopt;
    std::ifstream stream(file.path, std::ios::binary);
    if (!stream) return std::nullopt;
    std::ostringstream content;
    content << stream.rdbuf();
    return std::move(content).str();
}

const Compiler::CompiledModule* Compiler::compileModule(const Place& file) {
    const Place key = keyOf(file);
    if (const auto known = modules_.find(key); known != modules_.end()) return &known->second;

    std::optional<std::string> text = read(file);
    if (!text) return nullptr;
    const SourceFile& source = addSource(textOf(file.path.lexically_normal()), std::move(*text));

    CompiledModule& module = modules_[key];
    newModules_.push_back(key);
    const bool isCompiled = compileSource(module, source, {file.path.parent_path(), file.isInMemory}, builtinScope_, false);
    module.state = isCompiled ? CompiledModule::State::Ready : CompiledModule::State::Failed;
    return &module;
}

const ModuleExports* Compiler::importModule(const ImportStmt& statement, const Reporter& report, const Place& directory) {
    const Place file{withExtension(directory.path / pathFrom(statement.path)), directory.isInMemory};
    const CompiledModule* module = compileModule(file);
    if (!module) {
        report.error(statement.pathSpan, "Cannot find file: " + textOf(file.path.lexically_normal()));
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

void Compiler::forget(const Place& key) {
    if (auto module = modules_.extract(key)) discardedModules_.push_back(std::move(module));
}

void Compiler::discardNewModules() {
    for (const Place& key : std::exchange(newModules_, {})) forget(key);
}

// ─── REPL ────────────────────────────────────────────────────

std::optional<Compiler::ReplLine> Compiler::compileReplLine(std::string text) {
    diagnostics_ = {};
    entryPoints_.clear();
    newModules_.clear();
    const SourceFile& source = addSource("<repl>", std::move(text));
    const Scope& outer = replScopes_.empty() ? builtinScope_ : *replScopes_.back();

    CompiledModule& line = *replLines_.emplace_back(std::make_unique<CompiledModule>());
    if (!compileSource(line, source, {std::filesystem::current_path()}, outer, true)) {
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

// ─── Pipeline ───────────────────────────────────────────

bool Compiler::compileSource(CompiledModule& module, const SourceFile& source, const Place& directory, const Scope& outer,
                             bool isRepl) {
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
        ir::prepareForBytecode(function, canBeStopped_);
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
