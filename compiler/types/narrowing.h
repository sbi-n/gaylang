#pragma once

#include "compiler/semantic/symbol.h"
#include "compiler/syntax/ast.h"
#include "compiler/types/subtyping.h"
#include "compiler/types/type.h"

#include <compare>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <vector>

namespace gay {

// A place that can be narrowed: a variable, or a path from a variable like `손님.나이` or `목록[i]`
struct PathStep {
    enum class Kind { Field, Number, Variable };
    Kind kind;
    std::string text;                 // Field, Number
    const Symbol* variable = nullptr; // Variable

    auto operator<=>(const PathStep&) const = default;
};

struct Reference {
    const Symbol* root;
    std::vector<PathStep> steps;

    auto operator<=>(const Reference&) const = default;
};

std::optional<Reference> referenceOf(const Expr& expression);

// What is known at a point of the program: whether it can be reached, and how far the types are narrowed
class FlowState {
public:
    bool isReachable = true;

    const Type* find(const Reference& reference) const;
    void set(const Reference& reference, const Type* type) { narrowed_[reference] = type; }

    // A variable got a new value.
    void forgetSymbol(const Symbol* symbol);
    // An unknown function was called. Table fields and variables that closures change are unknown now.
    void forgetAfterCall();
    void forgetPaths();
    // A table field was written. Another name may refer to the same table.
    void forgetWrites(const Type* keyType, TypeStore& store);

    // Where two branches meet. Only what both know remains.
    static FlowState join(const FlowState& left, const FlowState& right, TypeStore& store);

    // What `나` still needs inside of a constructor before it is complete: values for its own fields, and then the constructor
    // of the parent
    std::set<const ClassField*> missingFields;
    bool isParentMissing = false;
    bool isSelfComplete() const { return missingFields.empty() && !isParentMissing; }

    // What also holds inside a closure: the variables that never change again
    FlowState forClosure() const;
    // Adds what is known from another place about such variables.
    void add(const FlowState& known, TypeStore& store, Subtyping& subtyping);

    auto operator<=>(const FlowState&) const = default;

private:
    std::map<Reference, const Type*> narrowed_;
};

// How a type shrinks if a condition is true or false
class Narrowing {
public:
    Narrowing(TypeStore& store, Subtyping& subtyping) : store_(store), subtyping_(subtyping) {}

    const Type* toTruthy(const Type* type);
    const Type* toFalsy(const Type* type);
    const Type* toEqual(const Type* type, const Type* other);
    const Type* toNotEqual(const Type* type, const Type* other);
    // type(value) == "게이숫자"
    const Type* toTypeName(const Type* type, const std::string& name, bool isEqual);
    // The value has the wanted type too.
    const Type* toSubtype(const Type* type, const Type* wanted);
    // The value does not have that type.
    const Type* toOther(const Type* type, const Type* excluded);
    // value in 고양이. The type arguments of the object are not known: opened has a T of its own in their place.
    const Type* toInstance(const Type* type, const InstanceType& opened);
    const Type* toOtherInstance(const Type* type, const ClassInfo& excluded);
    // The part of the declared type that the assigned value belongs to
    const Type* toAssigned(const Type* declared, const Type* assigned);

private:
    const Type* asInstance(const InstanceType& known, const InstanceType& opened);

    TypeStore& store_;
    Subtyping& subtyping_;
};

// The names that type() returns, which are also the names of the types
extern const std::vector<std::string> RuntimeTypeNames;

}
