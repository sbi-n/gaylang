#pragma once

#include "bytecode/program.h"
#include "compiler/ir/inliner.h"
#include "compiler/semantic/symbol.h"
#include "compiler/syntax/ast.h"
#include "compiler/types/type.h"
#include "source/diagnostic.h"

#include <compare>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace gay {

// The whole way from source to bytecode:
//   Lexer → Parser → Resolver → TypeChecker → Lowering → Inliner → prepareForBytecode → emit
// Whatever a program around the compiler adds to it is in compiler_host.cpp.
class Compiler {
public:
    Compiler();

    // Compiles a file, and everything it imports that is not known yet. Returns the functions to run, in order.
    // Returns nullopt if there are problems, which are in diagnostics().
    std::optional<std::vector<uint32_t>> compileFile(const std::filesystem::path& path);
    // Forgets the files that were just compiled. Used when running them failed.
    void discardNewModules();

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

    // Lets VirtualMachine::stop end every loop.
    void makeStoppable() { canBeStopped_ = true; }

    // Receives the optimized IR of every function.
    void onIr(std::function<void(const std::string&)> listener) { irListener_ = std::move(listener); }

    // ─── For a program around the compiler ───

    // A name that it adds, and the rules that check at run time what it passes to a script. A rule without a typeName
    // accepts everything.
    struct Definition {
        std::string library; // that the name is a member of. Can be empty.
        std::string name;
        const Type* type;
        TypeGuard rule;

        bool isFunction = false;
        std::vector<TypeGuard> parameters;
        std::optional<TypeGuard> rest; // for any number of further arguments
        TypeGuard result;
    };
    // For a name like `print` or `수학.내림`. The type is written in the language itself.
    // Returns nullopt if there are problems, which are in diagnostics().
    std::optional<Definition> readDefinition(std::string_view name, std::string type);

    struct GlobalSlots {
        uint32_t value;
        std::optional<uint32_t> library;
    };
    // Makes the name known to all files that are compiled later. Returns where its value belongs.
    GlobalSlots declare(const Definition& definition);

    // Adds a file that exists only in memory, or replaces it. Such a file never sees the disk.
    void addFile(const std::filesystem::path& path, std::string text);
    bool isCompiled(const std::filesystem::path& path) const { return findModule(path) != nullptr; }
    // Makes everything that a compiled file exports known to all files that are compiled later.
    void share(const std::filesystem::path& path);

    struct Export {
        uint32_t slot;
        TypeGuard rule;
    };
    // Something that a compiled file exports. If a type is given, it must fit.
    // Returns nullopt if there are problems, which are in diagnostics().
    std::optional<Export> findExport(const std::filesystem::path& path, const std::string& name,
                                     std::optional<std::string> type);

private:
    // Where a file is. The ones in memory only see each other.
    struct Place {
        std::filesystem::path path;
        bool isInMemory = false;

        auto operator<=>(const Place&) const = default;
    };
    struct CompiledModule {
        std::unique_ptr<Module> ast;
        ModuleExports exports;
        const Scope* topLevel = nullptr;
        enum class State { Compiling, Ready, Failed };
        State state = State::Compiling;
    };

    void declareBuiltins();
    const SourceFile& addSource(std::string name, std::string text);
    // The path of a file as an import may write it, with `.gay` at its end
    static std::filesystem::path withExtension(std::filesystem::path path);
    Place placeOf(const std::filesystem::path& path) const;
    // The same for every way to write the path of a file
    static Place keyOf(const Place& file);
    std::optional<std::string> read(const Place& file) const;
    const CompiledModule* compileModule(const Place& file);
    const ModuleExports* importModule(const ImportStmt& statement, const Reporter& report, const Place& directory);
    bool compileSource(CompiledModule& module, const SourceFile& source, const Place& directory, const Scope& outer, bool isRepl);
    void generate(const Module& module, const SourceFile& source, bool isRepl);
    void forget(const Place& key);
    const CompiledModule* findModule(const std::filesystem::path& path) const;
    // The type that a text spells. Returns nullptr if there are problems.
    const Type* readType(const std::string& name, std::string text, const Scope& scope);
    void addProblem(std::string message);

    std::optional<NativeAttribute> nativeForFiles_;
    std::optional<NativeAttribute> nativeForRepl_; // of the last REPL line that had one
    bool canBeStopped_ = false;
    Diagnostics diagnostics_;
    TypeStore types_;
    SymbolArena symbols_;
    Scope builtinScope_;
    ir::Inliner inliner_;
    Program program_;
    std::vector<uint32_t> entryPoints_;
    std::vector<std::unique_ptr<SourceFile>> sources_;
    CompiledModule builtinTypes_;
    std::map<std::filesystem::path, std::string> files_; // the ones in memory
    std::map<Place, CompiledModule> modules_;
    std::vector<std::unique_ptr<Module>> typeTexts_; // the types come from there
    std::function<void(const std::string&)> irListener_;

    std::vector<std::unique_ptr<CompiledModule>> replLines_;
    std::vector<const Scope*> replScopes_;
    // Files that the last compilation has read. If it fails they are forgotten, so the next import starts over.
    std::vector<Place> newModules_;
    std::vector<std::map<Place, CompiledModule>::node_type> discardedModules_; // code that already ran may refer to them
};

}
