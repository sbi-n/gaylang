#include "compiler/types/type.h"

#include "compiler/types/type_operators.h"

#include <algorithm>
#include <set>

// Finds what names and operators stand for. A type language with recursion can compute anything, so a computation may
// also never end. The limits here stop it, and the type stays opaque, which is always safe.
namespace gay {

namespace {

constexpr int MaxDepth = 150;        // types that are needed to compute another one
constexpr int MaxChainLength = 4000; // types that only stand for the next one, like the calls of a loop
constexpr int MaxSteps = 100'000;
constexpr size_t MaxBounds = 100;
constexpr size_t MaxComparisons = 5000;

bool needsExpansion(const Type* type) {
    if (const auto* function = typeAs<FunctionType>(type)) return function->rest && needsExpansion(function->rest);
    return type->kind > TypeKind::Parameter || type->kind == TypeKind::Union || type->kind == TypeKind::Template;
}

}

const Type* TypeStore::expand(const Type* type) {
    if (!needsExpansion(type)) return type;
    if (const auto known = expanded_.find(type); known != expanded_.end()) return known->second;
    if (const auto failed = failed_.find(type); failed != failed_.end()) {
        problem_ = failed->second;
        unfinishedCount_++;
        return type;
    }

    const bool isOutermost = expansionDepth_ == 0;
    const std::optional<Problem> earlier = isOutermost ? std::exchange(problem_, std::nullopt) : std::nullopt;
    if (isOutermost) stepCount_ = 0;
    expansionDepth_++;
    const size_t unfinishedBefore = unfinishedCount_;
    const auto fail = [&](Problem problem) {
        problem_ = problem;
        unfinishedCount_++;
    };

    std::vector<const Type*> chain;
    const Type* current = type;
    while (needsExpansion(current)) {
        if (const auto known = expanded_.find(current); known != expanded_.end()) {
            current = known->second;
            break;
        }
        if (!expanding_.insert(current).second) {
            fail({current, true});
            break;
        }
        chain.push_back(current);
        const bool isEndless = chain.size() > MaxChainLength;
        if (isEndless || ++stepCount_ > MaxSteps || expansionDepth_ > MaxDepth) {
            fail({type, false});
            if (isEndless) failed_.emplace(type, *problem_);
            current = type; // otherwise the next attempt would go on from here
            break;
        }
        const Type* next = expandOnce(current);
        if (next == current) {
            // Only an operator can wait. A name that stands for itself means nothing.
            if (current->kind == TypeKind::Alias && unfinishedCount_ == unfinishedBefore) fail({current, true});
            break;
        }
        current = next;
    }
    for (const Type* item : chain) expanding_.erase(item);
    expansionDepth_--;

    if (unfinishedCount_ == unfinishedBefore) {
        for (const Type* item : chain) expanded_[item] = current;
    }
    if (isOutermost) {
        if (problem_) {
            failed_.emplace(type, *problem_);
        } else {
            problem_ = earlier;
        }
    }
    return current;
}

void TypeStore::reportTooLarge(const Type* type) {
    problem_ = Problem{type, false};
    unfinishedCount_++;
}

void TypeStore::forgetProblems() {
    failed_.clear();
    problem_ = std::nullopt;
}

const Type* TypeStore::expandOnce(const Type* type) {
    switch (type->kind) {
        case TypeKind::Union: {
            std::vector<const Type*> members;
            for (const Type* member : typeAs<UnionType>(type)->members) members.push_back(expand(member));
            return unionOf(members);
        }
        case TypeKind::Function: {
            Signature signature = *typeAs<FunctionType>(type);
            signature.rest = expand(signature.rest);
            return function(std::move(signature));
        }
        case TypeKind::Alias: return expandAlias(*typeAs<AliasType>(type));
        default: return operators_->evaluate(type);
    }
}

const Type* TypeStore::expandAlias(const AliasType& reference) {
    const TypeAlias& alias = *reference.alias;
    if (!alias.body || alias.isUnderConstruction) unfinishedCount_++;
    if (!alias.body) return &reference;

    std::vector<const Type*> arguments;
    for (const Type* argument : reference.arguments) arguments.push_back(precompute(argument));
    if (arguments != reference.arguments) return this->alias(reference.alias, std::move(arguments));

    Substitution substitution;
    for (size_t i = 0; i < alias.parameters.size(); i++) substitution[alias.parameters[i]] = arguments[i];
    return substitute(alias.body, substitution);
}

// Without this, the arguments of a recursive type would nest deeper with every step.
const Type* TypeStore::precompute(const Type* argument) {
    if (const auto* reference = typeAs<AliasType>(argument)) {
        const Type* body = reference->alias->body;
        const bool isTable = !body || body->kind == TypeKind::Table || body->kind == TypeKind::Function;
        if (isTable || expanding_.contains(argument)) return argument;
    }
    // It is not needed yet, so it does not matter if this is not possible.
    const size_t unfinishedBefore = unfinishedCount_;
    const std::optional<Problem> problemBefore = problem_;
    const Type* result = evaluate(argument);
    if (unfinishedCount_ == unfinishedBefore) return result;
    unfinishedCount_ = unfinishedBefore;
    problem_ = problemBefore;
    return argument;
}

const Type* TypeStore::evaluate(const Type* type) {
    if (const auto* unionType = typeAs<UnionType>(type)) {
        if (const auto known = evaluatedUnions_.find(type); known != evaluatedUnions_.end()) return known->second;
        const size_t unfinishedBefore = unfinishedCount_;
        std::vector<const Type*> members;
        for (const Type* member : unionType->members) members.push_back(evaluate(member));
        const Type* result = unionOf(members);
        if (unfinishedCount_ == unfinishedBefore) evaluatedUnions_[type] = result;
        return result;
    }
    const Type* expanded = expand(type);
    const auto* access = typeAs<AccessType>(type);
    if (access && access->object->kind == TypeKind::Alias && expanded->kind == TypeKind::Access) return type; // 사람[K]
    const bool keepsName = type->kind == TypeKind::Alias &&
                           (isOpaque(expanded) || expanded->kind == TypeKind::Table ||
                            expanded->kind == TypeKind::Function || expanded->kind == TypeKind::Union);
    return keepsName ? type : expanded;
}

std::vector<const Type*> TypeStore::membersOf(const Type* type) {
    const Type* expanded = expand(type);
    if (const auto* unionType = typeAs<UnionType>(expanded)) return unionType->members;
    return {expanded};
}

// ─── Bounds ────────────────────────────────────────────────

const Type* TypeStore::boundOf(const Type* opaque) {
    return operators_->boundOf(opaque);
}

const Type* TypeStore::constraintOf(const Type* type) {
    const Type* current = expand(type);
    for (size_t i = 0; isOpaque(current); i++) {
        const Type* bound = i < MaxBounds ? boundOf(current) : nullptr;
        if (!bound) return unknown_;
        current = expand(bound);
    }
    return current;
}

std::vector<const Type*> TypeStore::shapesOf(const Type* type) {
    std::vector<const Type*> shapes;
    std::set<const Type*> visited;
    const std::function<void(const Type*)> add = [&](const Type* item) {
        for (const Type* member : membersOf(item)) {
            const Type* shape = member;
            if (isOpaque(member)) {
                if (!visited.insert(member).second) continue;
                const Type* bound = visited.size() < MaxBounds ? boundOf(member) : nullptr;
                if (bound) {
                    add(bound);
                    continue;
                }
                shape = unknown_;
            }
            if (!std::ranges::contains(shapes, shape)) shapes.push_back(shape);
        }
    };
    add(type);
    return shapes;
}

// ─── Comparison ───────────────────────────────────────────

bool TypeStore::isSameShape(const Type* left, const Type* right) {
    std::set<std::pair<const Type*, const Type*>> visited; // for recursive types: counts as the same
    std::function<bool(const Type*, const Type*)> isSame;
    const auto areSame = [&](const std::vector<const Type*>& lefts, const std::vector<const Type*>& rights) {
        return std::ranges::equal(lefts, rights, isSame);
    };
    isSame = [&](const Type* a, const Type* b) {
        if (!a || !b) return a == b;
        a = expand(a);
        b = expand(b);
        if (a == b || !visited.insert({a, b}).second) return true;
        if (a->kind != b->kind || visited.size() > MaxComparisons) return false;
        if (const auto* first = typeAs<UnionType>(a)) return areSame(first->members, typeAs<UnionType>(b)->members);
        if (const auto* first = typeAs<FunctionType>(a)) {
            const auto* second = typeAs<FunctionType>(b);
            const bool haveSamePredicate = first->predicate.has_value() == second->predicate.has_value() &&
                                           (!first->predicate || isSame(first->predicate->type, second->predicate->type));
            return first->typeParameters == second->typeParameters && areSame(first->parameters, second->parameters) &&
                   isSame(first->rest, second->rest) && isSame(first->result, second->result) && haveSamePredicate;
        }
        if (const auto* first = typeAs<InstanceType>(a)) {
            const auto* second = typeAs<InstanceType>(b);
            return first->info == second->info && first->isReadonly == second->isReadonly &&
                   areSame(first->arguments, second->arguments);
        }
        const auto* first = typeAs<TableType>(a);
        const auto* second = typeAs<TableType>(b);
        if (!first || first->extent != second->extent || first->indexer.has_value() != second->indexer.has_value()) {
            return false;
        }
        if (first->indexer && !(first->indexer->isReadonly == second->indexer->isReadonly &&
                                isSame(first->indexer->key, second->indexer->key) &&
                                isSame(first->indexer->value, second->indexer->value))) {
            return false;
        }
        return std::ranges::equal(first->fields, second->fields, [&](const Field& x, const Field& y) {
            return x.key == y.key && x.isReadonly == y.isReadonly && isSame(x.type, y.type);
        });
    };
    return isSame(left, right);
}

}
