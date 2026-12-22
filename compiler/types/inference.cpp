#include "compiler/types/inference.h"

#include "compiler/types/template_types.h"
#include "compiler/types/type_operators.h"

#include <algorithm>

namespace gay {

namespace {

constexpr size_t MaxVisited = 3000; // stops at types that grow forever

Variance flip(Variance variance) {
    switch (variance) {
        case Variance::Covariant: return Variance::Contravariant;
        case Variance::Contravariant: return Variance::Covariant;
        case Variance::Invariant: return Variance::Invariant;
    }
    return variance;
}

// Whether a type can only be read, so that its parts can be more precise
bool isReadonlyShape(const Type* type) {
    const auto* table = typeAs<TableType>(type);
    if (!table) return type->kind == TypeKind::Readonly;
    return std::ranges::all_of(table->fields, &Field::isReadonly) && (!table->indexer || table->indexer->isReadonly);
}

}

Inference::Inference(TypeStore& store, Subtyping& subtyping, const std::vector<const TypeParameter*>& parameters)
    : store_(store), subtyping_(subtyping), parameters_(parameters) {
    for (const TypeParameter* parameter : parameters) candidates_[parameter] = {};
}

bool Inference::mentions(const Type* type) const {
    return std::ranges::any_of(type->freeParameters, [&](const TypeParameter* parameter) {
        return candidates_.contains(parameter);
    });
}

void Inference::keepLiteralsIn(const Type* result) {
    for (const Type* member : store_.membersOf(result)) {
        if (isUnknown(member)) keptLiterals_.insert(typeAs<ParameterType>(member)->parameter);
    }
}

void Inference::widenLiteralsIn(const Type* callback) {
    for (const TypeParameter* parameter : callback->freeParameters) keptLiterals_.erase(parameter);
}

bool Inference::isFresh(const TypeParameter* parameter) {
    const Candidates& found = candidates_.at(parameter);
    return keptLiterals_.contains(parameter) && found.exact.empty() && !hasPrimitiveBound(*parameter) &&
           std::ranges::any_of(found.lower, &Lower::isFresh);
}

bool Inference::hasOnlyLiterals(const Type* type) const {
    return std::ranges::any_of(type->freeParameters, [&](const TypeParameter* parameter) {
        const auto found = candidates_.find(parameter);
        if (found == candidates_.end() || !found->second.exact.empty()) return false;
        const auto& lower = found->second.lower;
        return !lower.empty() && std::ranges::all_of(lower, &Lower::isFresh);
    });
}

// Whether the type is one of the T itself
bool Inference::isUnknown(const Type* type) const {
    return type->kind == TypeKind::Parameter && mentions(type);
}

void Inference::inferFromExpected(const Type* result, const Type* expected) {
    isFromExpected_ = true;
    infer(result, expected, Variance::Contravariant);
    isFromExpected_ = false;
    visited_.clear();
}

void Inference::inferFromArgument(const Type* target, const Type* source, bool isFreshLiteral, bool isNewTable) {
    isNewTable_ = isNewTable;
    infer(target, source, Variance::Covariant, isFreshLiteral);
    isNewTable_ = true;
}

void Inference::infer(const Type* target, const Type* source, Variance variance, bool isFresh) {
    if (!mentions(target)) return;
    if (const auto* parameter = typeAs<ParameterType>(target)) {
        add(candidates_.at(parameter->parameter), {source, isFresh}, variance);
        return;
    }
    if (visited_.size() > MaxVisited || !visited_.insert({target, source}).second) return;

    const auto* targetAlias = typeAs<AliasType>(target);
    const auto* sourceAlias = typeAs<AliasType>(source);
    if (targetAlias && sourceAlias && targetAlias->alias == sourceAlias->alias) {
        const Type* body = targetAlias->alias->body;
        const bool isCovariant = subtyping_.isMatching() || (body && isReadonlyShape(body));
        for (size_t i = 0; i < targetAlias->arguments.size(); i++) {
            infer(targetAlias->arguments[i], sourceAlias->arguments[i], isCovariant ? variance : Variance::Invariant);
        }
        return;
    }

    target = store_.expand(target);
    source = store_.expand(source);
    if (isUnknown(target)) return infer(target, source, variance, isFresh);
    if (source == store_.dynamic() || source == store_.error()) { // so are all of its parts
        for (const TypeParameter* parameter : target->freeParameters) {
            if (candidates_.contains(parameter)) add(candidates_.at(parameter), {source}, variance);
        }
        return;
    }
    if (const auto* targetUnion = typeAs<UnionType>(target)) return inferUnion(*targetUnion, source, variance, isFresh);
    if (const auto* sourceUnion = typeAs<UnionType>(source)) {
        for (const Type* member : sourceUnion->members) infer(target, member, variance, isFresh);
        return;
    }
    if (TypeStore::isOpaque(target)) return inferOperator(target, source, variance, isFresh);
    if (const auto* text = typeAs<TemplateType>(target)) return inferTemplate(*text, source, variance);
    if (TypeStore::isOpaque(source)) return infer(target, store_.constraintOf(source), variance, isFresh);

    const auto* targetTable = typeAs<TableType>(target);
    const TableType* sourceTable = store_.asTable(source);
    if (targetTable && sourceTable) return inferTable(*targetTable, *sourceTable, variance);

    const auto* targetFunction = typeAs<FunctionType>(target);
    const auto* sourceFunction = typeAs<FunctionType>(source);
    if (targetFunction && sourceFunction) inferFunction(*targetFunction, *sourceFunction, variance);

    const auto* targetObject = typeAs<InstanceType>(target);
    const auto* sourceObject = typeAs<InstanceType>(source);
    if (targetObject && sourceObject) inferInstance(*targetObject, *sourceObject, variance);
}

void Inference::add(Candidates& candidates, Lower found, Variance variance) {
    found.type = subtyping_.settle(found.type);
    if (isFromExpected_) {
        if (candidates.expected && !subtyping_.isSubtype(found.type, candidates.expected)) return;
        candidates.isExpectedExactly |= variance == Variance::Invariant;
        candidates.isExpectedAsElement = found.isElement && (!candidates.expected || candidates.isExpectedAsElement);
        candidates.expected = found.type;
        return;
    }
    switch (variance) {
        case Variance::Covariant: candidates.lower.push_back(found); return;
        case Variance::Contravariant: candidates.upper.push_back(found.type); return;
        case Variance::Invariant: candidates.exact.push_back(found.type); return;
    }
}

// Matching `T | 보추` with `게이숫자 | 보추` makes T 게이숫자. Members that fit something else than T are removed first.
void Inference::inferUnion(const UnionType& target, const Type* source, Variance variance, bool isFresh) {
    std::vector<const Type*> nakedParameters;
    std::vector<const Type*> structured;
    std::vector<const Type*> rest = store_.membersOf(source);

    for (const Type* member : target.members) {
        if (isUnknown(member)) {
            nakedParameters.push_back(member);
        } else if (mentions(member)) {
            structured.push_back(member);
        } else {
            std::erase_if(rest, [&](const Type* item) { return subtyping_.isSubtype(item, member); });
        }
    }
    for (const Type* member : structured) {
        const bool wantsTable = member->kind == TypeKind::Table || member->kind == TypeKind::Readonly ||
                                member->kind == TypeKind::Tuple || member->kind == TypeKind::Mapped ||
                                member->kind == TypeKind::Intersection;
        std::erase_if(rest, [&](const Type* item) {
            const bool isText = member->kind == TypeKind::Template && item->kind == TypeKind::StringLiteral;
            const bool isSameKind = item->kind == member->kind &&
                                    (item->kind != TypeKind::Instance || subtyping_.overlaps(item, member));
            const bool isCandidate = isSameKind || isText || (wantsTable && store_.asTable(item));
            if (isCandidate) infer(member, item, variance, isFresh);
            return isCandidate;
        });
    }
    if (rest.empty()) return;
    for (const Type* parameter : nakedParameters) infer(parameter, store_.unionOf(rest), variance, isFresh);
}

void Inference::inferTable(const TableType& target, const TableType& source, Variance variance) {
    // Places that can be written to must be equal. But a table that was just created has no other name, so it can change.
    // A readonly table never fits a writable one, but the message should not ask for a `1[]` then. So the literals widen.
    const bool cannotFit = variance == Variance::Covariant && !subtyping_.isMatching() && isReadonlyShape(&source) &&
                           !isReadonlyShape(&target);
    const bool isFlexible = (source.extent == Extent::Fresh && isNewTable_) || subtyping_.isMatching() || cannotFit;
    // A place counts as readonly if the wider of the two types says so.
    const bool isSourceWider = variance == Variance::Contravariant;
    const auto inside = [&](bool isTargetReadonly, bool isSourceReadonly) {
        const bool isReadonly = isSourceWider ? isSourceReadonly : isTargetReadonly;
        return isFlexible || isReadonly ? variance : Variance::Invariant;
    };
    for (const Field& field : target.fields) {
        if (const Field* actual = source.findField(field.key)) {
            infer(field.type, actual->type, inside(field.isReadonly, actual->isReadonly), cannotFit);
        } else if (source.indexer && !subtyping_.isMatching() && subtyping_.isSubtype(field.key, source.indexer->key)) {
            infer(field.type, store_.withNull(source.indexer->value), inside(field.isReadonly, source.indexer->isReadonly));
        }
    }
    if (!target.indexer) return;

    const Variance inner = inside(target.indexer->isReadonly, source.indexer && source.indexer->isReadonly);
    if (source.indexer) {
        infer(target.indexer->key, source.indexer->key, inner);
        const Type* element = target.indexer->value;
        if (isUnknown(element)) {
            add(candidates_.at(typeAs<ParameterType>(element)->parameter), {source.indexer->value, cannotFit, false, true}, inner);
        } else {
            infer(element, source.indexer->value, inner);
        }
    }
    if (source.mayHaveOtherFields() && !subtyping_.isMatching()) {
        if (!target.indexer->isReadonly) return;
        infer(target.indexer->key, store_.unknown(), inner);
        infer(target.indexer->value, store_.unknown(), inner);
        return;
    }
    const bool keepsNames = target.indexer->isReadonly || subtyping_.isMatching();
    for (const Field& field : source.fields) {
        if (target.findField(field.key)) continue;
        infer(target.indexer->key, keepsNames ? field.key : store_.widenLiterals(field.key), inner);
        infer(target.indexer->value, store_.withoutNull(field.type), inner, cannotFit);
    }
}

void Inference::inferFunction(const FunctionType& target, const FunctionType& source, Variance variance) {
    if (!source.typeParameters.empty()) {
        if (!subtyping_.isMatching()) return;
        Substitution bounds;
        Signature plain = source;
        for (const TypeParameter* parameter : std::exchange(plain.typeParameters, {})) {
            bounds[parameter] = parameter->bound ? parameter->bound : store_.unknown();
        }
        return infer(&target, store_.substitute(store_.function(std::move(plain)), bounds), variance);
    }
    const size_t count = std::min(target.parameters.size(), source.parameters.size());
    for (size_t i = 0; i < count; i++) infer(target.parameters[i], source.parameters[i], flip(variance));
    if (const auto* list = source.rest ? typeAs<TableType>(source.rest) : nullptr; list && list->indexer) {
        for (size_t i = count; i < target.parameters.size(); i++) {
            infer(target.parameters[i], list->indexer->value, flip(variance));
        }
    }
    if (target.rest) {
        // The remaining parameters become a tuple.
        std::vector<TupleElement> remaining;
        for (size_t i = count; i < source.parameters.size(); i++) remaining.push_back({source.parameters[i]});
        if (source.rest) remaining.push_back({source.rest, true});
        infer(target.rest, store_.tuple(std::move(remaining)), flip(variance));
    }
    infer(target.result, source.result, variance);
    if (target.predicate && source.predicate && target.predicate->parameter == source.predicate->parameter) {
        infer(target.predicate->type, source.predicate->type, variance);
    }
}

// Compares the type arguments where both are seen as the same 게익체.
void Inference::inferInstance(const InstanceType& target, const InstanceType& source, Variance variance) {
    const InstanceType* wanted = &target;
    const InstanceType* actual = store_.asAncestor(source, *target.info);
    if (!actual) {
        actual = &source;
        wanted = store_.asAncestor(target, *source.info);
    }
    if (!wanted) return;
    const bool isFlexible = subtyping_.isMatching() || (variance == Variance::Contravariant ? source : target).isReadonly;
    for (size_t i = 0; i < wanted->arguments.size(); i++) {
        infer(wanted->arguments[i], actual->arguments[i], isFlexible ? variance : Variance::Invariant);
    }
}

// ─── Operators ────────────────────────────────────────────

void Inference::inferOperator(const Type* target, const Type* source, Variance variance, bool isFresh) {
    switch (target->kind) {
        case TypeKind::Readonly: {
            // The T itself can be writable, which makes the result of `복사(표: 리드온리 T) => T` more useful.
            const Type* inner = store_.expand(typeAs<ReadonlyType>(target)->type);
            const Type* writable = store_.writable(source);
            if (!isUnknown(inner)) return infer(inner, writable, variance, isFresh);
            add(candidates_.at(typeAs<ParameterType>(inner)->parameter), {writable, isFresh, true}, variance);
            return;
        }
        case TypeKind::Intersection:
            for (const Type* member : typeAs<IntersectionType>(target)->members) infer(member, source, variance, isFresh);
            return;
        case TypeKind::KeyOf:
            if (const auto* keys = typeAs<KeyOfType>(source)) {
                infer(typeAs<KeyOfType>(target)->object, keys->object, flip(variance));
            }
            return;
        case TypeKind::Access:
            if (const auto* access = typeAs<AccessType>(source)) {
                infer(typeAs<AccessType>(target)->object, access->object, variance);
                infer(typeAs<AccessType>(target)->key, access->key, variance);
            }
            return;
        case TypeKind::Conditional: {
            // `논널러블<T>` and similar types, which leave out some members of T
            const auto* condition = typeAs<ConditionalType>(target);
            for (const Type* branch : {condition->whenTrue, condition->whenFalse}) {
                const auto* reference = typeAs<ParameterType>(branch);
                if (reference && reference->parameter == condition->member) infer(condition->subject, source, variance, isFresh);
            }
            return;
        }
        case TypeKind::Tuple: inferTuple(*typeAs<TupleType>(target), source, variance); return;
        case TypeKind::Mapped: {
            const Type* actual = TypeStore::isOpaque(source) ? store_.constraintOf(source) : source;
            if (const TableType* table = store_.asTable(actual)) inferMapped(*typeAs<MappedType>(target), *table, variance);
            return;
        }
        default: return;
    }
}

// Matches `[A, ...B, C]` with a tuple. The parts at both ends are clear, and the spread takes what remains.
void Inference::inferTuple(const TupleType& target, const Type* source, Variance variance) {
    if (TypeStore::isOpaque(source) && source->kind != TypeKind::Tuple) source = store_.constraintOf(source);
    std::vector<TupleElement> elements;
    if (const auto* waiting = typeAs<TupleType>(source)) {
        elements = waiting->elements;
    } else if (const auto* table = typeAs<TableType>(source); table && isListLike(*table)) {
        for (const Field& field : table->fields) elements.push_back({field.type});
        if (table->indexer) elements.push_back({store_.list(table->indexer->value), true});
    } else {
        isImpossible_ = true;
        return;
    }

    const std::vector<TupleElement>& wanted = target.elements;
    const Variance inner = subtyping_.isMatching() ? variance : Variance::Invariant;
    size_t first = 0;
    size_t last = wanted.size();
    size_t begin = 0;
    size_t end = elements.size();
    const auto match = [&](const Type* part, bool isAtStart) {
        const bool isOptional = store_.expand(part)->kind == TypeKind::Union && store_.admitsNull(part);
        if (begin == end) {
            isImpossible_ |= !isOptional;
            return;
        }
        const TupleElement& element = isAtStart ? elements[begin] : elements[end - 1];
        if (!element.isSpread) {
            infer(part, element.type, inner);
            isAtStart ? begin++ : end--;
            return;
        }
        isImpossible_ |= !isOptional; // a list may be empty
        const auto* list = typeAs<TableType>(store_.constraintOf(element.type));
        if (list && list->indexer) infer(part, list->indexer->value, inner);
    };
    while (first < last && !wanted[first].isSpread) match(wanted[first++].type, true);
    while (last > first && !wanted[last - 1].isSpread) match(wanted[--last].type, false);
    if (last - first == 1) {
        infer(wanted[first].type, store_.tuple({elements.begin() + static_cast<ptrdiff_t>(begin),
                                                elements.begin() + static_cast<ptrdiff_t>(end)}), inner);
    }
}

// Goes backwards through `{ [K in 키오브 T]: 상자<T[K]> }`: finds the T that this mapping turns into the source.
void Inference::inferMapped(const MappedType& target, const TableType& source, Variance variance) {
    if (target.name) return;
    const Type* origin = target.source;
    if (!origin) {
        std::vector<const Type*> values;
        for (const Field& field : source.fields) values.push_back(field.type);
        if (source.indexer) values.push_back(source.indexer->value);
        infer(target.keys, store_.keyOf(&source), variance);
        const bool dependsOnKey = std::ranges::contains(target.value->freeParameters, target.key);
        if (!dependsOnKey && !values.empty()) infer(target.value, store_.unionOf(values), variance);
        return;
    }
    if (isUnknown(target.keys)) infer(target.keys, store_.keyOf(&source), variance);
    if (!isUnknown(origin)) return;

    std::vector<Field> fields;
    for (const Field& field : source.fields) {
        const bool isReadonly = field.isReadonly && target.readonly != Modifier::Add;
        fields.push_back({field.key, undoMapping(target, field.key, field.type, false), isReadonly});
    }
    std::optional<Indexer> indexer;
    if (source.indexer) {
        const Type* value = undoMapping(target, source.indexer->key, source.indexer->value, true);
        indexer = Indexer{source.indexer->key, value, source.indexer->isReadonly && target.readonly != Modifier::Add};
    }
    const Extent extent = source.extent == Extent::Closed ? Extent::Closed : Extent::Open;
    infer(origin, store_.table(std::move(fields), indexer, extent), variance);
}

const Type* Inference::undoMapping(const MappedType& target, const Type* key, const Type* value, bool isIndexer) {
    static const TypeParameter Entry{"T"};
    const Type* entry = store_.parameter(&Entry);
    const Type* origin = isIndexer ? store_.table({}, Indexer{key, entry}) : store_.table({{key, entry}}, std::nullopt);

    Substitution known{{target.key, key}};
    if (target.member) known[target.member] = origin;
    const auto* source = typeAs<ParameterType>(target.source);
    if (source) known[source->parameter] = origin;
    const Type* pattern = store_.evaluate(store_.substitute(target.value, known));
    if (target.optional == Modifier::Add) pattern = store_.withNull(pattern);

    Inference inner(store_, subtyping_, {&Entry});
    inner.infer(pattern, value, Variance::Covariant);
    const Type* found = inner.solve(&Entry);
    return found ? found : store_.unknown();
}

void Inference::inferTemplate(const TemplateType& target, const Type* source, Variance variance) {
    const Type* text = TypeStore::isOpaque(source) ? store_.constraintOf(source) : source;
    const bool isText = text->kind == TypeKind::String || text->kind == TypeKind::StringLiteral ||
                        text->kind == TypeKind::Template;
    const auto matches = isText ? templates::match(store_, text, target) : std::nullopt;
    if (!matches) {
        isImpossible_ = true;
        return;
    }
    for (size_t i = 0; i < matches->size(); i++) {
        if (!isUnknown(target.types[i])) continue;
        const Type* bound = typeAs<ParameterType>(target.types[i])->parameter->bound;
        infer(target.types[i], templates::readAs(store_, (*matches)[i], bound), variance);
    }
}

// ─── Solving ───────────────────────────────────────────────

// Drops candidates that another one already includes.
const Type* Inference::simplify(const std::vector<const Type*>& candidates) {
    std::vector<const Type*> kept;
    for (const Type* candidate : candidates) {
        if (std::ranges::any_of(kept, [&](const Type* other) { return subtyping_.isSubtype(candidate, other); })) continue;
        std::erase_if(kept, [&](const Type* other) { return subtyping_.isSubtype(other, candidate); });
        kept.push_back(candidate);
    }
    return store_.unionOf(kept);
}

// The bound, where every other T that is known already is filled in. Empty if there is none that can be checked yet.
const Type* Inference::knownBound(const TypeParameter& parameter) {
    if (!parameter.bound) return nullptr;
    solving_.insert(&parameter);
    Substitution known;
    for (const TypeParameter* other : parameter.bound->freeParameters) {
        if (!candidates_.contains(other) || solving_.contains(other)) continue;
        if (const Type* type = solve(other)) known[other] = type;
    }
    solving_.erase(&parameter);
    const Type* bound = store_.substitute(parameter.bound, known);
    return mentions(bound) ? nullptr : bound;
}

// With a `T: 게이문자열`, the exact text is probably interesting.
bool Inference::hasPrimitiveBound(const TypeParameter& parameter) {
    const Type* bound = knownBound(parameter);
    return bound && std::ranges::any_of(store_.shapesOf(bound), [&](const Type* shape) {
        return (isUnit(shape) && shape != store_.null()) || shape->kind == TypeKind::String ||
               shape->kind == TypeKind::Number || shape->kind == TypeKind::Template;
    });
}

// What T can be in the place that gets the result. The best comes first.
std::vector<const Type*> Inference::expectedTypes(const TypeParameter& parameter, const Candidates& found) {
    if (!found.expected) return {};
    std::vector<const Type*> types{found.expected};
    if (found.isExpectedAsElement) {
        types.push_back(store_.withNull(found.expected));
        if (found.lower.empty()) std::swap(types[0], types[1]); // then a callback that returns a T can also return 보추
    }
    const Type* bound = knownBound(parameter);
    std::erase_if(types, [&](const Type* type) {
        // If the place takes anything, that says nothing about a T that has a bound or a default.
        return (bound && !subtyping_.isSubtype(type, bound)) || (parameter.fallback && type == store_.unknown());
    });
    return types;
}

// A fresh "원" normally widens to 게이문자열, but stays "원" where that would not fit.
const Type* Inference::solveLower(const TypeParameter& parameter, const Candidates& found) {
    std::vector<const Type*> fixed;
    for (const Lower& lower : found.lower) {
        if (!lower.isFresh) fixed.push_back(lower.type);
    }
    const Type* fixedType = store_.unionOf(fixed);

    std::vector<const Type*> literal;
    std::vector<const Type*> widened;
    for (const Lower& lower : found.lower) {
        const bool needsWidening = lower.isFresh && !subtyping_.isSubtype(lower.type, fixedType);
        literal.push_back(lower.type);
        widened.push_back(needsWidening ? store_.widenLiterals(lower.type) : lower.type);
    }
    const Type* narrow = simplify(literal);
    const Type* wide = simplify(widened);

    const Type* bound = knownBound(parameter);
    const auto fitsBound = [&](const Type* type) { return !bound || subtyping_.isSubtype(type, bound); };
    if (wide == store_.dynamic() && !fitsBound(wide) && subtyping_.isRuntimeCheckable(bound)) {
        return bound == store_.unknownTable() ? store_.dynamicTable() : bound; // the argument is checked at run time
    }
    const bool isReadonly = std::ranges::all_of(found.lower, &Lower::isReadonly);
    const auto fits = [&](const Type* type, const Type* wanted) {
        return isReadonly ? subtyping_.isSubtype(store_.readonly(type), store_.readonly(wanted)) : subtyping_.isSubtype(type, wanted);
    };
    for (const Type* expected : expectedTypes(parameter, found)) {
        const bool isWanted = found.isExpectedExactly || !subtyping_.isSubtype(wide, expected);
        if (isWanted && fits(narrow, expected)) return expected;
    }
    const bool keepsLiterals = keptLiterals_.contains(&parameter) || hasPrimitiveBound(parameter);
    return fitsBound(wide) && !keepsLiterals ? wide : narrow;
}

const Type* Inference::solve(const TypeParameter* parameter) {
    const Candidates& found = candidates_.at(parameter);
    if (!found.exact.empty()) return found.exact.front();
    if (!found.lower.empty()) return solveLower(*parameter, found);
    if (const auto expected = expectedTypes(*parameter, found); !expected.empty()) return expected.front();
    if (!found.upper.empty()) return found.upper.front();
    return nullptr;
}

std::optional<Substitution> Inference::solve() {
    Substitution solution;
    for (const TypeParameter* parameter : parameters_) {
        const Type* type = solve(parameter);
        if (!type && parameter->fallback) type = store_.substitute(parameter->fallback, solution);
        if (!type) {
            unsolved_ = parameter;
            return std::nullopt;
        }
        solution[parameter] = type;
    }
    return solution;
}

std::optional<Substitution> Inference::solvePattern() {
    if (isImpossible_) return std::nullopt;
    Substitution solution;
    for (const TypeParameter* parameter : parameters_) {
        const Candidates& found = candidates_.at(parameter);
        std::vector<const Type*> lower;
        for (const Lower& candidate : found.lower) lower.push_back(candidate.type);
        solution[parameter] = !lower.empty()         ? store_.unionOf(lower)
                              : !found.upper.empty() ? store_.evaluate(store_.intersection(found.upper))
                              : parameter->bound     ? parameter->bound
                                                     : store_.unknown();
    }
    for (const TypeParameter* parameter : parameters_) {
        if (!parameter->bound) continue;
        if (!subtyping_.isSubtype(solution[parameter], store_.substitute(parameter->bound, solution))) return std::nullopt;
    }
    return solution;
}

}
