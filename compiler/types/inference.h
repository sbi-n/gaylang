#pragma once

#include "compiler/types/subtyping.h"
#include "compiler/types/type.h"

#include <optional>

namespace gay {

enum class Variance {
    Covariant,     // a value of this type comes in: T must be at least this
    Contravariant, // it is used as this type: T must be at most this
    Invariant,     // a field that is read and written: T must be exactly this
};

// Finds the types for T from the arguments when a generic function is called, and the types for `인퍼 T` in a condition.
class Inference {
public:
    Inference(TypeStore& store, Subtyping& subtyping, const std::vector<const TypeParameter*>& parameters);

    // Finds the T of target in the same place of source. If isFresh, literals like "원" can widen to 게이문자열.
    void infer(const Type* target, const Type* source, Variance variance, bool isFresh = false);
    // For an argument. The type of a table is still open if the argument creates it, but not if it is a variable.
    void inferFromArgument(const Type* target, const Type* source, bool isFreshLiteral, bool isNewTable);
    // The type that the result is used as. It only counts if it agrees with the arguments.
    void inferFromExpected(const Type* result, const Type* expected);

    // For a function that returns T itself, "원" stays "원".
    void keepLiteralsIn(const Type* result);
    // But not if a function like `(x: T) => T` gets it, which may return any other text.
    void widenLiteralsIn(const Type* callback);
    // Whether T is a literal only because of that. Then a variable that can change should still get a 게이문자열.
    bool isFresh(const TypeParameter* parameter);

    // Whether this contains a T that was only seen as a literal so far. It may become a wider type.
    bool hasOnlyLiterals(const Type* type) const;

    bool mentions(const Type* type) const;
    const Type* solve(const TypeParameter* parameter);

    // Uses the defaults for what could not be determined. Returns nullopt if there is none, and unsolved() is that T.
    std::optional<Substitution> solve();
    const TypeParameter* unsolved() const { return unsolved_; }

    // For a condition. Returns nullopt if the pattern cannot fit.
    std::optional<Substitution> solvePattern();

private:
    struct Lower {
        const Type* type;
        bool isFresh = false;
        bool isReadonly = false; // it was seen as `리드온리 T`
        bool isElement = false;  // it was seen as `T[]`, which is the same as `(T | 보추)[]`
    };
    struct Candidates {
        std::vector<const Type*> exact;
        std::vector<Lower> lower;
        std::vector<const Type*> upper;
        const Type* expected = nullptr;
        bool isExpectedExactly = false;    // whether it must match exactly, like the T in T[]
        bool isExpectedAsElement = false; // whether T may also include 보추
    };

    void add(Candidates& candidates, Lower found, Variance variance);
    bool isUnknown(const Type* type) const;
    void inferUnion(const UnionType& target, const Type* source, Variance variance, bool isFresh);
    void inferOperator(const Type* target, const Type* source, Variance variance, bool isFresh);
    void inferTable(const TableType& target, const TableType& source, Variance variance);
    void inferFunction(const FunctionType& target, const FunctionType& source, Variance variance);
    void inferInstance(const InstanceType& target, const InstanceType& source, Variance variance);
    void inferTuple(const TupleType& target, const Type* source, Variance variance);
    void inferMapped(const MappedType& target, const TableType& source, Variance variance);
    const Type* undoMapping(const MappedType& target, const Type* key, const Type* value, bool isIndexer);
    void inferTemplate(const TemplateType& target, const Type* source, Variance variance);

    const Type* simplify(const std::vector<const Type*>& candidates);
    std::vector<const Type*> expectedTypes(const TypeParameter& parameter, const Candidates& found);
    const Type* solveLower(const TypeParameter& parameter, const Candidates& found);
    const Type* knownBound(const TypeParameter& parameter);
    bool hasPrimitiveBound(const TypeParameter& parameter);

    TypeStore& store_;
    Subtyping& subtyping_;
    std::vector<const TypeParameter*> parameters_;
    std::map<const TypeParameter*, Candidates> candidates_;
    std::set<std::pair<const Type*, const Type*>> visited_;
    std::set<const TypeParameter*> solving_;
    std::set<const TypeParameter*> keptLiterals_;
    bool isFromExpected_ = false;
    bool isNewTable_ = true;
    bool isImpossible_ = false; // the pattern has parts that the source certainly does not have
    const TypeParameter* unsolved_ = nullptr;
};

}
