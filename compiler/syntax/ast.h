#pragma once

#include "source/source_file.h"

#include <cassert>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

// Built by the parser. The Resolver and the TypeChecker fill in the rest.
namespace gay {

struct Type;
struct TypeParameter;
struct TypeAlias;
struct ClassInfo;
struct ClassMethod;
struct Symbol;
struct TypeSymbol;

struct Expr;
struct Stmt;
struct TypeExpr;
using ExprPtr = std::unique_ptr<Expr>;
using StmtPtr = std::unique_ptr<Stmt>;
using TypeExprPtr = std::unique_ptr<TypeExpr>;

// Checks the kind of a node and casts it to its real type.
template <typename T, typename Node>
T& as(Node& node) {
    assert(node.kind == T::Kind);
    return static_cast<T&>(node);
}

template <typename T, typename Node>
const T& as(const Node& node) {
    assert(node.kind == T::Kind);
    return static_cast<const T&>(node);
}

template <typename T, typename Node>
T* tryAs(Node* node) {
    return node && node->kind == T::Kind ? static_cast<T*>(node) : nullptr;
}

template <typename T, typename Node>
const T* tryAs(const Node* node) {
    return node && node->kind == T::Kind ? static_cast<const T*>(node) : nullptr;
}

// ─── Type expressions ────────────────────────────────────

enum class TypeExprKind {
    Name, Null, Literal, Template, List, Tuple, Table, Arrow, Union, Intersection,
    KeyOf, Access, Readonly, Mapped, Conditional, Infer, TypeOf, Predicate,
};

struct TypeExpr {
    const TypeExprKind kind;
    Span span;

    explicit TypeExpr(TypeExprKind kind) : kind(kind) {}
    virtual ~TypeExpr() = default;
};

template <TypeExprKind K>
struct TypeExprNode : TypeExpr {
    static constexpr TypeExprKind Kind = K;
    TypeExprNode() : TypeExpr(K) {}
};

// The T in `<T: Bound = Fallback>`
struct TypeParameterNode {
    std::string name;
    Span span;
    TypeExprPtr bound;
    TypeExprPtr fallback;
    TypeSymbol* symbol = nullptr; // filled in by the Resolver
};

struct NameTypeExpr : TypeExprNode<TypeExprKind::Name> {
    std::string name;
    std::vector<TypeExprPtr> arguments;
    TypeSymbol* symbol = nullptr; // filled in by the Resolver
};

struct NullTypeExpr : TypeExprNode<TypeExprKind::Null> {};

struct LiteralTypeExpr : TypeExprNode<TypeExprKind::Literal> {
    ExprPtr value; // Boolean, Number, String
};

// `text${T}text`, in the same form as a TemplateExpr
struct TemplateTypeExpr : TypeExprNode<TypeExprKind::Template> {
    std::vector<std::string> texts;
    std::vector<TypeExprPtr> types;
};

// T[]
struct ListTypeExpr : TypeExprNode<TypeExprKind::List> {
    TypeExprPtr element;
};

// [A, B?, ...C]
struct TupleTypeExpr : TypeExprNode<TypeExprKind::Tuple> {
    struct Element {
        TypeExprPtr type;
        bool isOptional = false;
        bool isSpread = false;
    };
    std::vector<Element> elements;
};

struct TableTypeExpr : TypeExprNode<TypeExprKind::Table> {
    struct Field {
        std::string name;
        Span nameSpan;
        bool isReadonly;
        bool isOptional;
        TypeExprPtr type;
    };
    struct Indexer {
        Span span;
        bool isReadonly;
        TypeExprPtr key;
        TypeExprPtr value;
    };
    std::vector<Field> fields;
    std::vector<Indexer> indexers;
};

// <T>(A, B?, ...C) => D
struct ArrowTypeExpr : TypeExprNode<TypeExprKind::Arrow> {
    struct Parameter {
        std::string name; // can be empty
        bool isOptional = false;
        bool isRest = false;
        TypeExprPtr type;
    };
    std::vector<TypeParameterNode> typeParameters;
    std::vector<Parameter> parameters;
    TypeExprPtr result;
};

struct UnionTypeExpr : TypeExprNode<TypeExprKind::Union> {
    std::vector<TypeExprPtr> members;
};

struct IntersectionTypeExpr : TypeExprNode<TypeExprKind::Intersection> {
    std::vector<TypeExprPtr> members;
};

// 키오브 T
struct KeyOfTypeExpr : TypeExprNode<TypeExprKind::KeyOf> {
    TypeExprPtr object;
};

// T[K]
struct AccessTypeExpr : TypeExprNode<TypeExprKind::Access> {
    TypeExprPtr object;
    TypeExprPtr key;
};

// 리드온리 T
struct ReadonlyTypeExpr : TypeExprNode<TypeExprKind::Readonly> {
    TypeExprPtr type;
};

// { 리드온리 [K in Keys => Name]?: Value }
struct MappedTypeExpr : TypeExprNode<TypeExprKind::Mapped> {
    enum class Change { None, Add, Remove };
    TypeParameterNode key; // its bound is what it goes through
    TypeExprPtr name;
    TypeExprPtr value;
    Change optional = Change::None;
    Change readonly = Change::None;
};

// Subject in Pattern ? WhenTrue : WhenFalse
struct ConditionalTypeExpr : TypeExprNode<TypeExprKind::Conditional> {
    TypeExprPtr subject;
    TypeExprPtr pattern;
    TypeExprPtr whenTrue;
    TypeExprPtr whenFalse;
    std::vector<TypeSymbol*> inferred; // every 인퍼 in the pattern, filled in by the Resolver
};

// 인퍼 T
struct InferTypeExpr : TypeExprNode<TypeExprKind::Infer> {
    TypeParameterNode parameter;
};

// 타입오브 name.field
struct TypeOfTypeExpr : TypeExprNode<TypeExprKind::TypeOf> {
    ExprPtr value;
};

// `parameter in T`, only as the return type of a function
struct PredicateTypeExpr : TypeExprNode<TypeExprKind::Predicate> {
    std::string name;
    Span nameSpan;
    TypeExprPtr type;
    size_t parameter = 0; // the position, filled in by the Resolver
};

// ─── Functions and blocks ───────────────────────────────

struct Block {
    Span span;
    std::vector<StmtPtr> statements;
};

// The first parameter of a method, which gets the object or table that it is called on
constexpr std::string_view SelfName = "나";

// Whether a function runs as machine code. That is faster than bytecode, and does exactly the same.
struct NativeAttribute {
    bool isUsed = true;        // 사용
    bool appliesInside = true; // 안쪽: whether it is also for the functions inside
};

struct FunctionNode {
    struct Parameter {
        std::string name;
        Span span;
        bool isOptional = false;
        TypeExprPtr annotation;
        Symbol* symbol = nullptr; // filled in by the Resolver
    };

    std::string name;
    Span span;
    std::vector<TypeParameterNode> typeParameters;
    std::vector<Parameter> parameters;
    TypeExprPtr returnAnnotation;
    Block body;
    ExprPtr expressionBody; // used instead of body for `(x) => expression`
    std::optional<NativeAttribute> native; // @게이티브 before the function, or #게이티브 for the code of a file

    std::vector<Symbol*> captures; // filled in by the Resolver
    const Type* type = nullptr;    // filled in by the TypeChecker

    bool hasSelf() const { return !parameters.empty() && parameters.front().name == SelfName; }
};

// ─── Expressions ────────────────────────────────────────────

enum class ExprKind {
    Null, Boolean, Number, String, Template,
    Name, Table, Function,
    Unary, NonNull, Readonly, Binary, Logical, InstanceCheck,
    Member, Index, Call, MethodCall,
};

struct Expr {
    const ExprKind kind;
    Span span;

    // The TypeChecker fills in the following.
    const Type* type = nullptr;
    // If the value comes from an `아무거나`, it must be checked against this type at run time.
    const Type* guard = nullptr;

    explicit Expr(ExprKind kind) : kind(kind) {}
    virtual ~Expr() = default;
};

template <ExprKind K>
struct ExprNode : Expr {
    static constexpr ExprKind Kind = K;
    ExprNode() : Expr(K) {}
};

struct NullExpr : ExprNode<ExprKind::Null> {};

struct BooleanExpr : ExprNode<ExprKind::Boolean> {
    bool value = false;
};

struct NumberExpr : ExprNode<ExprKind::Number> {
    double value = 0;
};

struct StringExpr : ExprNode<ExprKind::String> {
    std::string value;
};

// texts[0] values[0] texts[1] values[1] ... texts[n]
struct TemplateExpr : ExprNode<ExprKind::Template> {
    std::vector<std::string> texts;
    std::vector<ExprPtr> values;
};

struct NameExpr : ExprNode<ExprKind::Name> {
    std::string name;
    Symbol* symbol = nullptr; // filled in by the Resolver, empty if the name does not exist
};

struct TableExpr : ExprNode<ExprKind::Table> {
    enum class ItemKind { Positional, Named, Computed };
    struct Item {
        ItemKind kind;
        std::string name; // Named
        Span keySpan;
        ExprPtr key;      // Computed
        ExprPtr value;
    };
    std::vector<Item> items;
};

struct FunctionExpr : ExprNode<ExprKind::Function> {
    std::unique_ptr<FunctionNode> function;
};

enum class UnaryOperator { Negate, Not };

struct UnaryExpr : ExprNode<ExprKind::Unary> {
    UnaryOperator op{};
    ExprPtr operand;
};

// value!
struct NonNullExpr : ExprNode<ExprKind::NonNull> {
    ExprPtr operand;
};

// 리드온리 ["위", "아래"]
struct ReadonlyExpr : ExprNode<ExprKind::Readonly> {
    ExprPtr operand;
};

enum class BinaryOperator {
    Add, Subtract, Multiply, Divide, FloorDivide, Modulo, Power,
    Equal, NotEqual, Less, LessEqual, Greater, GreaterEqual,
};

struct BinaryExpr : ExprNode<ExprKind::Binary> {
    BinaryOperator op{};
    ExprPtr left;
    ExprPtr right;
};

enum class LogicalOperator { And, Or, Coalesce };

struct LogicalExpr : ExprNode<ExprKind::Logical> {
    LogicalOperator op{};
    ExprPtr left;
    ExprPtr right;
};

// value in 고양이
struct InstanceCheckExpr : ExprNode<ExprKind::InstanceCheck> {
    ExprPtr value;
    std::string className;
    Span nameSpan;
    TypeSymbol* symbol = nullptr; // filled in by the Resolver
};

struct MemberExpr : ExprNode<ExprKind::Member> {
    ExprPtr object;
    std::string name;
    Span nameSpan;
    Symbol* symbol = nullptr;            // if this is a member of a library, like 수학.내림
    const ClassMethod* method = nullptr; // if this is a function of a 게익체, like 고양이.소리. Filled in by the TypeChecker.
};

struct IndexExpr : ExprNode<ExprKind::Index> {
    ExprPtr object;
    ExprPtr key;
};

// What the TypeChecker finds out about a call
struct CallFacts {
    bool isDynamic = false;       // the arguments must be checked at run time
    bool isFreshResult = false;   // the result is a literal that was just passed in, as in `같은("원")`
    const Type* target = nullptr; // the type of the function, with every T filled in
    const ClassInfo* parent = nullptr; // for `동물(나, ...)` in the constructor of a child, the 동물
};

struct CallExpr : ExprNode<ExprKind::Call> {
    ExprPtr callee;
    std::vector<TypeExprPtr> typeArguments;
    std::vector<ExprPtr> arguments;
    CallFacts facts;
};

// object:method(arguments)
struct MethodCallExpr : ExprNode<ExprKind::MethodCall> {
    ExprPtr object;
    std::string name;
    Span nameSpan;
    std::vector<TypeExprPtr> typeArguments;
    std::vector<ExprPtr> arguments;
    CallFacts facts;
};

// ─── Statements ────────────────────────────────────────────

enum class StmtKind {
    Expression, Variable, Assign, If, While, For, ForIn,
    Break, Continue, Return, Try, Block, Function, Class, TypeAlias, Import,
};

struct Stmt {
    const StmtKind kind;
    Span span;

    explicit Stmt(StmtKind kind) : kind(kind) {}
    virtual ~Stmt() = default;
};

template <StmtKind K>
struct StmtNode : Stmt {
    static constexpr StmtKind Kind = K;
    StmtNode() : Stmt(K) {}
};

struct ExpressionStmt : StmtNode<StmtKind::Expression> {
    ExprPtr expression;
};

struct VariableStmt : StmtNode<StmtKind::Variable> {
    bool isConst = false;
    bool isExported = false;
    std::string name;
    Span nameSpan;
    TypeExprPtr annotation;
    ExprPtr initializer; // 보추 if missing
    Symbol* symbol = nullptr;
};

struct AssignStmt : StmtNode<StmtKind::Assign> {
    ExprPtr target; // Name, Member, Index
    std::optional<BinaryOperator> op;
    Span operatorSpan;
    ExprPtr value;
};

struct IfStmt : StmtNode<StmtKind::If> {
    ExprPtr condition;
    Block thenBlock;
    StmtPtr otherwise; // If (또는) or Block (그 외)
};

// The outer variables that a loop or 시도 assigns. They lose their narrowed types. Filled in by the Resolver.
using AssignedSymbols = std::vector<Symbol*>;

struct WhileStmt : StmtNode<StmtKind::While> {
    ExprPtr condition;
    Block body;
    AssignedSymbols assigned;
};

struct ForStmt : StmtNode<StmtKind::For> {
    StmtPtr initializer;
    ExprPtr condition;
    StmtPtr update;
    Block body;
    AssignedSymbols assigned;
};

struct ForInStmt : StmtNode<StmtKind::ForIn> {
    struct Variable {
        std::string name;
        Span span;
        Symbol* symbol = nullptr; // empty for `_`
    };
    Variable key;
    std::optional<Variable> value;
    ExprPtr subject;
    Block body;
    AssignedSymbols assigned;
};

struct BreakStmt : StmtNode<StmtKind::Break> {};
struct ContinueStmt : StmtNode<StmtKind::Continue> {};

struct ReturnStmt : StmtNode<StmtKind::Return> {
    ExprPtr value;
};

struct TryStmt : StmtNode<StmtKind::Try> {
    Block body;
    std::optional<Block> catchBlock;
    std::string catchName;
    Span catchNameSpan;
    Symbol* catchSymbol = nullptr;
    std::optional<Block> finallyBlock;
    AssignedSymbols assigned;
};

struct BlockStmt : StmtNode<StmtKind::Block> {
    Block block;
};

struct FunctionStmt : StmtNode<StmtKind::Function> {
    bool isExported = false;
    Span nameSpan;
    std::unique_ptr<FunctionNode> function;
    Symbol* symbol = nullptr;
};

// 게익체 고양이<T> 확장 동물 { ... }
struct ClassStmt : StmtNode<StmtKind::Class> {
    // 내부 리드온리 name?: Type = value
    struct Field {
        std::string name;
        Span nameSpan;
        bool isPrivate = false;
        bool isReadonly = false;
        bool isOptional = false;
        TypeExprPtr annotation;
        ExprPtr initializer;
    };
    // 내부 name(나, ...): Type { ... }
    struct Method {
        Span nameSpan;
        bool isPrivate = false;
        bool isAbstract = false;    // it has no body, so a 게익체 that extends this one has to write it
        bool isConstructor = false; // it has the name of the 게익체 and fills in a new object
        std::unique_ptr<FunctionNode> function;

        bool hasSelf() const { return function->hasSelf(); }
    };

    bool isExported = false;
    std::string name;
    Span nameSpan;
    std::vector<TypeParameterNode> typeParameters;
    TypeExprPtr base; // after `확장`
    std::vector<Field> fields;
    std::vector<Method> methods;
    // Stands for the constructor if nobody wrote one. The values of the fields are computed in it.
    std::unique_ptr<FunctionNode> implicitConstructor;

    // Filled in by the Resolver.
    Symbol* symbol = nullptr;
    TypeSymbol* typeSymbol = nullptr;
    bool needsValues = false; // a type in it depends on a `타입오브`, so its members are only known from its own line on

    FunctionNode& constructor() const {
        for (const Method& method : methods) {
            if (method.isConstructor) return *method.function;
        }
        return *implicitConstructor;
    }
};

struct TypeAliasStmt : StmtNode<StmtKind::TypeAlias> {
    bool isExported = false;
    std::string name;
    Span nameSpan;
    std::vector<TypeParameterNode> typeParameters;
    TypeExprPtr definition;
    // Filled in by the Resolver.
    TypeSymbol* symbol = nullptr;
    bool needsValues = false; // it depends on a `타입오브`, so it is only known from its own line on
};

struct ImportStmt : StmtNode<StmtKind::Import> {
    struct Name {
        std::string name;
        Span span;
    };
    std::vector<Name> names;
    std::string path;
    Span pathSpan;
};

// A file. Its top-level statements are the body of a function without parameters.
struct Module {
    const SourceFile* source = nullptr;
    FunctionNode main;
    const Expr* echo = nullptr; // the last expression, whose result the REPL shows
};

}
