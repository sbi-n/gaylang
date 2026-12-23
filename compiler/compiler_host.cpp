// What a program around the compiler adds to it: names, types and files

#include "compiler/builtins.h"
#include "compiler/compiler.h"
#include "compiler/ir/type_guards.h"
#include "compiler/semantic/resolver.h"
#include "compiler/syntax/lexer.h"
#include "compiler/syntax/parser.h"
#include "compiler/types/checker.h"
#include "support/paths.h"

#include <utility>

namespace gay {

namespace {

// Whether a script could also declare this name
bool isName(const std::string& text) {
    const SourceFile source("", text);
    Diagnostics problems;
    const std::vector<Token> tokens = Lexer(Reporter(problems, source)).tokenize();
    return !problems.hasErrors() && tokens.front().kind == TokenKind::Identifier && tokens.front().text == text;
}

}

void Compiler::addProblem(std::string message) {
    diagnostics_.add({Severity::Error, nullptr, {}, std::move(message), ""});
}

const Type* Compiler::readType(const std::string& name, std::string text, const Scope& scope) {
    const std::string title = "<" + name + ">"; // no script can declare a type with such a name
    const Reporter report(diagnostics_, addSource(title, std::move(text)));
    std::vector<Token> tokens = Lexer(report).tokenize();
    if (diagnostics_.hasErrors()) return nullptr;
    Module& module = *typeTexts_.emplace_back(Parser(std::move(tokens), report, ParseMode::File).parseTypeAs(title));
    if (diagnostics_.hasErrors()) return nullptr;

    Resolver resolver(symbols_, report, [](const ImportStmt&) { return nullptr; });
    resolver.resolve(module, scope);
    TypeChecker(types_, report).check(module);
    return diagnostics_.hasErrors() ? nullptr : resolver.topLevelScope()->findType(title)->alias->body;
}

// ─── Names ─────────────────────────────────────────────────

std::optional<Compiler::Definition> Compiler::readDefinition(std::string_view name, std::string type) {
    diagnostics_ = {};
    const std::string fullName(name);
    const size_t dot = fullName.find('.');
    const bool isMember = dot != std::string::npos;
    Definition definition;
    definition.library = isMember ? fullName.substr(0, dot) : "";
    definition.name = isMember ? fullName.substr(dot + 1) : fullName;
    if ((isMember && !isName(definition.library)) || !isName(definition.name)) {
        addProblem("`" + fullName + "` cannot be a name");
        return std::nullopt;
    }
    definition.type = readType(fullName, std::move(type), builtinScope_);
    if (!definition.type) return std::nullopt;

    const auto ruleFor = [&](const Type* part) { return ir::guardFor(types_, types_.constraintOf(part)); };
    definition.rule = ruleFor(definition.type);
    const auto* function = typeAs<FunctionType>(types_.expand(definition.type));
    if (!function) return definition;
    definition.isFunction = true;
    for (const Type* parameter : function->parameters) definition.parameters.push_back(ruleFor(parameter));
    if (function->rest) {
        const auto* list = typeAs<TableType>(types_.expand(function->rest));
        definition.rest = list && list->indexer ? ruleFor(list->indexer->value) : TypeGuard();
    }
    definition.result = ruleFor(function->result);
    return definition;
}

Compiler::GlobalSlots Compiler::declare(const Definition& definition) {
    const auto& [library, name, type, rule, isFunction, parameters, rest, result] = definition;
    const Symbol& symbol = declareForeignValue(types_, symbols_, library, name, type, builtinScope_);
    if (library.empty()) return {*symbol.globalSlot, std::nullopt};
    return {*symbol.globalSlot, builtinScope_.values.at(library)->globalSlot};
}

// ─── Files ─────────────────────────────────────────────────

void Compiler::addFile(const std::filesystem::path& path, std::string text) {
    const Place file{withExtension(path).lexically_normal(), true};
    forget(file);
    files_.insert_or_assign(file.path, std::move(text));
}

const Compiler::CompiledModule* Compiler::findModule(const std::filesystem::path& path) const {
    const auto found = modules_.find(keyOf(placeOf(path)));
    const bool isReady = found != modules_.end() && found->second.state == CompiledModule::State::Ready;
    return isReady ? &found->second : nullptr;
}

void Compiler::share(const std::filesystem::path& path) {
    const ModuleExports& exports = findModule(path)->exports;
    for (const auto& [name, symbol] : exports.values) builtinScope_.values.insert_or_assign(name, symbol);
    for (const auto& [name, symbol] : exports.types) builtinScope_.types.insert_or_assign(name, symbol);
}

std::optional<Compiler::Export> Compiler::findExport(const std::filesystem::path& path, const std::string& name,
                                                     std::optional<std::string> type) {
    diagnostics_ = {};
    const CompiledModule* module = findModule(path);
    if (!module) {
        addProblem("`" + textOf(path) + "` has not run yet");
        return std::nullopt;
    }
    const auto found = module->exports.values.find(name);
    if (found == module->exports.values.end()) {
        addProblem("`" + textOf(path) + "` does not export `" + name + "`");
        return std::nullopt;
    }
    const Symbol& symbol = *found->second;
    if (type) {
        const Type* wanted = readType(name, std::move(*type), *module->topLevel);
        if (!wanted) return std::nullopt;
        const Reporter report(diagnostics_, *module->ast->source);
        if (!TypeChecker(types_, report).requireAssignable(symbol.declaration, symbol.type, wanted)) return std::nullopt;
    }
    return Export{*symbol.globalSlot, ir::guardFor(types_, symbol.type)};
}

}
