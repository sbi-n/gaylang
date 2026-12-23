#pragma once

#include "bytecode/constant.h"
#include "source/source_file.h"

#include <deque>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace gay {

struct Type;
struct TypeAlias;
struct ClassInfo;
struct TypeParameter;
struct FunctionNode;
struct Module;

enum class SymbolKind { Variable, Parameter, Function, Class, Builtin };

// Which builtin functions the compiler treats specially
enum class Builtin {
    Ordinary, Len, Type, Error, Minimum, Maximum,
    OfNumber, // see BuiltinDefinition::ofNumber
    Foreign, // from the program around the compiler, so nobody knows what it does with its arguments
};

struct Scope;

// The name of a variable, a parameter, a function or a 게익체
struct Symbol {
    std::string name;
    SymbolKind kind = SymbolKind::Variable;
    Span declaration;
    bool isConst = false;

    // Only for SymbolKind::Builtin
    Builtin builtin = Builtin::Ordinary;
    Scope* members = nullptr; // of a library like 수학
    bool isHarmless = false;  // a function that neither changes a table nor calls a function

    ClassInfo* classInfo = nullptr; // only for SymbolKind::Class. As a value, it is a function that creates an object.

    // The file and function that the symbol lives in
    const Module* module = nullptr;
    const FunctionNode* owner = nullptr;

    bool isTopLevel = false;
    bool isCaptured = false;
    bool isReassigned = false;
    bool isAssignedInClosure = false;
    // A variable that captures itself before it has a value, like a recursive function. Its box must be created first.
    bool needsEarlyBox = false;
    // In how many places the value itself goes somewhere else, so that its table may get another name.
    int escapeCount = 0;
    bool escapesInClosure = false;
    // Visible to other files or to the next REPL line, so other names for the table can still appear.
    bool isShared = false;

    std::optional<uint32_t> globalSlot;

    // What it always holds, if that is known: a value like 수학.파이, or a function by its index in the program.
    // Filled in by the Lowering for the variables of the program.
    std::optional<Constant> constant;
    std::optional<uint32_t> functionIndex;

    // Filled in by the TypeChecker.
    const Type* type = nullptr;
    bool isBeingInferred = false;
    // A constant made from a literal without a type. Copied to another variable, "원" may widen to 게이문자열.
    bool hasFreshType = false;

    // Whether it is one of our own functions. They only read the tables they get, and may change the first one.
    bool isOwnFunction() const { return kind == SymbolKind::Builtin && builtin != Builtin::Foreign; }

    // Whether it always has the same value while a function that can use it runs
    bool isFixed() const { return kind == SymbolKind::Builtin || isConst || (!isReassigned && !isShared); }

    // A variable that closures share and that changes lives in a box on the heap.
    bool isBoxed() const { return isCaptured && !globalSlot && (isReassigned || needsEarlyBox); }
};

enum class TypeSymbolKind {
    Builtin, Alias, Class, Parameter,
    Unknown, // the import failed, which is already reported
};

struct TypeSymbol {
    std::string name;
    TypeSymbolKind kind = TypeSymbolKind::Builtin;
    Span declaration;

    const Type* type = nullptr;               // Builtin
    std::shared_ptr<TypeAlias> alias;         // Alias
    std::shared_ptr<ClassInfo> classInfo;     // Class
    std::shared_ptr<TypeParameter> parameter; // Parameter
};

struct Scope {
    const Scope* parent = nullptr;
    std::unordered_map<std::string, Symbol*> values;
    std::unordered_map<std::string, TypeSymbol*> types;

    Symbol* findValue(const std::string& name) const;
    TypeSymbol* findType(const std::string& name) const;
};

struct ModuleExports {
    std::map<std::string, Symbol*> values;
    std::map<std::string, TypeSymbol*> types;
};

// Owns the symbols. The AST and the types point to them, so they live as long as the compiler.
class SymbolArena {
public:
    Symbol* newSymbol() { return &symbols_.emplace_back(); }
    TypeSymbol* newTypeSymbol() { return &typeSymbols_.emplace_back(); }
    Scope* newScope(const Scope* parent) { return &scopes_.emplace_back(Scope{parent}); }
    uint32_t newGlobalSlot() { return globalCount_++; }

private:
    std::deque<Symbol> symbols_;
    std::deque<TypeSymbol> typeSymbols_;
    std::deque<Scope> scopes_;
    uint32_t globalCount_ = 0;
};

}
