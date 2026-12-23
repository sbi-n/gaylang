#pragma once

#include "bytecode/class_descriptor.h"
#include "compiler/ir/ir.h"
#include "compiler/syntax/ast.h"
#include "compiler/types/subtyping.h"
#include "compiler/types/type.h"

#include <memory>
#include <span>
#include <unordered_map>
#include <unordered_set>

namespace gay::ir {

// What becomes of a file
struct LoweredModule {
    std::vector<Function> functions; // every one after those that it can call by name, so the top-level code comes last
    std::vector<std::unique_ptr<ClassDescriptor>> classes;
};

// Turns the checked AST into IR. This is where syntactic sugar, short circuits, closures and `결국` are resolved.
//   lowering.cpp          statements and expressions
//   lowering_classes.cpp  게익체 and their objects
class Lowering {
public:
    // The first free positions in the program. The top-level code gets the one for functions, the rest of the file follows.
    Lowering(TypeStore& store, const SourceFile& source, uint32_t firstFunction, uint32_t firstClass)
        : store_(store), subtyping_(store), source_(source), nextIndex_(firstFunction), nextClass_(firstClass) {}

    // canBeContinued: whether later code may extend what this file declares, although it is not exported
    LoweredModule lower(const Module& module, bool canBeContinued);

private:
    struct LoopTarget {
        BlockId onBreak;
        BlockId onContinue;
        size_t tryDepth;
    };

    // A `시도` or `처리` region that we are currently in
    struct TryRegion {
        std::optional<BlockId> handler;
        Register errorRegister = NoRegister;
        const gay::Block* finallyBlock = nullptr; // to run when leaving
    };

    struct FunctionState {
        const FunctionNode* node;
        Function function;
        BlockId currentBlock = 0;
        std::unordered_map<const Symbol*, Register> registers;
        std::vector<LoopTarget> loops;
        std::vector<TryRegion> tries;
        bool isNativeInside = false; // what functions inside of it are, unless they have an attribute themselves
    };

    // What `object.name` or `object[key]` stands for
    struct Place {
        enum class Kind {
            Slot,   // field number index of an object
            Member, // the member called key, of an object whose 게익체 is not certain or of a table
            Field,  // the field constants[index] of a table
            Index,  // the element key of a table
        };
        Kind kind;
        Register object;
        Register key;
        uint32_t index;
        Span span;
    };

    uint32_t lowerFunction(const FunctionNode& node);
    // node: the function whose variables the code uses
    void beginFunction(const FunctionNode& node, uint32_t index, std::string name, size_t parameterCount);
    void addParameterGuards(const FunctionType& type);
    void bindParameters(const FunctionNode& node);
    void lowerBody(const FunctionNode& node);
    void endFunction();

    // Statements
    void lowerBlock(const gay::Block& block);
    void lowerStatement(const Stmt& statement);
    void lowerVariable(const VariableStmt& statement);
    void lowerFunctionVariable(Symbol& symbol, const FunctionNode& node, Span span);
    void lowerAssign(const AssignStmt& statement);
    void lowerIf(const IfStmt& statement);
    void lowerWhile(const WhileStmt& statement);
    void lowerFor(const ForStmt& statement);
    void lowerForIn(const ForInStmt& statement);
    void lowerReturn(const ReturnStmt& statement);
    void lowerTry(const TryStmt& statement);
    void leaveLoop(bool isBreak, Span span);
    void runFinallyBlocks(size_t downTo);

    // Expressions
    Register lowerExpression(const Expr& expression);
    Register lowerValue(const Expr& expression);
    Register lowerName(const NameExpr& expression);
    Register lowerBinary(const BinaryExpr& expression);
    Register lowerLogical(const LogicalExpr& expression);
    Register lowerCoalesce(Register value, const Expr& fallback, Span span);
    Register lowerTemplate(const TemplateExpr& expression);
    Register lowerTable(const TableExpr& expression);
    Register lowerFunctionExpression(const FunctionNode& node, Span span);
    Register lowerCall(const CallExpr& expression);
    Register lowerBuiltinCall(const CallExpr& expression, const Symbol& callee);
    Register lowerMethodCall(const MethodCallExpr& expression);
    Register emitCall(std::vector<Register> args, const CallFacts& facts, Span span, uint32_t function = UnknownFunction);
    Register emitBinary(BinaryOperator op, Register left, Register right, bool isText, Span span);
    void collectConcat(const Expr& expression, std::vector<Register>& parts);
    void lowerCondition(const Expr& expression, BlockId whenTrue, BlockId whenFalse);
    bool isText(const Expr& expression);

    // Members
    Place placeOf(const Expr& expression); // evaluates everything that says where it is
    Register readPlace(const Place& place);
    void writePlace(const Place& place, Register value);
    Register lowerMethod(Register object, const MethodCallExpr& call);

    // Declarations of a 게익체
    void findReplacements(const std::vector<const ClassStmt*>& declarations, bool canBeContinued);
    bool isFinal(const ClassInfo& info, const ClassMethod& method) const;
    void lowerClass(const ClassStmt& statement);
    void lowerMethodDefinition(const ClassStmt& statement, const ClassStmt::Method& method, const ClassInfo& info, uint32_t index);
    void lowerImplicitConstructor(const ClassStmt& statement, const ClassInfo& info);
    void lowerCreator(const ClassStmt& statement, const ClassInfo& info, uint32_t index);
    using GivenValues = std::unordered_map<const ClassField*, Register>;
    void initializeFields(const ClassStmt& statement, const ClassInfo& info, const GivenValues& given);
    ClassDescriptor describe(const ClassInfo& info);

    // Objects
    Register lowerCreation(const CallExpr& call, const ClassInfo& info);
    Register lowerParentConstructor(const CallExpr& call);
    std::vector<Register> lowerCreationArguments(const ClassInfo& info, std::span<const ExprPtr> arguments);
    std::vector<Register> unpackFields(const ClassInfo& info, Register table, bool canBeNull, Span span);
    Register createObject(const ClassInfo& info, std::vector<Register> values, Span span);
    void callConstructor(const ClassInfo& info, Register object, const std::vector<Register>& values, Span span);

    // Variables
    Register readSymbol(const Symbol& symbol, Span span);
    void writeSymbol(const Symbol& symbol, Register value, Span span);
    void initializeSymbol(const Symbol& symbol, Register value, Span span);
    // If the variable captures itself, creates an empty box before its value is computed.
    void createEarlyBox(const Symbol& symbol);
    // Closures get the box itself and not its content.
    Register rawSymbol(const Symbol& symbol, Span span);

    // Instructions
    Register emit(Op op, std::vector<Register> args, Span span, uint32_t index = 0);
    void emitEffect(Op op, std::vector<Register> args, Span span, uint32_t index = 0);
    Register emitConstant(const Constant& constant, Span span);
    // The value of a register that was just set, if that is a constant
    std::optional<Constant> constantIn(Register reg);
    void emitCopy(Register dest, Register source, Span span);
    void guard(Register value, const Type* type, Span span);
    Register newRegister() { return state().function.registerCount++; }

    BlockId newBlock();
    void switchTo(BlockId block) { state().currentBlock = block; }
    void terminate(Terminator terminator);
    void jump(BlockId target, Span span) { terminate({TerminatorKind::Jump, {}, target, 0, {span}}); }

    FunctionState& state() { return *states_.back(); }

    TypeStore& store_;
    Subtyping subtyping_;
    const SourceFile& source_;
    uint32_t nextIndex_;
    uint32_t nextClass_;
    std::vector<std::unique_ptr<FunctionState>> states_;
    std::vector<Function> functions_;
    std::vector<std::unique_ptr<ClassDescriptor>> classes_;
    std::unordered_set<const ClassInfo*> closedClasses_; // only this file can extend them
    std::unordered_multimap<const ClassMethod*, const ClassInfo*> replacements_; // which 게익체 write a method again

    const Expr* echo_ = nullptr;
    Register echoRegister_ = NoRegister;
};

}
