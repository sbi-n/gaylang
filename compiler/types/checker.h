#pragma once

#include "compiler/semantic/symbol.h"
#include "compiler/syntax/ast.h"
#include "compiler/types/inference.h"
#include "compiler/types/narrowing.h"
#include "compiler/types/subtyping.h"
#include "compiler/types/type.h"
#include "compiler/types/type_resolver.h"
#include "source/diagnostic.h"

#include <map>
#include <optional>
#include <string>
#include <vector>

namespace gay {

// Gives every expression a type and reports what does not fit.
//   checker_statements.cpp   statements and control flow
//   checker_expressions.cpp  expressions and conditions
//   checker_functions.cpp    function definitions
//   checker_calls.cpp        calls and type arguments
//   checker_tables.cpp       table literals and field access
//   checker_classes.cpp      게익체 declarations and their members
class TypeChecker {
public:
    TypeChecker(TypeStore& store, Reporter report)
        : store_(store), subtyping_(store), narrowing_(store, subtyping_),
          typeResolver_(store, subtyping_, report, [this](Expr& value) { return checkExpression(value); }), report_(report) {}

    void check(Module& module);
    // Whether a value of one type can be used as the other. Reports it if not.
    bool requireAssignable(Span span, const Type* actual, const Type* expected);

private:
    // The state of the function that is being checked
    struct FunctionContext {
        const Type* declaredResult = nullptr; // if empty, inferred from results
        const Type* resultPattern = nullptr;  // then this may tell what form they should have
        std::vector<const Type*> results;
        const TypePredicate* predicate = nullptr; // for `subject 인 T` as the return type
        const Symbol* subject = nullptr;
        bool canBeFalse = false; // whether a function with a predicate can return 구라
        std::vector<const TypeParameter*> typeParameters;
        FlowState flow;
        std::vector<std::vector<FlowState>> breaks; // for every loop, the states at its 중단
        const Symbol* created = nullptr;            // in a constructor, its `나`
        bool createsParent = false;                 // whether it also has a `동물(...)` that creates another object
        int environment = 0;                        // same number: same types given from outside
    };

    struct ConditionFlow {
        FlowState whenTrue;
        FlowState whenFalse;
    };

    // A place in a table. A value written to it must fit every type in writes.
    struct Access {
        const Type* read;
        std::vector<const Type*> writes;
        std::string obstacle; // why it cannot be written to; empty if it can
        std::string hint;
        bool isGeneric = false; // `표[k]` where the type of k contains a K
    };

    // A call. In a method call, the table itself is the first argument.
    struct Call {
        Span span;
        Span calleeSpan;
        const Type* self;
        std::vector<ExprPtr>& arguments;
        std::vector<TypeExprPtr>& typeArguments;
        const Type* expected; // can be a pattern
        CallFacts& facts;
        const Symbol* builtin = nullptr; // if one of our own functions is called by its name

        size_t selfCount() const { return self ? 1 : 0; }
    };

    // `object.name` or `object:name(...)`
    enum class Usage { Field, Method };

    // What is known about a function before its body is checked
    struct Header {
        Signature signature;                 // the result is empty if only the body tells it
        const Type* resultPattern = nullptr; // then this may tell what form it should have
    };

    // A function without a return type, while its body is checked
    struct OpenFunction {
        FunctionNode* function = nullptr;
        const Type* result = nullptr; // what is assumed so far
        bool isUsed = false;          // whether the function calls itself
    };

    // A check made only to learn a type. The code is checked again later, so its problems are dropped.
    class Speculation {
    public:
        explicit Speculation(TypeChecker& checker);
        ~Speculation();
        bool foundErrors() const;

    private:
        TypeChecker& checker_;
        size_t mark_;
        size_t errorsBefore_;
        std::optional<TypeStore::Problem> problemBefore_;
    };

    // Statements
    void checkBlock(Block& block);
    void declareTypes(const std::vector<TypeAliasStmt*>& aliases, const std::vector<ClassStmt*>& classes);
    void checkStatement(Stmt& statement);
    void checkVariable(VariableStmt& statement);
    void checkAssign(AssignStmt& statement);
    void checkIf(IfStmt& statement);
    void checkWhile(WhileStmt& statement);
    void checkFor(ForStmt& statement);
    void checkForIn(ForInStmt& statement);
    void checkReturn(ReturnStmt& statement);
    void checkTry(TryStmt& statement);
    void checkLoop(Expr* condition, const AssignedSymbols& assigned, const std::function<void()>& body);
    void forgetAssigned(FlowState& state, const AssignedSymbols& assigned);
    const Type* inferredVariableType(const VariableStmt& statement, const Type* type);
    // Whether the first value tells what a variable or a field will hold later. Reports it if not.
    bool tellsContent(const Expr& value, const std::string& name, Span nameSpan, bool isConst, const std::string& keyword);

    // Expressions
    const Type* checkExpression(Expr& expression, const Type* expected = nullptr);
    const Type* checkExpressionKind(Expr& expression, const Type* expected);
    const Type* checkTemplate(TemplateExpr& expression, const Type* expected);
    const Type* checkName(NameExpr& expression);
    const Type* checkMember(MemberExpr& expression);
    const Type* checkUnary(UnaryExpr& expression);
    const Type* checkNonNull(NonNullExpr& expression);
    const Type* checkReadonly(ReadonlyExpr& expression);
    const Type* checkBinary(BinaryExpr& expression);
    const Type* checkLogical(LogicalExpr& expression, const Type* expected);
    const Type* binaryResult(BinaryOperator op, const Type* left, const Type* right, Span leftSpan, Span rightSpan,
                             Span span);
    const Type* narrowed(const Expr& expression, const Type* type);

    ConditionFlow checkCondition(Expr& expression, const Type* expected = nullptr);
    ConditionFlow checkBranchCondition(Expr& expression);
    ConditionFlow checkEquality(BinaryExpr& expression);
    ConditionFlow checkInstanceCheck(InstanceCheckExpr& expression);
    ConditionFlow checkLogicalCondition(LogicalExpr& expression, const Type* expected);
    // `만약 (원인가(도형))` tells what 도형 is.
    void refineByPredicate(const Expr& call, ConditionFlow& condition);
    // Whether a function call cannot change what is in this place
    static bool isUnaffectedByCalls(const Expr& expression);
    void refine(FlowState& state, const Expr& expression, const std::function<const Type*(const Type*)>& narrow);
    // The type that a table or an object has for this field. Empty if there is none.
    const Type* fieldTypeOf(const Type* expanded, const Type* key);

    // Checks whether the value can be used as expected, and reports it if not.
    bool requireAssignable(Expr& expression, const Type* actual, const Type* expected);
    // For a value that is already checked and must fit several types
    void requireAll(Expr& expression, const Type* actual, const std::vector<const Type*>& accepted);
    const Type* commonOf(const std::vector<const Type*>& types);
    const Type* checkAgainst(Expr& expression, const Type* expected);

    // Whether this is a literal like `"원"` that was just written. It widens to 게이문자열 when stored in a variable place.
    bool isFreshLiteral(const Expr& expression);
    static bool createsTable(const Expr& expression);
    // In `k ?? "원"` one of several expressions becomes the value. Splits their types into fresh literals and the rest.
    struct Sources {
        std::vector<const Type*> fixed;
        std::vector<const Type*> fresh;
    };
    void collectSources(const Expr& expression, const Type* type, Sources& sources);
    const Type* widened(const Expr& expression, const Type* type);
    const Type* storedType(const Expr& expression, const Type* type);

    // Functions
    const Type* typeOfSymbol(Symbol& symbol, Span span);
    void checkFunctionStatement(FunctionStmt& statement);
    const Type* checkRecursive(Symbol& symbol, FunctionNode& function, const std::function<const Type*()>& check);
    const Type* checkFunction(FunctionNode& function, const FunctionType* expected, const Type* self,
                              const FlowState* outerFlow);
    Header headerOf(FunctionNode& function, const FunctionType* expected, const Type* self);
    std::vector<const Type*> parameterTypes(FunctionNode& function, const Signature* expected, const Type* self);
    void enterFunction(FunctionNode& function, const Signature& signature, const FlowState* outerFlow,
                       FunctionContext& context, const std::function<void()>& check);
    void checkFunctionBody(FunctionNode& function, Signature& signature, const Type* resultPattern, const FlowState* outerFlow);
    void checkResults(FunctionNode& function);
    void checkResult(Expr& value);
    const FunctionType* expectedFunction(const Type* expected);

    void checkPredicateType(const FunctionNode& function, const Signature& signature);
    void checkPredicateResult(Expr& value);
    bool isExact(FunctionNode& function, Signature signature, const FlowState* outerFlow);
    std::optional<TypePredicate> inferPredicate(FunctionNode& function, const Signature& signature,
                                                const FlowState* outerFlow);
    std::optional<TypePredicate> findPredicate(FunctionNode& function, Expr& condition, const Signature& signature,
                                               const FlowState* outerFlow, const Speculation& speculation);

    // Calls
    const Type* checkCall(CallExpr& call, const Type* expected);
    const Type* checkMethodCall(MethodCallExpr& call, const Type* expected);
    const Type* methodTypeOf(const MethodCallExpr& call, const Type* object, const Type* read);
    const Type* combineMethods(const Type* object, const std::string& name);
    const Type* combineFunctions(const std::vector<Signature>& functions);
    bool isMissingSelf(const MemberExpr& callee, const Type* type, const CallExpr& call);
    static bool isLibrary(const Expr& expression); // like 수학 or 게이블
    const Type* checkLength(CallExpr& call);
    const Type* checkCallee(const Type* callee, const Call& call);
    const Type* checkDynamicCall(const Call& call);
    const Type* checkArguments(const Signature& callee, const Call& call);
    bool passArguments(const Signature& function, const Call& call);
    void passToBuiltin(Expr& argument, const Type* parameter);
    bool reportMissingArgument(const Signature& function, const Call& call);
    bool reportWrongArgument(const Signature& function, const Call& call);
    void checkUnfinishedCalls();
    void finishCall(const Type* result, bool isHarmless);
    std::optional<Substitution> inferTypeArguments(const Signature& function, const Call& call);
    std::optional<Substitution> explicitTypeArguments(const Signature& function, const Call& call);
    Substitution formsFor(const Signature& function, const Type* expected);
    const Type* formOf(const Type* type, int depth = 3);
    const Type* checkAgainstBound(Expr& argument, const Type* type, const Type* parameter);
    // An expected type like `[K, V]` where the K and V are still to be found. It only tells the form of the value.
    bool isPattern(const Type* expected, const std::vector<const TypeParameter*>& own = {});
    const Type* typeForPattern(Expr& value, const Type* pattern);
    bool keepsLiterals(const Type* wanted);
    const Type* instantiateFor(const FunctionType& generic, const FunctionType& wanted, const Inference& outer);

    // Declarations of a 게익체
    void declareClasses(const std::vector<ClassStmt*>& statements);
    void declareMembers(const ClassStmt& statement);
    void declareMethodType(const ClassStmt::Method& node, const ClassInfo& info, ClassMethod& method);
    void declareCreation(ClassInfo& info);
    const TableType* fieldsToPass(const ClassInfo& info);
    void checkMemberName(const ClassInfo& info, const std::string& name, Span span, const ClassMethod* method);
    void checkMethodForm(const ClassStmt::Method& node);
    void checkClass(ClassStmt& statement);
    void checkFields(ClassStmt& statement, ClassInfo& info);
    void checkMethods(ClassStmt& statement, ClassInfo& info);
    const Type* checkMethod(const ClassStmt::Method& node, const ClassInfo& info, const ClassMethod& method);
    void checkReplacement(const ClassStmt::Method& node, const ClassInfo& info, const ClassMethod& method);
    Header headerOfMethod(const ClassStmt::Method& node, const ClassInfo& info, const ClassMethod& method);
    const FunctionType* inheritedType(const ClassInfo& info, const ClassMethod& method);
    const Type* selfTypeOf(const ClassStmt::Method& node, const ClassInfo& info, const FunctionType* inherited);

    // The object that a constructor fills in
    void beginCreation(const FunctionNode& function, FunctionContext& context);
    void requireFields(Span span, const std::string& action);
    void requireComplete(Span span, const std::string& action);
    const Type* checkMemberObject(MemberExpr& member, bool isWritten);
    const ClassField* ownFieldOf(const Expr& expression); // for `나.이름` inside of the constructor
    const ClassInfo* parentFilledBy(const CallExpr& call);
    const Type* checkParentConstructor(CallExpr& call, const ClassInfo& parent);

    // Uses of a 게익체
    static const ClassInfo* classNamedBy(const Expr& expression);
    const Type* checkClassName(const NameExpr& expression);
    const Type* checkClassFunction(MemberExpr& member, const ClassInfo& info);
    std::optional<Access> accessObject(const InstanceType& object, const std::string& name, Span span, Usage usage);
    bool mayUse(const ClassInfo& owner, bool isPrivate, const std::string& name, Span span);
    void reportMissingMember(const InstanceType& object, const std::string& name, Span span);
    const Type* typeOfMethod(const ClassMethod& method, Span span);
    const Type* methodOf(const Type* expanded, const std::string& name);
    const InstanceType& openedType(const InstanceCheckExpr& check);
    const Type* withoutOpened(const Type* type);

    // Tables
    const Type* checkTable(TableExpr& table, const Type* expected);
    void checkDuplicateFields(const TableExpr& table);
    // The most precise type of a value that nothing can change
    const Type* constantType(Expr& value);
    const Type* checkDynamicTable(TableExpr& table);
    const Type* checkTableAgainst(TableExpr& table, const Type* expected, const TableType& shape);
    const Type* inferTable(TableExpr& table);
    const Type* inferTableWithSelf(TableExpr& table);
    const Type* inferItem(TableExpr::Item& item, const Type* self);
    const Type* buildTable(const TableExpr& table, const std::vector<const Type*>& values, Extent extent);
    const TableType* chooseShape(TableExpr& table, const std::vector<const Type*>& candidates);
    bool canMatchShape(const TableExpr& table, const TableType& shape, int depth = 0);
    bool canHold(const Type* wanted, const Expr& value, int depth);

    bool mayBeKey(const Type* key, const Type* name);
    std::optional<Access> accessField(const Type* object, const std::string& name, Span span, Usage usage = Usage::Field);
    std::optional<Access> accessKey(const Type* object, Expr& key, Span span);
    std::optional<Access> accessTable(const TableType& table, const Type* key, Expr* keyExpression);
    std::optional<Access> accessGeneric(const Type* object, const Type* key);
    std::optional<Access> accessMembers(const Type* object, const Type* key, Expr* keyExpression, Span span,
                                        Usage usage = Usage::Field);
    std::optional<Access> accessTarget(Expr& target);
    void reportStringField(const Type* object, Span span);
    void reportMissingKey(const Type* object, const TableType& table, const Type* key, Span span);

    FlowState& flow() { return context_->flow; }
    std::string quoted(const Type* type) { return store_.quoted(type); }

    TypeStore& store_;
    Subtyping subtyping_;
    Narrowing narrowing_;
    TypeResolver typeResolver_;
    Reporter report_;
    FunctionContext* context_ = nullptr;
    // The number of calls seen so far. Tells whether another function could change a table during an expression.
    size_t callCount_ = 0;

    std::map<const Symbol*, OpenFunction> openFunctions_;

    const ClassInfo* currentClass_ = nullptr; // whose code is being checked
    const Symbol* created_ = nullptr;         // the `나` of the constructor that is being checked, also in its closures
    const Expr* passedSelf_ = nullptr;        // the `나` in `동물(나, ...)`, which may be incomplete
    // Methods without a return type, and whether their assumed type was used since it was found
    std::map<const ClassMethod*, bool> openMethods_;
    // For `x 인 상자`, the type arguments are not known. Each such check has a T of its own instead.
    std::map<const InstanceCheckExpr*, const InstanceType*> openedTypes_;
    std::set<const TypeParameter*> openedParameters_;

    // Calls of generic functions inside of themselves, whose type arguments are checked at the end
    struct UnfinishedCall {
        Substitution solution;
        Span span;
    };
    std::vector<UnfinishedCall> unfinishedCalls_;
    // For a function that is generic because of its expected type: the T of its own
    std::map<std::pair<const FunctionNode*, const Type*>, Signature> adopted_;
    // `쪼이고 a = x != 보추`: what is known about x, which never changes, if a is true and if it is false
    std::map<const Symbol*, ConditionFlow> conditions_;

    int predicateDepth_ = 0;
    int speculationDepth_ = 0;
    // Nested calls and tables are checked several times per level. Without this cache, that would be exponential.
    struct Question {
        const Expr* expression;
        const Type* expected;
        int environment;
        FlowState before;

        auto operator<=>(const Question&) const = default;
    };
    struct Answer {
        const Type* type = nullptr;
        CallFacts facts;
        FlowState after;
        size_t callCount = 0;
        std::vector<Diagnostic> diagnostics;
    };
    std::map<Question, Answer> speculated_;

    struct Environment {
        int outer;
        const FunctionNode* function;
        std::vector<const Type*> parameters;
        FlowState flow;

        auto operator<=>(const Environment&) const = default;
    };
    std::map<Environment, int> environments_;
    int environmentCount_ = 1;
    int environmentOf(Environment environment);
};

// Whether it contains a function whose parameter types have to come from its context
bool needsContext(const Expr& expression);

// Whether it contains functions with a `나`, whose type is the table itself
bool hasMethods(const TableExpr& table);

}
