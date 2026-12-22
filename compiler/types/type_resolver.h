#pragma once

#include "compiler/semantic/symbol.h"
#include "compiler/syntax/ast.h"
#include "compiler/types/subtyping.h"
#include "compiler/types/type.h"
#include "source/diagnostic.h"

#include <functional>
#include <optional>
#include <set>
#include <vector>

namespace gay {

// Turns the type expressions of the source into types.
class TypeResolver {
public:
    using ValueTypeLookup = std::function<const Type*(Expr&)>; // for `타입오브 value`

    TypeResolver(TypeStore& store, Subtyping& subtyping, Reporter report, ValueTypeLookup typeOfValue)
        : store_(store), subtyping_(subtyping), report_(report), typeOfValue_(std::move(typeOfValue)) {}

    const Type* resolve(const TypeExpr& node);
    // Sets the result of the function, and its predicate if the return type is `x in T`.
    void resolveReturnType(const TypeExpr& node, Signature& signature);
    std::vector<const TypeParameter*> resolveTypeParameters(const std::vector<TypeParameterNode>& nodes);

    // The type declarations of one block. They can refer to each other, so they are handled together.
    // enclosing holds the T of the generic functions around them, which the types can use.
    // declareClasses resolves the types in the 게익체 declarations.
    void declareTypes(const std::vector<TypeAliasStmt*>& aliases, const std::vector<const TypeParameter*>& enclosing,
                      const std::function<void()>& declareClasses);

    // Uses this type as a table key. If it contains a T, that T cannot be 보추 from now on.
    void markAsKey(const Type* type, KeyUse use);
    // Checks `표[k] = v` where the type of k contains a K.
    void checkWrite(const Type* object, const Type* key, Span span);
    // Checks whether the types can replace the T, and reports it if not.
    void checkTypeArguments(const Substitution& substitution, Span span);
    // Repeats a check until it finds no new uses of a T, since each can matter for a type that was checked before.
    void untilNothingNew(const std::function<void()>& check);
    // Fills in the defaults of the type parameters that got no argument. Returns false if one has none.
    bool addDefaults(const std::vector<const TypeParameter*>& parameters, std::vector<const Type*>& arguments);
    static std::string expectedCount(const std::vector<const TypeParameter*>& parameters);
    // Reports it if a type could not be computed.
    bool reportProblem(Span span);

private:
    const Type* resolveNode(const TypeExpr& node);
    const Type* resolveName(const NameTypeExpr& node);
    // The arguments for these parameters. Empty if there are too many or too few, which is reported.
    std::optional<std::vector<const Type*>> resolveArguments(const NameTypeExpr& node,
                                                             const std::vector<const TypeParameter*>& parameters);
    void checkArgumentsLater(const std::vector<const TypeParameter*>& parameters, const std::vector<const Type*>& arguments,
                             Span span);
    const Type* resolveLiteral(const LiteralTypeExpr& node);
    const Type* resolveTemplate(const TemplateTypeExpr& node);
    const Type* resolveTuple(const TupleTypeExpr& node);
    const Type* resolveTable(const TableTypeExpr& node);
    const Type* resolveArrow(const ArrowTypeExpr& node);
    const Type* resolveIntersection(const IntersectionTypeExpr& node);
    const Type* resolveAccess(const AccessTypeExpr& node);
    const Type* resolveMapped(const MappedTypeExpr& node);
    const Type* resolveConditional(const ConditionalTypeExpr& node);
    // A `인퍼 T` that stands in this place. If it has no bound of its own, it gets this one.
    const Type* resolveInferred(const InferTypeExpr& node, const Type* impliedBound);
    const Type* resolveIn(const TypeExpr& node, const Type* impliedBound);

    // Checks run after every type of a declaration has its body.
    struct DeferredCheck {
        Span span;
        std::function<void()> run;
    };
    void check(Span span, std::function<void()> run) { deferredChecks_.push_back({span, std::move(run)}); }
    void runDeferredChecks();
    void checkIntersection(const std::vector<const Type*>& members, const IntersectionTypeExpr& node);
    void checkAccess(const Type* object, const Type* key, Span span);
    bool hasKey(const Type* object, const Type* key);
    void checkKey(const Type* key, Span span);
    void checkSpread(const Type* type, Span span);
    void checkTemplatePart(const Type* type, Span span);
    void checkBoundCycles(const std::vector<const TypeParameter*>& parameters, Span span);
    void checkTypeArgument(const TypeParameter& parameter, const Type* type, const Substitution& substitution, Span span);

    void resolveAlias(TypeAliasStmt& statement);
    void checkRecursion(const std::vector<TypeAliasStmt*>& statements);

    // In the first branch of `T in U ? X : Y`, T also fits U. Returns the type with that knowledge, only for checks.
    const Type* assume(const Type* type);
    struct Assumption {
        const Type* subject;
        const Type* pattern;
    };
    std::vector<Assumption> assumptions_;

    TypeStore& store_;
    Subtyping& subtyping_;
    Reporter report_;
    ValueTypeLookup typeOfValue_;

    std::map<const TypeAlias*, TypeAliasStmt*> pending_;
    bool isDeclaring_ = false; // some names do not have their type yet, so nothing can be checked
    std::vector<DeferredCheck> deferredChecks_;
    bool hasNewUses_ = false;
    std::set<const TypeParameter*> mappedKeys_; // the K of every `[K in ...]`
};

}
