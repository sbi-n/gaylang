#pragma once

#include "bytecode/program.h"
#include "compiler/ir/inliner.h"
#include "compiler/semantic/symbol.h"
#include "compiler/syntax/ast.h"
#include "compiler/types/type.h"
#include "source/diagnostic.h"

#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace gay {

// The whole way from source to bytecode:
//   Lexer → Parser → Resolver → TypeChecker → Lowering → Inliner → prepareForBytecode → emit
class Compiler {
public:
    Compiler();

    // Compiles a file and everything it imports. Returns the functions to run, in order.
    // Returns nullopt if there are problems, which are in diagnostics().
    std::optional<std::vector<uint32_t>> compileFile(const std::filesystem::path& path);

    struct ReplLine {
        std::vector<uint32_t> entryPoints;
        std::string resultType; // empty if there is no value to show
    };
    // Continues with the names of the lines that succeeded before.
    std::optional<ReplLine> compileReplLine(std::string text);
    // Undoes the names and imports of the line that was just compiled. Used when running it failed.
    void discardReplLine();

    const Diagnostics& diagnostics() const { return diagnostics_; }
    const Program& program() const { return program_; }

    // Compiles every file as if it began with `#게이티브`, unless it has its own.
    void makeNative() { nativeForFiles_ = NativeAttribute(); }

    // Receives the optimized IR of every function.
    void onIr(std::function<void(const std::string&)> listener) { irListener_ = std::move(listener); }

private:
    struct CompiledModule {
        std::unique_ptr<Module> ast;
        ModuleExports exports;
        const Scope* topLevel = nullptr;
        enum class State { Compiling, Ready, Failed };
        State state = State::Compiling;
    };

    void declareBuiltins();
    const SourceFile& addSource(std::string name, std::string text);
    const CompiledModule* compileModule(const std::filesystem::path& path);
    const ModuleExports* importModule(const ImportStmt& statement, const Reporter& report,
                                      const std::filesystem::path& directory);
    bool compileSource(CompiledModule& module, const SourceFile& source, const std::filesystem::path& directory,
                       const Scope& outer, bool isRepl);
    void generate(const Module& module, const SourceFile& source, bool isRepl);

    std::optional<NativeAttribute> nativeForFiles_;
    std::optional<NativeAttribute> nativeForRepl_; // of the last REPL line that had one
    Diagnostics diagnostics_;
    TypeStore types_;
    SymbolArena symbols_;
    Scope builtinScope_;
    ir::Inliner inliner_;
    Program program_;
    std::vector<uint32_t> entryPoints_;
    std::vector<std::unique_ptr<SourceFile>> sources_;
    CompiledModule builtinTypes_;
    std::map<std::filesystem::path, CompiledModule> modules_;
    std::function<void(const std::string&)> irListener_;

    std::vector<std::unique_ptr<CompiledModule>> replLines_;
    std::vector<const Scope*> replScopes_;
    // Files that this line imported first. If the line fails they are forgotten, so the next import starts over.
    std::vector<std::filesystem::path> newModules_;
    std::vector<std::map<std::filesystem::path, CompiledModule>::node_type> discardedModules_;
    void discardNewModules();
};

}
