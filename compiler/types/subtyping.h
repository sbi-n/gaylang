#pragma once

#include "compiler/types/type.h"

#include <map>
#include <set>
#include <string>

namespace gay {

enum class Relation {
    Assignable, // a value of the first type can be used as the second
    Matching,   // the first type fits the pattern in `T in pattern ? X : Y`. No value changes its type here, so this only
                // compares what the types say: fields can be more precise, and other fields do not matter.
};

class Subtyping {
public:
    explicit Subtyping(TypeStore& store, Relation relation = Relation::Assignable) : store_(store), relation_(relation) {}

    bool isSubtype(const Type* from, const Type* to);
    bool isEqual(const Type* left, const Type* right) { return isSubtype(left, right) && isSubtype(right, left); }
    bool isMatching() const { return relation_ == Relation::Matching; }

    // Whether a value can belong to both types. False only if that is certain.
    bool overlaps(const Type* left, const Type* right);

    // Every place of the table that a key of this type may stand for
    std::vector<Field> placesOf(const Type* object, const Type* key);

    // The values that fit both types. 절대 if there are none.
    const Type* intersect(const Type* left, const Type* right);

    // Whether passing it as `아무거나` cannot make its type a lie later.
    // A table with a fixed shape cannot, since a wrong value could be written through the other name.
    bool isDynamicSafe(const Type* type);
    // Whether the value alone shows at run time that it has this type
    bool isRuntimeCheckable(const Type* type);

    // The type of a method for someone who calls it with `:`, so without its first parameter
    const Type* withoutSelf(const Type* method);

    // The type of a new value once it has a name. In `큰가 && [] || [1]`, the empty list is a 게이숫자[] too.
    const Type* settle(const Type* type);

    // Why it does not fit. Empty if there is nothing to add.
    std::string explain(const Type* from, const Type* to);
    // Whether a T that is used as a table key may stand for this type
    bool fitsKeyUse(const TypeParameter& parameter, const Type* type);

private:
    bool isSubtypeOf(const Type* from, const Type* to);
    bool haveEqualArguments(const Type* left, const Type* right);
    bool isGenericSubtype(const AliasType& from, const Type* to);
    bool isTableSubtype(const TableType& from, const TableType& to);
    bool hasField(const TableType& from, const Field& wanted);
    bool fitsIndexer(const TableType& from, const TableType& to);
    bool fitsExtent(const TableType& from, const TableType& to);
    bool isFunctionSubtype(const FunctionType& from, const FunctionType& to);
    bool isInstanceSubtype(const InstanceType& from, const InstanceType& to);
    bool haveFittingMembers(const InstanceType& from, const InstanceType& to);
    bool acceptsArguments(const FunctionType& from, const FunctionType& to);
    bool fitsPredicate(const FunctionType& from, const FunctionType& to);
    bool areUsesKnown(const TypeParameter& from, const TypeParameter& to);
    bool isInstantiationSubtype(const FunctionType& from, const FunctionType& to);
    bool isOpaqueSubtype(const Type* from, const Type* to);
    bool isOperatorSubtype(const Type* from, const Type* to);
    bool everyBranchFits(const ConditionalType& from, const Type* to);
    bool isConditionalSubtype(const ConditionalType& from, const ConditionalType& to);
    bool fitsList(const TupleType& from, const Type* to);
    bool isMemberDynamicSafe(const Type* member);
    std::string explainInstance(const Type* source, const InstanceType& target);

    TypeStore& store_;
    Relation relation_;

    // For recursive types: a pair that is already being compared is assumed to fit (coinduction). Undone on failure.
    using Pair = std::pair<const Type*, const Type*>;
    std::set<Pair> assumed_;
    std::vector<Pair> trail_;
    std::set<Pair> rejected_; // an assumption can only make more types fit, so a failure is always final
    int depth_ = 0;
    std::set<const TypeAlias*> openAliases_; // recursive types whose arguments are being looked at
    std::map<const ClassInfo*, int> openClasses_; // whose members are being compared
    std::set<const Type*> visitedForDynamic_; // stops recursion like `유형 F = () => F`
};

}
