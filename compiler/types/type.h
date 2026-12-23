#pragma once

#include "compiler/types/class_info.h"

#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace gay {

enum class TypeKind {
    Error,   // a problem that is already reported; fits everything, so that it does not spread
    Never,   // 절대: no value
    Unknown, // 모름: every value
    Dynamic, // 아무거나: checked at run time
    Null, Number, String, Buffer,
    BooleanLiteral, NumberLiteral, StringLiteral,
    Template,     // `${게이숫자}px`: every string of this form
    DynamicTable, // { [아무거나]: 아무거나 }
    Table, Function,
    Instance,     // an object of a 게익체
    Union,

    // From here on, the type stands for another one. TypeStore::expand finds it, if it can be known.
    Parameter,    // the T of a generic
    Alias,        // the name of a 유형; recursive types refer to themselves through it
    KeyOf,        // 키오브 T
    Access,       // T[K]
    Readonly,     // 리드온리 T
    Intersection, // A & B
    Tuple,        // [A, ...B] while B is not known
    Mapped,       // { [K 인 T]: V }
    Conditional,  // T 인 U ? X : Y
    TextCase,     // 어퍼케이스<T>
    Length,       // 렝스<T>
};

struct TypeParameter;

// TypeStore creates every type once. Types with the same structure are the same pointer.
struct Type {
    const TypeKind kind;
    // The type parameters it mentions, except those that it declares itself. Sorted.
    std::vector<const TypeParameter*> freeParameters;

    explicit Type(TypeKind kind) : kind(kind) {}
    virtual ~Type() = default;
};

template <TypeKind K>
struct TypeNode : Type {
    static constexpr TypeKind Kind = K;
    TypeNode() : Type(K) {}
};

struct BooleanLiteralType : TypeNode<TypeKind::BooleanLiteral> {
    bool value = false;
};

struct NumberLiteralType : TypeNode<TypeKind::NumberLiteral> {
    double value = 0;
};

struct StringLiteralType : TypeNode<TypeKind::StringLiteral> {
    std::string value;
};

// texts[0] types[0] texts[1] types[1] ... texts[n]
struct TemplateType : TypeNode<TypeKind::Template> {
    std::vector<std::string> texts;
    std::vector<const Type*> types;
};

struct Field {
    const Type* key; // a string literal, or a number literal in a tuple
    // A missing field and one that holds 보추 are the same. So `나이?: T` is `나이: T | 보추`.
    const Type* type;
    bool isReadonly = false; // 리드온리
};

struct Indexer {
    const Type* key;
    const Type* value; // reading can always give 보추 too
    bool isReadonly = false;
};

// What a table without an indexer may hold besides its fields. With an indexer, there never are other fields.
enum class Extent {
    Open,   // fields that the type does not mention
    Fresh,  // nothing yet: the table was just created, so its type may still change
    Closed, // nothing, ever: a tuple
};

struct TableType : TypeNode<TypeKind::Table> {
    std::vector<Field> fields;
    std::optional<Indexer> indexer;
    Extent extent = Extent::Open;

    const Field* findField(const Type* key) const;
    bool mayHaveOtherFields() const { return !indexer && extent == Extent::Open; }
    bool isNewAndEmpty() const { return !indexer && fields.empty() && extent == Extent::Fresh; }
};

// `표[k] = v` where k has the type K: v goes to one of the places `object[key]`.
struct WrittenPlace {
    const Type* object;
    const Type* key;

    bool operator==(const WrittenPlace&) const = default;
};

// How a T is used as a table key, which rules out 보추. A 모름 is only allowed in a type.
enum class KeyUse { None, InType, AsValue };

struct TypeParameter {
    std::string name;
    const Type* bound = nullptr;
    const Type* fallback = nullptr; // the `= X` in `<T = X>`
    // For a copy with a fresh identity, the original
    const TypeParameter* original = nullptr;
    // Both are found out as the uses are seen.
    mutable KeyUse keyUse = KeyUse::None;
    mutable std::vector<WrittenPlace> writes; // as a key. So it must not stand for several fields of different types.

    const TypeParameter& origin() const { return original ? original->origin() : *this; }
};

// `x 인 T` as a return type: if the function returns 찐, its argument has this type.
struct TypePredicate {
    size_t parameter;
    std::string name; // of that parameter, only for messages
    const Type* type;
    bool isExact = false;    // 구라 also tells that the argument does not have the type
    bool isInferred = false; // nobody wrote it down
};

struct Signature {
    std::vector<const TypeParameter*> typeParameters;
    std::vector<const Type*> parameters;
    const Type* rest = nullptr; // `...T[]`: any number of further arguments. Or a P that stands for some parameters.
    const Type* result = nullptr;
    std::optional<TypePredicate> predicate;
};

struct FunctionType : TypeNode<TypeKind::Function>, Signature {};

// Objects are told apart by the name of their 게익체, and not by what is in them.
struct InstanceType : TypeNode<TypeKind::Instance> {
    const ClassInfo* info = nullptr;
    std::vector<const Type*> arguments;
    bool isReadonly = false; // 리드온리 고양이
};

struct UnionType : TypeNode<TypeKind::Union> {
    std::vector<const Type*> members;
};

struct ParameterType : TypeNode<TypeKind::Parameter> {
    const TypeParameter* parameter = nullptr;
};

struct TypeAlias {
    std::string name;
    std::vector<const TypeParameter*> parameters;
    const Type* body = nullptr; // empty while it is being resolved
    // The last parameters are not visible in the source. A type inside a generic function also depends on the outer T.
    size_t hiddenParameterCount = 0;
    // For the `나` of methods, expansions must not be cached while the body still changes.
    bool isUnderConstruction = false;
};

struct AliasType : TypeNode<TypeKind::Alias> {
    TypeAlias* alias = nullptr;
    std::vector<const Type*> arguments;
};

// ─── Operators ─────────────────────────────────────────────

struct KeyOfType : TypeNode<TypeKind::KeyOf> {
    const Type* object = nullptr;
};

struct AccessType : TypeNode<TypeKind::Access> {
    const Type* object = nullptr;
    const Type* key = nullptr;
    // Reading a list can always give 보추 too. In `{ [K 인 키오브 T]: T[K] }`, T[K] only means what the list holds.
    bool isHeld = false;
};

struct ReadonlyType : TypeNode<TypeKind::Readonly> {
    const Type* type = nullptr;
};

struct IntersectionType : TypeNode<TypeKind::Intersection> {
    std::vector<const Type*> members;
};

struct TupleElement {
    const Type* type;
    bool isSpread = false;

    bool operator==(const TupleElement&) const = default;
};

struct TupleType : TypeNode<TypeKind::Tuple> {
    std::vector<TupleElement> elements;
};

enum class Modifier { Keep, Add, Remove };

struct Mapping {
    const TypeParameter* key = nullptr; // the K
    const Type* keys = nullptr;         // what K goes through
    const Type* name = nullptr;         // `=> N`, the new name of the field; empty if it stays
    const Type* value = nullptr;
    Modifier optional = Modifier::Keep;
    Modifier readonly = Modifier::Keep;

    // For `{ [K 인 키오브 T]: ... }` the T, whose modifiers are kept.
    const Type* source = nullptr;
    // If that is a plain T, a union is mapped member by member. In the parts above, this parameter stands for the member.
    const TypeParameter* member = nullptr;
};

struct MappedType : TypeNode<TypeKind::Mapped>, Mapping {};

struct Condition {
    const Type* subject = nullptr;
    const Type* pattern = nullptr;
    std::vector<const TypeParameter*> inferred; // every `인퍼 U` in the pattern
    const Type* whenTrue = nullptr;
    const Type* whenFalse = nullptr;
    // If the subject is a plain T, each member of a union is decided on its own. In the parts above, this parameter
    // stands for the member.
    const TypeParameter* member = nullptr;
};

struct ConditionalType : TypeNode<TypeKind::Conditional>, Condition {};

enum class TextCase { Upper, Lower, UpperFirst, LowerFirst };

struct TextCaseType : TypeNode<TypeKind::TextCase> {
    TextCase textCase{};
    const Type* text = nullptr;
};

struct LengthType : TypeNode<TypeKind::Length> {
    const Type* type = nullptr;
};

template <typename T>
const T* typeAs(const Type* type) {
    return type->kind == T::Kind ? static_cast<const T*>(type) : nullptr;
}

using Substitution = std::map<const TypeParameter*, const Type*>;

class TypeOperators;

class TypeStore {
public:
    TypeStore();
    ~TypeStore();

    const Type* error() const { return error_; }
    const Type* never() const { return never_; }
    const Type* unknown() const { return unknown_; }
    const Type* dynamic() const { return dynamic_; }
    const Type* null() const { return null_; }
    const Type* boolean() const { return boolean_; }
    const Type* number() const { return number_; }
    const Type* string() const { return string_; }
    const Type* buffer() const { return buffer_; }
    const Type* dynamicTable() const { return dynamicTable_; }
    const Type* anyTable() const { return anyTable_; }       // {}
    const Type* unknownTable() const { return unknownTable_; } // 리드온리 { [모름]: 모름 }, a table of which nothing is known
    const Type* anyFunction() const { return anyFunction_; } // (...절대) => 모름
    const InstanceType* anyObject() const { return anyObject_; } // an object of any 게익체

    const Type* booleanLiteral(bool value);
    const Type* numberLiteral(double value);
    const Type* stringLiteral(const std::string& value);
    const Type* table(std::vector<Field> fields, std::optional<Indexer> indexer, Extent extent = Extent::Open);
    const Type* list(const Type* element, bool isReadonly = false);
    const Type* function(Signature signature);
    const InstanceType* instance(const ClassInfo* info, std::vector<const Type*> arguments, bool isReadonly = false);
    const InstanceType* ownType(const ClassInfo& info); // what `나` is inside of it, like 상자<T>
    const Type* unionOf(const std::vector<const Type*>& members);
    const Type* parameter(const TypeParameter* parameter);
    const Type* alias(TypeAlias* alias, std::vector<const Type*> arguments);

    // Operators. They return the result if the operands are visible already, and otherwise a type that waits for it.
    const Type* templateOf(std::vector<std::string> texts, std::vector<const Type*> types);
    const Type* keyOf(const Type* object);
    const Type* access(const Type* object, const Type* key, bool isHeld = false);
    const Type* readonly(const Type* type);
    const Type* writable(const Type* type); // the opposite, but it does not wait for a T
    // For a function in a place that can change: another function may come there, which does not tell the same.
    const Type* withoutInferredPredicates(const Type* type);
    const Type* intersection(std::vector<const Type*> members);
    const Type* tuple(std::vector<TupleElement> elements);
    const Type* mapped(Mapping mapping);
    const Type* conditional(Condition condition);
    const Type* textCase(TextCase textCase, const Type* text);
    const Type* length(const Type* type);
    // Creates a template that is already as simple as possible.
    const Type* keep(TemplateType simplified);

    TypeParameter* newParameter(std::string name);
    TypeAlias* newAlias(std::string name);
    // Renames the type parameters, so that the T of a recursive call is not confused with the T of the caller.
    Signature withFreshParameters(const Signature& signature);
    // The same with type parameters that have nothing to do with the old ones
    Signature withOwnParameters(const Signature& signature);
    // A branch of a condition as it looks for one unknown member of the subject
    const Type* openBranch(const ConditionalType& condition, const Type* branch);
    const Type* substitute(const Type* type, const Substitution& substitution);

    // Finds what a type stands for until the outline is visible. The inside stays as it is.
    // What depends on an unknown T cannot be found. The result is opaque then.
    const Type* expand(const Type* type);
    static bool isOpaque(const Type* expanded) { return expanded->kind >= TypeKind::Parameter; }
    // Computes operators, but keeps the names of tables, functions and unions, which are nicer to read.
    const Type* evaluate(const Type* type);
    // The members of a union, or else the type itself. All of them are expanded.
    std::vector<const Type*> membersOf(const Type* type);
    // Something that an opaque type always fits, like the bound of a T. Empty if nothing is known.
    const Type* boundOf(const Type* opaque);
    // The bound of the bound, and so on, until it is not opaque anymore. 모름 if nothing is known.
    const Type* constraintOf(const Type* type);
    // Like membersOf, but opaque types become the members of their constraint: the shapes the value can really have.
    std::vector<const Type*> shapesOf(const Type* type);
    // Also finds the outline of `{ [아무거나]: 아무거나 }`, which has a type of its own. Empty if it is no table.
    const TableType* asTable(const Type* expanded) const;
    // The object as one of its parents sees it. Empty if its 게익체 does not extend that one.
    const InstanceType* asAncestor(const InstanceType& object, const ClassInfo& ancestor);
    // The type of a member that the owner declares, for this object
    const Type* memberType(const InstanceType& object, const ClassInfo& owner, const Type* declared);
    // The fields that everyone can use, as a table. Empty if one of them is not known yet.
    const TableType* outlineOf(const InstanceType& object);
    // Whether they look the same when expanded. Error is different from every other type.
    bool isSameShape(const Type* left, const Type* right);

    // Why a type could not be computed. The type counts as opaque then.
    struct Problem {
        const Type* type;
        bool isCircular; // it is needed to compute itself; otherwise it is too large
    };
    std::optional<Problem> takeProblem() { return std::exchange(problem_, std::nullopt); }
    void setProblem(std::optional<Problem> problem) { problem_ = problem; }
    void forgetProblems(); // after a type that caused some got another body
    void reportTooLarge(const Type* type);

    // Keeps some members of a union. An opaque member counts as one.
    const Type* filter(const Type* type, const std::function<bool(const Type*)>& keep);
    // Also looks at what a T can be. If only some of it remains, the result is `T & ...`.
    const Type* narrow(const Type* type, const std::function<bool(const Type*)>& keep);
    // Replaces the members of a union. A part of it where nothing changes keeps its name.
    const Type* mapMembers(const Type* type, const std::function<const Type*(const Type*)>& replace);
    const Type* withNull(const Type* type) { return unionOf({type, null_}); }
    const Type* withoutNull(const Type* type);
    // Also removes a 보추 that a T may stand for: 논널러블<T>
    const Type* nonNull(const Type* type);
    bool admitsNull(const Type* type);
    // "원" → 게이문자열
    const Type* widenLiterals(const Type* type);
    // The type of a table that is not known to be new anymore
    const Type* withoutFreshness(const Type* type);

    std::string toString(const Type* type);
    std::string quoted(const Type* type) { return "`" + toString(type) + "`"; }

    const std::vector<std::pair<std::string, const Type*>>& namedTypes() const { return named_; }

private:
    friend class TypeOperators;

    // Returns the one type with these parts.
    template <typename T>
    const T* intern(T type);

    const Type* expandOnce(const Type* type);
    const Type* expandAlias(const AliasType& reference);
    const Type* precompute(const Type* argument);

    struct Rebinding {
        std::vector<const TypeParameter*> parameters;
        Substitution substitution;
    };
    Signature renamed(Signature signature, const Rebinding& names);
    Rebinding rebind(const std::vector<const TypeParameter*>& parameters, Substitution substitution);
    Rebinding copyOf(const std::vector<const TypeParameter*>& parameters, const std::vector<const Type*>& bounds, int round,
                     const Substitution& substitution);

    std::unordered_map<std::string, std::unique_ptr<Type>> types_;
    std::vector<std::pair<std::string, const Type*>> named_;
    std::unique_ptr<TypeOperators> operators_;

    std::unordered_map<const Type*, const Type*> expanded_;
    std::unordered_map<const Type*, const Type*> evaluatedUnions_;
    std::unordered_set<const Type*> expanding_;
    std::unordered_map<const Type*, Problem> failed_;
    int expansionDepth_ = 0;
    int stepCount_ = 0; // since the outermost expansion began
    // How often something could not be expanded for now. If this grows, the result must not be kept.
    size_t unfinishedCount_ = 0;
    std::optional<Problem> problem_;

    const TypeParameter* nonNullMember_; // the T of 논널러블<T>
    std::deque<TypeParameter> parameters_;
    std::deque<TypeAlias> aliases_;
    // The copies for the same bounds are shared, so that equal types remain equal pointers.
    struct CopyKey {
        std::vector<const TypeParameter*> parameters;
        std::vector<const Type*> bounds;
        int round;

        auto operator<=>(const CopyKey&) const = default;
    };
    std::map<CopyKey, std::vector<const TypeParameter*>> copies_;
    std::unordered_map<const Type*, const TypeParameter*> openMembers_;

    const Type *error_, *never_, *unknown_, *dynamic_, *null_, *boolean_, *number_, *string_, *buffer_;
    const Type *dynamicTable_, *anyTable_, *unknownTable_, *anyFunction_;
    ClassInfo objectClass_; // what every 게익체 extends in the end
    const InstanceType* anyObject_;
    const TableType* dynamicOutline_;
};

// Whether the type has a single value (보추, 찐, 3, "원")
bool isUnit(const Type* type);

// A field name as it is written: 이름, "두 낱말", or 0 in a tuple
std::string nameOfKey(const Type* key);

}
