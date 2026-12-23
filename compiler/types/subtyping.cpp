#include "compiler/types/subtyping.h"

#include "compiler/syntax/ast.h"
#include "compiler/types/inference.h"
#include "compiler/types/template_types.h"

#include <algorithm>

namespace gay {

namespace {

// `유형 F<T> = { 안: F<T[]> }` gives a new type at every step, so comparing two of them could go on forever.
constexpr int MaxDepth = 200;
constexpr size_t MaxVisited = 1000;

}

bool Subtyping::isSubtype(const Type* from, const Type* to) {
    if (from == to || haveEqualArguments(from, to)) return true;
    const auto* reference = typeAs<AliasType>(from);
    from = store_.expand(from);
    to = store_.expand(to);
    if (from == to) return true;
    if (reference && from->kind == TypeKind::Conditional) {
        if (isGenericSubtype(*reference, to)) return true;
        // The arguments may help. But if they change with every step of a recursion, that would go on forever.
        if (openAliases_.contains(reference->alias)) return false;
        openAliases_.insert(reference->alias);
        const bool result = isSubtype(from, to);
        openAliases_.erase(reference->alias);
        return result;
    }
    if (from->kind == TypeKind::Error || to->kind == TypeKind::Error) return true;
    if (from->kind == TypeKind::Never || to->kind == TypeKind::Unknown) return true;
    if (isMatching() && (from->kind == TypeKind::Dynamic || to->kind == TypeKind::Dynamic)) return true;

    const Pair pair{from, to};
    if (assumed_.contains(pair)) return true;
    if (rejected_.contains(pair)) return false;
    if (depth_ >= MaxDepth) {
        store_.reportTooLarge(from);
        return false;
    }
    const size_t mark = trail_.size();
    assumed_.insert(pair);
    trail_.push_back(pair);
    depth_++;
    const bool result = isSubtypeOf(from, to);
    if (!result) {
        while (trail_.size() > mark) {
            assumed_.erase(trail_.back());
            trail_.pop_back();
        }
        rejected_.insert(pair);
    }
    if (--depth_ == 0) {
        assumed_.clear();
        trail_.clear();
        rejected_.clear();
    }
    return result;
}

// Both types are expanded.
bool Subtyping::isSubtypeOf(const Type* from, const Type* to) {
    if (const auto* source = typeAs<UnionType>(from)) {
        return std::ranges::all_of(source->members, [&](const Type* member) { return isSubtype(member, to); });
    }
    if (const auto* target = typeAs<UnionType>(to)) {
        if (std::ranges::contains(target->members, from)) return true;
        const bool canFit = std::ranges::any_of(target->members, [&](const Type* member) {
            return !(isUnit(from) && isUnit(member)) && isSubtype(from, member);
        });
        if (canFit) return true;
    }
    if (TypeStore::isOpaque(from) || TypeStore::isOpaque(to)) return isOpaqueSubtype(from, to);

    switch (to->kind) {
        case TypeKind::Number: return from->kind == TypeKind::NumberLiteral;
        case TypeKind::String: return from->kind == TypeKind::StringLiteral || from->kind == TypeKind::Template;
        case TypeKind::Template: {
            const bool isText = from->kind == TypeKind::StringLiteral || from->kind == TypeKind::Template;
            return isText && templates::isSubtype(store_, from, *typeAs<TemplateType>(to));
        }
        case TypeKind::Dynamic: return isDynamicSafe(from);
        case TypeKind::DynamicTable: {
            const auto* source = typeAs<TableType>(from);
            return source && isMatching() && isTableSubtype(*source, *store_.asTable(to));
        }
        case TypeKind::Table: {
            const TableType* source = store_.asTable(from);
            return source && isTableSubtype(*source, *typeAs<TableType>(to));
        }
        case TypeKind::Function: {
            const auto* source = typeAs<FunctionType>(from);
            return source && isFunctionSubtype(*source, *typeAs<FunctionType>(to));
        }
        case TypeKind::Instance: {
            const auto* source = typeAs<InstanceType>(from);
            return source && isInstanceSubtype(*source, *typeAs<InstanceType>(to));
        }
        default: return false;
    }
}

// Whether `F<A>` fits because `F<T>` fits for every T. For a recursive F, this also holds for the F inside it.
bool Subtyping::isGenericSubtype(const AliasType& from, const Type* to) {
    std::vector<const Type*> parameters;
    for (const TypeParameter* parameter : from.alias->parameters) {
        if (std::ranges::contains(to->freeParameters, parameter)) return false;
        parameters.push_back(store_.parameter(parameter));
    }
    if (parameters == from.arguments) return false;
    return isSubtype(store_.expand(store_.alias(from.alias, std::move(parameters))), to);
}

// Two uses of a name stand for equal types if their arguments are equal.
bool Subtyping::haveEqualArguments(const Type* left, const Type* right) {
    const auto* first = typeAs<AliasType>(left);
    const auto* second = typeAs<AliasType>(right);
    if (!first || !second || first->alias != second->alias) return false;
    return std::ranges::equal(first->arguments, second->arguments,
                              [&](const Type* a, const Type* b) { return isEqual(a, b); });
}

// ─── Tables ───────────────────────────────────────────────

bool Subtyping::isTableSubtype(const TableType& from, const TableType& to) {
    return std::ranges::all_of(to.fields, [&](const Field& wanted) { return hasField(from, wanted); }) &&
           fitsIndexer(from, to) && fitsExtent(from, to);
}

bool Subtyping::hasField(const TableType& from, const Field& wanted) {
    // If a field can be written to, its types must be equal. Otherwise a wrong value could be written through one of them.
    const auto fits = [&](const Type* type, bool isReadonly) {
        if (wanted.isReadonly || isMatching()) return isSubtype(type, wanted.type);
        return !isReadonly && isEqual(type, wanted.type);
    };
    if (const Field* field = from.findField(wanted.key)) return fits(field->type, field->isReadonly);
    if (isMatching()) { // the pattern has to say that it can be missing
        return std::ranges::contains(store_.membersOf(wanted.type), store_.null());
    }
    if (from.indexer && isSubtype(wanted.key, from.indexer->key)) {
        return fits(store_.withNull(from.indexer->value), from.indexer->isReadonly);
    }
    if (from.mayHaveOtherFields()) { // the field could exist and hold anything
        return wanted.isReadonly && store_.expand(wanted.type) == store_.unknown();
    }
    const bool canBeAdded = from.extent == Extent::Fresh && !from.indexer;
    return (wanted.isReadonly || canBeAdded) && store_.admitsNull(wanted.type);
}

// A type with [K]: V also says that there are no other fields. So iterating only gives K and V.
bool Subtyping::fitsIndexer(const TableType& from, const TableType& to) {
    if (!to.indexer || from.isNewAndEmpty()) return true;
    const Type* wantedKey = to.indexer->key;
    const Type* wantedValue = store_.withoutNull(to.indexer->value);
    const auto otherFieldsFit = [&](const auto& fits) {
        return std::ranges::all_of(from.fields, [&](const Field& field) {
            return to.findField(field.key) || (isSubtype(field.key, wantedKey) && fits(field));
        });
    };
    if (!to.indexer->isReadonly && !isMatching()) {
        return from.indexer && !from.indexer->isReadonly && isEqual(from.indexer->key, wantedKey) &&
               isEqual(store_.withoutNull(from.indexer->value), wantedValue) && otherFieldsFit([&](const Field& field) {
                   return !field.isReadonly && isEqual(field.type, store_.withNull(wantedValue));
               });
    }
    if (from.mayHaveOtherFields()) {
        const bool allowsAnything = store_.expand(wantedKey) == store_.unknown() && store_.expand(wantedValue) == store_.unknown();
        if (!isMatching() && !allowsAnything) return false;
        if (isMatching() && from.fields.empty()) return false; // {} can be any table
    }
    const bool indexerFits = !from.indexer || (isSubtype(from.indexer->key, wantedKey) &&
                                               isSubtype(store_.withoutNull(from.indexer->value), wantedValue));
    return indexerFits && otherFieldsFit([&](const Field& field) {
               return isSubtype(store_.withoutNull(field.type), wantedValue);
           });
}

bool Subtyping::fitsExtent(const TableType& from, const TableType& to) {
    if (to.extent == Extent::Open || (to.extent == Extent::Fresh && isMatching())) return true;
    if (from.mayHaveOtherFields() || from.indexer.has_value() != to.indexer.has_value()) return false;
    if (to.extent == Extent::Fresh && from.extent != Extent::Fresh) return false;
    return std::ranges::all_of(from.fields, [&](const Field& field) { return to.findField(field.key); });
}

// ─── Functions ────────────────────────────────────────────

bool Subtyping::isFunctionSubtype(const FunctionType& from, const FunctionType& to) {
    if (from.typeParameters.size() != to.typeParameters.size()) {
        return to.typeParameters.empty() && isInstantiationSubtype(from, to);
    }
    if (from.typeParameters.empty()) {
        return acceptsArguments(from, to) && isSubtype(from.result, to.result) && fitsPredicate(from, to);
    }
    // Only renames the type parameters.
    Substitution renaming;
    for (size_t i = 0; i < from.typeParameters.size(); i++) {
        renaming[from.typeParameters[i]] = store_.parameter(to.typeParameters[i]);
    }
    for (size_t i = 0; i < from.typeParameters.size(); i++) {
        const Type* source = from.typeParameters[i]->bound;
        const Type* target = to.typeParameters[i]->bound;
        if (!source != !target) return false;
        if (source && !isEqual(store_.substitute(source, renaming), target)) return false;
        if (!areUsesKnown(*from.typeParameters[i], *to.typeParameters[i])) return false;
    }
    const auto plain = [&](Signature signature) {
        signature.typeParameters.clear();
        return store_.function(std::move(signature));
    };
    return isSubtype(store_.substitute(plain(from), renaming), plain(to));
}

// A function may use its K as a key, which rules out 보추. Callers must be able to see that.
bool Subtyping::areUsesKnown(const TypeParameter& from, const TypeParameter& to) {
    const TypeParameter& source = from.origin();
    const TypeParameter& target = to.origin();
    if (&source == &target || (source.keyUse == KeyUse::None && source.writes.empty())) return true;
    const bool admitsNull = std::ranges::any_of(store_.shapesOf(store_.parameter(&to)), [&](const Type* shape) {
        return store_.admitsNull(shape);
    });
    return source.writes.empty() && (target.keyUse >= source.keyUse || !admitsNull);
}

bool Subtyping::fitsKeyUse(const TypeParameter& parameter, const Type* type) {
    const KeyUse use = parameter.origin().keyUse;
    const Type* expanded = store_.expand(type);
    if (use == KeyUse::None || expanded == store_.dynamic() || expanded == store_.error()) return true;
    return expanded == store_.unknown() ? use == KeyUse::InType : !store_.admitsNull(expanded);
}

// Whether the function can handle whatever callers of the wanted type may pass
bool Subtyping::acceptsArguments(const FunctionType& from, const FunctionType& to) {
    const Type* rest = to.rest ? store_.expand(to.rest) : nullptr;
    if (rest == store_.never()) return true; // nobody can call it
    const auto* list = rest ? typeAs<TableType>(rest) : nullptr;
    const Type* further = list && list->indexer ? list->indexer->value : nullptr;

    // Fewer parameters are fine, more are not. This rule keeps extra arguments from reaching a hidden parameter.
    for (size_t i = 0; i < from.parameters.size(); i++) {
        const bool isPassed = i < to.parameters.size();
        if (!isPassed && !further && !(isMatching() && store_.admitsNull(from.parameters[i]))) return false;
        const Type* argument = isPassed ? to.parameters[i] : store_.withNull(further ? further : store_.null());
        if (!isSubtype(argument, from.parameters[i])) return false;
    }
    if (!from.rest) return true;
    if (from.rest == to.rest && from.parameters.size() == to.parameters.size()) return true;

    const auto* accepted = typeAs<TableType>(store_.constraintOf(from.rest));
    if (!accepted || !accepted->indexer || TypeStore::isOpaque(store_.expand(from.rest))) return false;
    const Type* element = accepted->indexer->value;
    for (size_t i = from.parameters.size(); i < to.parameters.size(); i++) {
        if (!isSubtype(to.parameters[i], store_.withNull(element))) return false;
    }
    return !rest || (further ? isSubtype(further, element) : store_.expand(element) == store_.unknown());
}

bool Subtyping::fitsPredicate(const FunctionType& from, const FunctionType& to) {
    if (!to.predicate) return true;
    const size_t position = to.predicate->parameter;
    // `(x: 게이숫자) => x > 3` also returns `x 인 게이숫자`, because x never is anything else.
    const bool isCertain = position < to.parameters.size() && isSubtype(to.parameters[position], to.predicate->type);
    if (isCertain && !to.predicate->isExact) return true;
    if (!from.predicate || from.predicate->parameter != position) return false;
    if (!isSubtype(from.predicate->type, to.predicate->type)) return false;
    return !to.predicate->isExact || (from.predicate->isExact && isSubtype(to.predicate->type, from.predicate->type));
}

// For a generic function used as a plain one, finds a T that fits.
bool Subtyping::isInstantiationSubtype(const FunctionType& from, const FunctionType& to) {
    Signature signature = from;
    signature.typeParameters.clear();
    const Type* plain = store_.function(std::move(signature));

    Inference inference(store_, *this, from.typeParameters);
    inference.infer(plain, &to, Variance::Contravariant);
    const auto solution = inference.solve();
    if (!solution) return false;
    for (const auto& [parameter, type] : *solution) {
        if (parameter->bound && !isSubtype(type, store_.substitute(parameter->bound, *solution))) return false;
        if (!fitsKeyUse(*parameter, type)) return false;
        if (!parameter->origin().writes.empty() && !isUnit(store_.expand(type))) return false;
    }
    return isSubtype(store_.substitute(plain, *solution), &to);
}

// ─── Objects ───────────────────────────────────────────────

// The name of the 게익체 decides. Only if it has type arguments that differ, the members are compared.
bool Subtyping::isInstanceSubtype(const InstanceType& from, const InstanceType& to) {
    const InstanceType* source = store_.asAncestor(from, *to.info);
    if (!source) return false;
    if (source->isReadonly && !to.isReadonly && !isMatching()) return false;
    const bool haveEqualArguments = std::ranges::equal(source->arguments, to.arguments, [&](const Type* a, const Type* b) {
        return isEqual(a, b);
    });
    if (haveEqualArguments) return true;

    // `상자<상자<T>>` inside of `상자<T>` could go on forever. Stopping early only means that fewer types fit.
    constexpr int MaxNested = 3;
    int& depth = openClasses_[to.info];
    if (depth >= MaxNested) return false;
    depth++;
    const bool result = haveFittingMembers(*source, to);
    openClasses_[to.info]--;
    return result;
}

// Both are objects of the same 게익체. Its own methods can also use what is 내부, so that counts too.
bool Subtyping::haveFittingMembers(const InstanceType& from, const InstanceType& to) {
    const bool onlyReads = to.isReadonly || isMatching();
    for (const ClassInfo* info = to.info; info; info = info->parent()) {
        if (!info->areMembersKnown) return false;
        for (const ClassField& field : info->fields) {
            if (!field.type) return false;
            const Type* source = store_.memberType(from, *info, field.type);
            const Type* target = store_.memberType(to, *info, field.type);
            if (!(onlyReads || field.isReadonly ? isSubtype(source, target) : isEqual(source, target))) return false;
        }
        for (const ClassMethod& method : info->methods) {
            const auto* function = method.type && method.hasSelf ? typeAs<FunctionType>(method.type) : nullptr;
            if (method.hasSelf && !function) return false;
            if (!function || method.isConstructor) continue;
            const auto* self = typeAs<InstanceType>(store_.expand(function->parameters.front()));
            if (onlyReads && self && !self->isReadonly) continue; // cannot be called on something that is 리드온리
            const Type* source = store_.memberType(from, *info, withoutSelf(method.type));
            const Type* target = store_.memberType(to, *info, withoutSelf(method.type));
            if (!isSubtype(source, target)) return false;
        }
    }
    return true;
}

const Type* Subtyping::withoutSelf(const Type* method) {
    Signature signature = *typeAs<FunctionType>(method);
    signature.parameters.erase(signature.parameters.begin());
    if (signature.predicate && signature.predicate->parameter-- == 0) signature.predicate.reset();
    return store_.function(std::move(signature));
}

// ─── Types that depend on an unknown T ──────────────────

// The answer must hold for every T.
bool Subtyping::isOpaqueSubtype(const Type* from, const Type* to) {
    if (const auto* target = typeAs<IntersectionType>(to)) {
        return std::ranges::all_of(target->members, [&](const Type* member) { return isSubtype(from, member); });
    }
    if (const auto* source = typeAs<IntersectionType>(from)) {
        // The parts that are known are quicker to compare.
        std::vector<const Type*> members = source->members;
        std::ranges::stable_partition(members, [](const Type* member) { return !TypeStore::isOpaque(member); });
        if (std::ranges::any_of(members, [&](const Type* member) { return isSubtype(member, to); })) return true;
    }
    if (const auto* source = typeAs<ConditionalType>(from); source && everyBranchFits(*source, to)) return true;
    if (const auto* source = typeAs<TupleType>(from)) {
        const TupleElement& first = source->elements.front();
        if (source->elements.size() == 1 && first.isSpread && isSubtype(first.type, to)) return true; // `[...T]` is a T
        if (fitsList(*source, to)) return true;
    }
    if (isOperatorSubtype(from, to)) return true;

    const Type* bound = TypeStore::isOpaque(from) ? store_.boundOf(from) : nullptr;
    return bound && isSubtype(bound, to);
}

bool Subtyping::everyBranchFits(const ConditionalType& from, const Type* to) {
    return isSubtype(store_.openBranch(from, from.whenTrue), to) && isSubtype(store_.openBranch(from, from.whenFalse), to);
}

// If both make the same decision, it is enough to compare the results.
bool Subtyping::isConditionalSubtype(const ConditionalType& from, const ConditionalType& to) {
    if (!from.member != !to.member || from.inferred.size() != to.inferred.size()) return false;
    Subtyping exact(store_); // here, 아무거나 is only equal to itself
    if (!exact.isEqual(from.subject, to.subject)) return false;

    Substitution renaming;
    if (from.member) renaming[from.member] = store_.parameter(to.member);
    for (size_t i = 0; i < from.inferred.size(); i++) renaming[from.inferred[i]] = store_.parameter(to.inferred[i]);
    const auto renamed = [&](const Type* part) { return store_.substitute(part, renaming); };
    return exact.isEqual(renamed(from.pattern), to.pattern) && isSubtype(renamed(from.whenTrue), to.whenTrue) &&
           isSubtype(renamed(from.whenFalse), to.whenFalse);
}

// Whether everything in `[A, ...B]` fits a list that can only be read
bool Subtyping::fitsList(const TupleType& from, const Type* to) {
    const auto* list = typeAs<TableType>(to);
    const bool isReadableList = list && list->fields.empty() && list->indexer && list->indexer->isReadonly &&
                                isSubtype(store_.number(), list->indexer->key);
    if (!isReadableList) return false;
    const Type* wanted = list->indexer->value;
    if (store_.expand(wanted) == store_.unknown()) return true;
    return std::ranges::all_of(from.elements, [&](const TupleElement& element) {
        const Type* type = element.isSpread ? store_.access(element.type, store_.number(), true) : element.type;
        return isSubtype(store_.withoutNull(type), wanted);
    });
}

bool Subtyping::isOperatorSubtype(const Type* from, const Type* to) {
    switch (to->kind) {
        case TypeKind::Readonly: {
            const Type* target = typeAs<ReadonlyType>(to)->type;
            const auto* source = typeAs<ReadonlyType>(from);
            return isSubtype(from, target) || (source && isSubtype(source->type, target));
        }
        case TypeKind::KeyOf: {
            const Type* object = typeAs<KeyOfType>(to)->object;
            if (const auto* source = typeAs<KeyOfType>(from)) return isSubtype(object, source->object);
            // A key that the bound of T has is in every T, except if it may be missing.
            return std::ranges::all_of(store_.shapesOf(object), [&](const Type* shape) {
                if (const auto* instance = typeAs<InstanceType>(shape)) {
                    const TableType* fields = store_.outlineOf(*instance);
                    return fields && fields->findField(from);
                }
                const auto* table = typeAs<TableType>(shape);
                if (!table) return shape->kind == TypeKind::DynamicTable;
                if (const Field* field = table->findField(from)) return !field->isReadonly || !store_.admitsNull(field->type);
                return table->indexer && !table->indexer->isReadonly && isSubtype(from, table->indexer->key);
            });
        }
        case TypeKind::Access: {
            const auto* source = typeAs<AccessType>(from);
            const auto* target = typeAs<AccessType>(to);
            if (source && (source->isHeld || !target->isHeld) && isSubtype(source->object, target->object) &&
                isSubtype(source->key, target->key)) {
                return true;
            }
            // Otherwise it has to fit every place that the key may stand for.
            if (target->isHeld || TypeStore::isOpaque(store_.expand(target->object))) return false;
            const std::vector<Field> places = placesOf(target->object, target->key);
            return !places.empty() && std::ranges::all_of(places, [&](const Field& place) { return isSubtype(from, place.type); });
        }
        case TypeKind::Conditional: {
            const auto* target = typeAs<ConditionalType>(to);
            const auto* source = typeAs<ConditionalType>(from);
            if (source && isConditionalSubtype(*source, *target)) return true;
            // Without a union to go through, one of the two branches applies for sure.
            const auto isIndependent = [&](const Type* branch) {
                return std::ranges::none_of(target->inferred, [&](const TypeParameter* parameter) {
                    return std::ranges::contains(branch->freeParameters, parameter);
                });
            };
            return !target->member && isIndependent(target->whenTrue) && isSubtype(from, target->whenTrue) &&
                   isSubtype(from, target->whenFalse);
        }
        case TypeKind::Mapped: {
            const auto* target = typeAs<MappedType>(to);
            const auto* table = typeAs<TableType>(from);
            const bool isNewAndEmpty = table && table->fields.empty() && !table->indexer && table->extent == Extent::Fresh;
            const bool canBeEmpty = target->optional == Modifier::Add ||
                                    (target->optional == Modifier::Keep && store_.admitsNull(target->value));
            return isNewAndEmpty && canBeEmpty;
        }
        case TypeKind::Tuple: {
            const auto* source = typeAs<TupleType>(from);
            return source && std::ranges::equal(source->elements, typeAs<TupleType>(to)->elements,
                                                [&](const TupleElement& a, const TupleElement& b) {
                                                    return a.isSpread == b.isSpread && isEqual(a.type, b.type);
                                                });
        }
        default: return false;
    }
}

// ─── Overlap ───────────────────────────────────────────────

namespace {

enum class ValueCategory { Any, Null, Boolean, Number, String, Buffer, Table, Function, Object };

ValueCategory categoryOf(const Type* type) {
    switch (type->kind) {
        case TypeKind::Null: return ValueCategory::Null;
        case TypeKind::BooleanLiteral: return ValueCategory::Boolean;
        case TypeKind::Number:
        case TypeKind::NumberLiteral: return ValueCategory::Number;
        case TypeKind::String:
        case TypeKind::StringLiteral:
        case TypeKind::Template: return ValueCategory::String;
        case TypeKind::Buffer: return ValueCategory::Buffer;
        case TypeKind::Table:
        case TypeKind::DynamicTable: return ValueCategory::Table;
        case TypeKind::Function: return ValueCategory::Function;
        case TypeKind::Instance: return ValueCategory::Object;
        default: return ValueCategory::Any;
    }
}

// A 게익체 extends only one other, so an object of two of them exists only if one extends the other.
bool areRelated(const InstanceType& left, const InstanceType& right) {
    return left.info->extends(*right.info) || right.info->extends(*left.info);
}

}

bool Subtyping::overlaps(const Type* left, const Type* right) {
    left = store_.expand(left);
    right = store_.expand(right);
    if (isUnit(left) && isUnit(right)) return left == right;
    const auto lefts = store_.shapesOf(left);
    const auto rights = store_.shapesOf(right);
    return std::ranges::any_of(lefts, [&](const Type* a) {
        return std::ranges::any_of(rights, [&](const Type* b) {
            if (a == b) return true;
            const ValueCategory first = categoryOf(a);
            const ValueCategory second = categoryOf(b);
            if (first == ValueCategory::Any || second == ValueCategory::Any) return true;
            if (first != second || (isUnit(a) && isUnit(b))) return false;
            if (first == ValueCategory::Object) return areRelated(*typeAs<InstanceType>(a), *typeAs<InstanceType>(b));
            const bool isTextAndTemplate = (isUnit(a) && b->kind == TypeKind::Template) ||
                                           (isUnit(b) && a->kind == TypeKind::Template);
            return !isTextAndTemplate || isSubtype(a, b) || isSubtype(b, a) || !a->freeParameters.empty() ||
                   !b->freeParameters.empty();
        });
    });
}

std::vector<Field> Subtyping::placesOf(const Type* object, const Type* key) {
    std::vector<Field> places;
    for (const Type* shape : store_.shapesOf(object)) {
        const auto* instance = typeAs<InstanceType>(shape);
        const TableType* table = instance ? store_.outlineOf(*instance) : store_.asTable(shape);
        if (!table) continue;
        for (const Type* member : store_.shapesOf(key)) {
            if (const Field* field = table->findField(member)) {
                places.push_back(*field);
                continue;
            }
            for (const Field& field : table->fields) {
                if (!isUnit(member) && overlaps(member, field.key)) places.push_back(field);
            }
            if (table->indexer && overlaps(member, table->indexer->key)) {
                places.push_back({member, store_.withNull(table->indexer->value), table->indexer->isReadonly});
            }
        }
    }
    return places;
}

const Type* Subtyping::intersect(const Type* left, const Type* right) {
    std::vector<const Type*> common;
    for (const Type* a : store_.membersOf(left)) {
        for (const Type* b : store_.membersOf(right)) {
            if (isSubtype(a, b)) {
                common.push_back(a);
            } else if (isSubtype(b, a)) {
                common.push_back(b);
            }
        }
    }
    return store_.unionOf(common);
}

// ─── Values without a type ──────────────────────────────

bool Subtyping::isDynamicSafe(const Type* type) {
    const Type* expanded = store_.expand(type);
    const bool isOutermost = visitedForDynamic_.empty();
    if (visitedForDynamic_.size() > MaxVisited) return false;
    if (!visitedForDynamic_.insert(expanded).second) return true;
    const bool isSafe = std::ranges::all_of(store_.membersOf(expanded), [&](const Type* member) {
        return isMemberDynamicSafe(member);
    });
    if (isOutermost) visitedForDynamic_.clear();
    return isSafe;
}

bool Subtyping::isMemberDynamicSafe(const Type* member) {
    if (TypeStore::isOpaque(member)) {
        const Type* bound = store_.boundOf(member);
        return bound && isDynamicSafe(bound);
    }
    switch (member->kind) {
        case TypeKind::Unknown:
        case TypeKind::Table: return false;
        case TypeKind::Function: {
            const auto* function = typeAs<FunctionType>(member);
            Substitution dynamicArguments;
            for (const TypeParameter* parameter : function->typeParameters) {
                dynamicArguments[parameter] = parameter->bound ? parameter->bound : store_.dynamic();
            }
            const auto isCheckable = [&](const Type* parameter) {
                return isRuntimeCheckable(store_.substitute(parameter, dynamicArguments));
            };
            const auto* rest = function->rest ? typeAs<TableType>(store_.expand(function->rest)) : nullptr;
            if (function->rest && !(rest && rest->indexer && isCheckable(rest->indexer->value))) return false;
            return std::ranges::all_of(function->parameters, isCheckable) &&
                   isDynamicSafe(store_.substitute(function->result, dynamicArguments));
        }
        default: return true;
    }
}

bool Subtyping::isRuntimeCheckable(const Type* type) {
    return std::ranges::all_of(store_.membersOf(type), [&](const Type* member) {
        switch (member->kind) {
            case TypeKind::Table:
                return member == store_.anyTable() || member == store_.unknownTable() ||
                       member == store_.readonly(store_.dynamicTable());
            case TypeKind::Instance: return typeAs<InstanceType>(member)->arguments.empty(); // an object does not know them
            case TypeKind::Function:
            case TypeKind::Template:
            case TypeKind::Never: return false;
            default: return !TypeStore::isOpaque(member);
        }
    });
}

const Type* Subtyping::settle(const Type* type) {
    if (type->kind != TypeKind::Union) return store_.withoutFreshness(type);
    std::vector<const Type*> members = store_.membersOf(type);
    const auto empty = std::ranges::find_if(members, [](const Type* member) {
        const auto* table = typeAs<TableType>(member);
        return table && table->isNewAndEmpty();
    });
    if (empty != members.end()) {
        const Type* table = *empty;
        members.erase(empty);
        const bool fitsOther = std::ranges::any_of(members, [&](const Type* other) {
            return store_.asTable(other) && isSubtype(table, store_.withoutFreshness(other));
        });
        if (!fitsOther) members.push_back(table);
    }
    return store_.withoutFreshness(store_.unionOf(std::move(members)));
}

// ─── Explanations ─────────────────────────────────────────

std::string Subtyping::explainInstance(const Type* source, const InstanceType& target) {
    const std::string& name = target.info->name;
    if (source->kind == TypeKind::Table || source->kind == TypeKind::DynamicTable) {
        return "a table is not an object; create one with `" + name + "(...)`";
    }
    if (source->kind == TypeKind::Unknown) return "check it first: `value 인 " + name + "`";
    if (const auto* function = typeAs<FunctionType>(source)) {
        const bool isCreator = isSubtype(function->result, &target);
        return isCreator ? "this function returns one; call it: `" + name + "(...)`" : "";
    }
    const auto* object = typeAs<InstanceType>(source);
    if (!object) return "";
    if (const InstanceType* seen = store_.asAncestor(*object, *target.info)) {
        if (target.isReadonly) return "";
        if (seen->isReadonly) return "it is `리드온리`, but it could be changed through the other type";
        const Type* view = store_.readonly(&target);
        return isSubtype(source, view) ? "it can be changed, so its type arguments must match exactly; " + store_.quoted(view) +
                                             " would be possible"
                                       : "";
    }
    return target.info->extends(*object->info) ? "check it first: `value 인 " + name + "`" : "";
}

std::string Subtyping::explain(const Type* from, const Type* to) {
    const auto quoted = [&](const Type* type) { return store_.quoted(type); };
    if (from == store_.null()) return "to allow it, write " + quoted(store_.unionOf({to, from}));
    if (store_.admitsNull(from) && !store_.admitsNull(to) && isSubtype(store_.withoutNull(from), to)) {
        return "it may be `보추`; check `!= 보추` first, or add `?? default` or `!`";
    }

    const Type* source = store_.expand(from);
    const Type* target = store_.expand(store_.withoutNull(to));

    if (const auto* object = typeAs<InstanceType>(target)) {
        if (const std::string reason = explainInstance(source, *object); !reason.empty()) return reason;
    }
    if (source->kind == TypeKind::Instance && store_.asTable(target)) {
        return "an object is not a table, even if it has the same fields; use the name of a `게익체` as the type";
    }
    if (source->kind == TypeKind::Unknown) return "check a `모름` value first, for example `type(value) == \"게이숫자\"`";
    if (source->kind == TypeKind::Dynamic) {
        return "only simple types like numbers and strings can be checked at run time; build a new table or function from its parts";
    }

    if (const auto* table = typeAs<TableType>(source)) {
        if (target->kind == TypeKind::DynamicTable || target->kind == TypeKind::Dynamic) {
            return "anything could be written into the table through that type; declare the variable as " +
                   quoted(store_.dynamicTable()) + " from the start";
        }
        if (const auto* wanted = typeAs<TableType>(target)) {
            for (const Field& field : wanted->fields) {
                const std::string name = "field `" + nameOfKey(field.key) + "`";
                const Field* actual = table->findField(field.key);
                if (!actual) {
                    if (table->indexer) continue;
                    if (store_.admitsNull(field.type) && table->mayHaveOtherFields()) {
                        return "the table might have a hidden " + name + "; annotate the variable where the table is created";
                    }
                    return name + " is missing";
                }
                if (!isSubtype(actual->type, field.type)) {
                    return name + ": expected " + quoted(field.type) + ", got " + quoted(actual->type);
                }
                if (field.isReadonly) continue;
                if (actual->isReadonly) return name + " is `리드온리`, but it could be written to through the other type";
                if (!isEqual(actual->type, field.type)) {
                    return name + " can be written to, so its type must match exactly: " + quoted(field.type) + " and " +
                           quoted(actual->type);
                }
            }
            if (wanted->indexer && !wanted->indexer->isReadonly) {
                if (!table->indexer) return "annotate the variable where the table is created: " + quoted(target);
                if (table->indexer->isReadonly) return "the table is `리드온리`, but it could be written to through the other type";
                if (isSubtype(table->indexer->value, wanted->indexer->value) &&
                    isEqual(table->indexer->key, wanted->indexer->key)) {
                    return "values can be written to, so their type must match exactly; "
                           "annotate the variable where the table is created: " + quoted(target);
                }
            } else if (wanted->indexer && table->mayHaveOtherFields()) {
                return "the table might have hidden fields; annotate the variable where the table is created: " + quoted(target);
            }
        }
    }

    const auto* function = typeAs<FunctionType>(source);
    const auto* wanted = typeAs<FunctionType>(target);
    if (function && wanted && function->typeParameters.size() == wanted->typeParameters.size()) {
        for (size_t i = 0; i < function->typeParameters.size(); i++) {
            if (areUsesKnown(*function->typeParameters[i], *wanted->typeParameters[i])) continue;
            const std::string name = "`" + function->typeParameters[i]->name + "`";
            return "the function uses " + name +
                   " as a table key, but its new type does not say so, and callers could pass a wrong one";
        }
    }
    if (function && wanted && function->parameters.size() > wanted->parameters.size()) {
        return "the function takes more parameters than allowed; wrap it: `(x) => f(x)`";
    }
    if (function && target->kind == TypeKind::Dynamic) {
        return "only a function whose types can be checked at run time can become an `아무거나`";
    }
    // `방향` alone does not tell what would be right.
    return to->kind == TypeKind::Alias ? quoted(to) + " is " + quoted(store_.expand(to)) : "";
}

}
