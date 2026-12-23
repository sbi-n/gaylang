#include "compiler/types/narrowing.h"

#include "compiler/types/inference.h"
#include "support/numeric.h"

#include <algorithm>

namespace gay {

const std::vector<std::string> RuntimeTypeNames = {
    "보추", "게이숫자", "게이부울", "게이문자열", "게이버퍼", "게이블", "게이함수", "게익체",
};

std::optional<Reference> referenceOf(const Expr& expression) {
    if (const auto* name = tryAs<NameExpr>(&expression)) {
        if (!name->symbol) return std::nullopt;
        return Reference{name->symbol, {}};
    }
    if (const auto* member = tryAs<MemberExpr>(&expression)) {
        auto reference = referenceOf(*member->object);
        if (reference) reference->steps.push_back({PathStep::Kind::Field, member->name});
        return reference;
    }
    if (const auto* index = tryAs<IndexExpr>(&expression)) {
        auto reference = referenceOf(*index->object);
        if (!reference) return std::nullopt;
        if (const auto* text = tryAs<StringExpr>(index->key.get())) {
            reference->steps.push_back({PathStep::Kind::Field, text->value});
        } else if (const auto* number = tryAs<NumberExpr>(index->key.get())) {
            reference->steps.push_back({PathStep::Kind::Number, numeric::format(number->value)});
        } else if (const auto* key = tryAs<NameExpr>(index->key.get()); key && key->symbol) {
            reference->steps.push_back({PathStep::Kind::Variable, "", key->symbol});
        } else {
            return std::nullopt;
        }
        return reference;
    }
    return std::nullopt;
}

// ─── Flow ──────────────────────────────────────────────────

const Type* FlowState::find(const Reference& reference) const {
    const auto found = narrowed_.find(reference);
    return found == narrowed_.end() ? nullptr : found->second;
}

void FlowState::forgetSymbol(const Symbol* symbol) {
    std::erase_if(narrowed_, [&](const auto& entry) {
        return entry.first.root == symbol || std::ranges::contains(entry.first.steps, symbol, &PathStep::variable);
    });
}

void FlowState::forgetPaths() {
    std::erase_if(narrowed_, [](const auto& entry) { return !entry.first.steps.empty(); });
}

void FlowState::forgetAfterCall() {
    forgetPaths();
    std::erase_if(narrowed_, [](const auto& entry) { return entry.first.root->isAssignedInClosure; });
}

void FlowState::forgetWrites(const Type* keyType, TypeStore& store) {
    const auto mayBe = [&](const Type* type, auto predicate) {
        return !type || std::ranges::any_of(store.membersOf(type), [&](const Type* member) {
            return member->kind == TypeKind::Unknown || member->kind == TypeKind::Dynamic ||
                   TypeStore::isOpaque(member) || member->kind == TypeKind::Error || predicate(member);
        });
    };
    const auto isNumber = [](const Type* type) {
        return type->kind == TypeKind::Number || type->kind == TypeKind::NumberLiteral;
    };
    const auto isOther = [&](const Type* type) { return !isNumber(type); };

    // What the key can be is found once, because there may be many paths to compare it with.
    const bool mayBeNumber = mayBe(keyType, isNumber);
    const bool mayBeOther = mayBe(keyType, isOther);
    const bool mayBeAnyName = mayBe(keyType, [](const Type* type) { return type->kind == TypeKind::String; });
    std::vector<std::string_view> names;
    if (!mayBeAnyName) {
        for (const Type* member : store.membersOf(keyType)) {
            if (const auto* literal = typeAs<StringLiteralType>(member)) names.push_back(literal->value);
        }
    }

    const auto isStep = [&](const PathStep& step) {
        switch (step.kind) {
            case PathStep::Kind::Field: return mayBeAnyName || std::ranges::contains(names, step.text);
            case PathStep::Kind::Number: return mayBeNumber;
            case PathStep::Kind::Variable:
                return (mayBeNumber && mayBe(step.variable->type, isNumber)) ||
                       (mayBeOther && mayBe(step.variable->type, isOther));
        }
        return true;
    };
    std::erase_if(narrowed_, [&](const auto& entry) { return std::ranges::any_of(entry.first.steps, isStep); });
}

FlowState FlowState::join(const FlowState& left, const FlowState& right, TypeStore& store) {
    // In unreachable code, both sides are unreachable. Their types are still joined, to avoid nonsense errors there.
    if (left.isReachable != right.isReachable) return left.isReachable ? left : right;
    FlowState joined;
    joined.isReachable = left.isReachable;
    joined.missingFields = left.missingFields;
    joined.missingFields.insert(right.missingFields.begin(), right.missingFields.end());
    joined.isParentMissing = left.isParentMissing || right.isParentMissing;
    for (const auto& [reference, type] : left.narrowed_) {
        if (const Type* other = right.find(reference)) joined.set(reference, store.unionOf({type, other}));
    }
    return joined;
}

FlowState FlowState::forClosure() const {
    FlowState state;
    for (const auto& [reference, type] : narrowed_) {
        if (reference.steps.empty() && !reference.root->isReassigned) state.set(reference, type);
    }
    state.missingFields = missingFields;
    state.isParentMissing = isParentMissing;
    return state;
}

void FlowState::add(const FlowState& known, TypeStore& store, Subtyping& subtyping) {
    if (!known.isReachable) isReachable = false;
    for (const auto& [reference, type] : known.narrowed_) {
        const Type* current = find(reference);
        if (!current) current = reference.root->type;
        if (!current) continue;
        // The value has both types.
        const Type* both = store.narrow(current, [&](const Type* member) { return subtyping.overlaps(member, type); });
        if (both == store.never() && current != both) isReachable = false;
        set(reference, subtyping.isSubtype(type, both) ? type : both);
    }
}

// ─── Narrowing ────────────────────────────────────────────

namespace {

bool isFalse(const Type* type) {
    const auto* literal = typeAs<BooleanLiteralType>(type);
    return literal && !literal->value;
}

// A type that can be anything, so nothing can be filtered out
bool isOpen(const Type* type) {
    return type->kind == TypeKind::Unknown || type->kind == TypeKind::Dynamic || type->kind == TypeKind::Error;
}

}

const Type* Narrowing::toTruthy(const Type* type) {
    return store_.nonNull(store_.narrow(type, [](const Type* member) { return !isFalse(member); }));
}

const Type* Narrowing::toFalsy(const Type* type) {
    return store_.narrow(type, [](const Type* member) {
        return isOpen(member) || member->kind == TypeKind::Null || isFalse(member);
    });
}

const Type* Narrowing::toEqual(const Type* type, const Type* other) {
    const Type* unit = store_.expand(other);
    return store_.mapMembers(type, [&](const Type* member) -> const Type* {
        if (!subtyping_.overlaps(member, other)) return store_.never();
        if (!isUnit(unit) || member->kind == TypeKind::Error) return member;
        // A 게이문자열 that equals "원" is "원".
        return TypeStore::isOpaque(member) ? store_.expand(store_.intersection({member, unit})) : unit;
    });
}

const Type* Narrowing::toNotEqual(const Type* type, const Type* other) {
    const Type* unit = store_.expand(other);
    if (unit == store_.null()) return store_.nonNull(type);
    return isUnit(unit) ? store_.narrow(type, [&](const Type* member) { return member != unit; }) : type;
}

const Type* Narrowing::toTypeName(const Type* type, const std::string& name, bool isEqual) {
    const Type* named = name == "보추"       ? store_.null()
                        : name == "게이숫자"   ? store_.number()
                        : name == "게이부울"   ? store_.boolean()
                        : name == "게이문자열" ? store_.string()
                        : name == "게이버퍼"   ? store_.buffer()
                        : name == "게이블"     ? store_.dynamicTable()
                        : name == "게이함수"   ? store_.anyFunction()
                        : name == "게익체"     ? store_.anyObject()
                                               : store_.never(); // no value has such a type
    const auto hasName = [&](const Type* member) { return subtyping_.overlaps(member, named); };
    if (!isEqual) {
        if (named == store_.null()) return store_.nonNull(type);
        return store_.narrow(type, [&](const Type* member) { return isOpen(member) || !hasName(member); });
    }
    // A table could have a fixed shape, so it can only be read.
    const Type* known = named == store_.dynamicTable() ? store_.unknownTable() : named;
    return store_.mapMembers(store_.narrow(type, hasName), [&](const Type* member) -> const Type* {
        switch (member->kind) {
            case TypeKind::Unknown: return known;
            case TypeKind::Dynamic: return named == store_.anyFunction() || named == store_.anyObject() ? member : named;
            default: break;
        }
        const bool isHidden = TypeStore::isOpaque(member) && std::ranges::contains(store_.shapesOf(member), store_.unknown());
        return isHidden ? store_.expand(store_.intersection({member, known})) : member;
    });
}

const Type* Narrowing::toSubtype(const Type* type, const Type* wanted) {
    return store_.mapMembers(type, [&](const Type* member) -> const Type* {
        if (member->kind == TypeKind::Error || subtyping_.isSubtype(member, wanted)) return member;
        if (member->kind == TypeKind::Dynamic || subtyping_.isSubtype(wanted, member)) return wanted;
        return store_.expand(store_.intersection({member, wanted}));
    });
}

const Type* Narrowing::toOther(const Type* type, const Type* excluded) {
    if (excluded == store_.null()) return store_.nonNull(type);
    return store_.narrow(type, [&](const Type* member) { return isOpen(member) || !subtyping_.isSubtype(member, excluded); });
}

const Type* Narrowing::toInstance(const Type* type, const InstanceType& opened) {
    return store_.mapMembers(type, [&](const Type* member) -> const Type* {
        if (member->kind == TypeKind::Error) return member;
        if (isOpen(member)) return &opened;
        if (const auto* known = typeAs<InstanceType>(member)) return asInstance(*known, opened);
        if (!TypeStore::isOpaque(member)) return store_.never();

        // A T is also what its bound becomes.
        const Type* bound = store_.constraintOf(member);
        const Type* narrowed = toInstance(bound, opened);
        if (narrowed == store_.never() || narrowed == bound) return narrowed == bound ? member : narrowed;
        return store_.expand(store_.intersection({member, narrowed}));
    });
}

// If the object is known to be a `목록<게이숫자>`, being a 정렬된목록 makes it a `정렬된목록<게이숫자>`.
const Type* Narrowing::asInstance(const InstanceType& known, const InstanceType& opened) {
    if (known.info->extends(*opened.info)) return &known;
    const InstanceType* seen = store_.asAncestor(opened, *known.info);
    if (!seen) return store_.never();

    // A `리드온리 목록<모름>` can also be a 목록<게이숫자>, so that one tells nothing.
    if (known.isReadonly) return store_.instance(opened.info, opened.arguments, true);
    const std::vector<const TypeParameter*>& unknown = opened.freeParameters;
    Inference inference(store_, subtyping_, unknown);
    for (size_t i = 0; i < seen->arguments.size(); i++) {
        inference.infer(seen->arguments[i], known.arguments[i], Variance::Invariant);
    }
    Substitution found;
    for (const TypeParameter* parameter : unknown) {
        if (const Type* type = inference.solve(parameter)) found[parameter] = type;
    }
    return store_.substitute(&opened, found);
}

const Type* Narrowing::toOtherInstance(const Type* type, const ClassInfo& excluded) {
    return store_.narrow(type, [&](const Type* member) {
        const auto* object = typeAs<InstanceType>(member);
        return !object || !object->info->extends(excluded);
    });
}

const Type* Narrowing::toAssigned(const Type* declared, const Type* assigned) {
    if (store_.membersOf(declared).size() < 2) return declared;
    const auto values = store_.membersOf(assigned);
    const Type* narrowed = store_.filter(declared, [&](const Type* member) {
        return std::ranges::any_of(values, [&](const Type* value) {
            return isOpen(value) || TypeStore::isOpaque(value) || subtyping_.isSubtype(value, member);
        });
    });
    return narrowed == store_.never() ? declared : narrowed;
}

}
