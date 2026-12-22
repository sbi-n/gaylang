#pragma once

#include "compiler/semantic/symbol.h"
#include "compiler/syntax/ast.h"
#include "source/diagnostic.h"

#include <functional>
#include <set>

namespace gay {

// Connects names to symbols, and collects what decides where a variable lives (register, box or global slot).
class Resolver {
public:
    using ImportLookup = std::function<const ModuleExports*(const ImportStmt&)>;

    Resolver(SymbolArena& arena, Reporter report, ImportLookup findImport)
        : arena_(arena), report_(report), findImport_(std::move(findImport)) {}

    // Puts every top-level variable into a global slot, where any later REPL line can use and change it.
    void keepTopLevelAlive() { keepsTopLevelAlive_ = true; }

    // outer is the scope with the builtin names (and the earlier lines of the REPL).
    void resolve(Module& module, const Scope& outer);

    const Scope* topLevelScope() const { return topLevel_; }
    ModuleExports takeExports() { return std::move(exports_); }

private:
    struct ActiveFunction {
        FunctionNode* node;
        int loopDepth = 0;
        int finallyDepth = 0; // 중단 and 계속 inside a 결국 need a loopDepth above this
        bool isInsideFinally = false;
        std::vector<std::set<Symbol*>> assignedRegions;
    };

    // Statements
    void resolveBlock(Block& block);
    void resolveStatements(Block& block);
    void resolveStatement(Stmt& statement);
    void resolveVariable(VariableStmt& statement);
    void resolveAssign(AssignStmt& statement);
    void resolveIf(IfStmt& statement);
    void resolveFor(ForStmt& statement);
    void resolveForIn(ForInStmt& statement);
    void resolveTry(TryStmt& statement);
    void resolveImport(ImportStmt& statement);
    void declareTypes(Block& block);
    void declareClass(ClassStmt& statement);
    void resolveClass(ClassStmt& statement);
    void checkBase(const ClassStmt& statement, NameTypeExpr& base);
    void resolveLoopBody(Block& body);

    // Expressions
    void resolveExpression(Expr& expression);
    // An expression whose value is not stored anywhere else (left of a dot, comparisons, ...)
    void resolveBorrowed(Expr& expression);
    void resolveInitializer(Expr& expression, Symbol& symbol);
    void resolveName(NameExpr& name, bool isBorrowed);
    void resolveMember(MemberExpr& member);
    void resolveInstanceCheck(InstanceCheckExpr& check);
    void resolveArguments(const Expr* callee, std::vector<ExprPtr>& arguments);
    void resolveFunction(FunctionNode& function);

    // Types
    void resolveType(TypeExpr* type);
    void resolveTypes(std::vector<TypeExprPtr>& types);
    void resolveTypeName(NameTypeExpr& type);
    void resolveInferredType(InferTypeExpr& type);
    void resolveTypeOf(Expr& value);
    void resolveReturnType(TypeExpr* type, const std::vector<std::string>& parameterNames);
    void declareTypeParameter(TypeParameterNode& node);
    void declareTypeParameters(std::vector<TypeParameterNode>& parameters);
    void findTypesThatNeedValues(const std::vector<TypeAliasStmt*>& aliases, const std::vector<ClassStmt*>& classes);
    void reportUnreached(Span span, const std::string& name);

    // Symbols
    Symbol* declare(const std::string& name, Span span, SymbolKind kind, bool isConst);
    TypeSymbol* declareType(const std::string& name, Span span, TypeSymbolKind kind);
    void capture(Symbol& symbol);
    void assignGlobalSlots();
    // Whether the name is declared further down. Only used for the error message.
    bool isDeclaredBelow(const std::string& name) const;
    AssignedSymbols withAssignedRegion(const std::function<void()>& body);

    template <typename Body>
    void inNewScope(Body body);

    ActiveFunction& current() { return functions_.back(); }

    SymbolArena& arena_;
    Reporter report_;
    ImportLookup findImport_;
    bool keepsTopLevelAlive_ = false;

    const Module* module_ = nullptr;
    Scope* scope_ = nullptr;
    Scope* topLevel_ = nullptr;
    std::vector<ActiveFunction> functions_;
    int nestedFinally_ = 0;

    std::vector<Symbol*> declared_;
    std::vector<const Block*> openBlocks_;
    std::set<const TypeSymbol*> unreachedTypes_; // depend on a `타입오브`, and their line comes later
    const ClassStmt* classOfStatic_ = nullptr; // while a function of a 게익체 without a `나` is read
    // The conditions whose pattern is being read, with the scope for the names after 인퍼
    struct Pattern {
        ConditionalTypeExpr* condition;
        Scope* scope;
    };
    std::vector<Pattern> patterns_;
    // Whether x can be used while the right side of `쪼이고 x = ...` is read
    enum class SelfUse { Forbidden, Allowed };
    std::unordered_map<const Symbol*, SelfUse> initializing_;

    ModuleExports exports_;
};

}
