#include "compiler/types/type_operators.h"

#include "compiler/types/inference.h"
#include "compiler/types/subtyping.h"
#include "compiler/types/template_types.h"
#include "support/utf8.h"

#include <algorithm>
#include <iterator>

namespace gay {

namespace {

std::vector<const Type*> membersOf(const Type* expanded) {
    const auto* unionType = typeAs<UnionType>(expanded);
    return unionType ? unionType->members : std::vector{expanded};
}

bool isFieldName(const Type* type) {
    return type->kind == TypeKind::StringLiteral || type->kind == TypeKind::NumberLiteral;
}

bool isText(const Type* type) {
    return type->kind == TypeKind::String || type->kind == TypeKind::StringLiteral || type->kind == TypeKind::Template;
}

bool isParameter(const Type* type, const TypeParameter* parameter) {
    const auto* reference = typeAs<ParameterType>(type);
    return reference && reference->parameter == parameter;
}

bool mentions(const Type* type, const TypeParameter* parameter) {
    return std::ranges::contains(type->freeParameters, parameter);
}

}

bool isListLike(const TableType& table) {
    if (table.indexer && table.indexer->key->kind != TypeKind::Number) return false;
    for (size_t i = 0; i < table.fields.size(); i++) {
        const auto* index = typeAs<NumberLiteralType>(table.fields[i].key);
        if (!index || index->value != static_cast<double>(i)) return false;
    }
    return !table.mayHaveOtherFields();
}

const Type* TypeOperators::evaluate(const Type* type) {
    const auto expand = [&](const Type* operand) { return store_.expand(operand); };
    switch (type->kind) {
        case TypeKind::Template: {
            TemplateType expanded = *typeAs<TemplateType>(type);
            std::ranges::transform(expanded.types, expanded.types.begin(), expand);
            return templates::simplify(store_, expanded);
        }
        case TypeKind::KeyOf: return keyOf(expand(typeAs<KeyOfType>(type)->object));
        case TypeKind::Access: {
            const auto* source = typeAs<AccessType>(type);
            return access(expand(source->object), expand(source->key), source->isHeld);
        }
        case TypeKind::Readonly: return readonly(expand(typeAs<ReadonlyType>(type)->type));
        case TypeKind::Intersection: {
            std::vector<const Type*> members = typeAs<IntersectionType>(type)->members;
            std::ranges::transform(members, members.begin(), expand);
            return intersection(members);
        }
        case TypeKind::Tuple: {
            std::vector<TupleElement> elements = typeAs<TupleType>(type)->elements;
            for (TupleElement& element : elements) {
                if (element.isSpread) element.type = expand(element.type);
            }
            return tuple(elements);
        }
        case TypeKind::Mapped: return mapped(*typeAs<MappedType>(type));
        case TypeKind::Conditional: return conditional(*typeAs<ConditionalType>(type));
        case TypeKind::TextCase: {
            const auto* source = typeAs<TextCaseType>(type);
            return textCase(source->textCase, expand(source->text));
        }
        case TypeKind::Length: return length(expand(typeAs<LengthType>(type)->type));
        default: return type;
    }
}

const TableType* TypeOperators::outlineOf(const Type* expanded) {
    const auto* object = typeAs<InstanceType>(expanded);
    return object ? store_.outlineOf(*object) : store_.asTable(expanded);
}

bool TypeOperators::isUnfinished(const Type* object) {
    if (object->kind != TypeKind::Instance || outlineOf(object)) return false;
    store_.unfinishedCount_++;
    return true;
}

// ─── 키오브 T ───────────────────────────────────────────────

const Type* TypeOperators::keyOf(const Type* object) {
    // Only the keys that every member of a union has can be used on all of them.
    const Type* common = nullptr;
    bool isWaiting = false;
    for (const Type* member : membersOf(object)) {
        if (const Type* keys = keysOf(member)) {
            common = common ? Subtyping(store_).intersect(common, keys) : keys;
        } else {
            isWaiting = true;
        }
    }
    if (!isWaiting || common == store_.never()) return common;
    KeyOfType waiting;
    waiting.object = object;
    return store_.intern(std::move(waiting));
}

// Empty if the keys are not known yet
const Type* TypeOperators::keysOf(const Type* member) {
    switch (member->kind) {
        case TypeKind::Error: return member;
        case TypeKind::Dynamic:
        case TypeKind::DynamicTable: return store_.dynamic();
        case TypeKind::String:
        case TypeKind::StringLiteral:
        case TypeKind::Template: return store_.number();
        case TypeKind::Instance:
        case TypeKind::Table: {
            if (isUnfinished(member)) return nullptr;
            const TableType& table = *outlineOf(member);
            std::vector<const Type*> keys;
            for (const Field& field : table.fields) keys.push_back(field.key);
            if (table.indexer) keys.push_back(table.indexer->key);
            return store_.unionOf(keys);
        }
        case TypeKind::Readonly: return store_.keyOf(typeAs<ReadonlyType>(member)->type);
        case TypeKind::Intersection: {
            std::vector<const Type*> keys;
            for (const Type* part : typeAs<IntersectionType>(member)->members) keys.push_back(store_.keyOf(part));
            return store_.unionOf(keys);
        }
        case TypeKind::Mapped: {
            const auto& mapped = *typeAs<MappedType>(member);
            if (mapped.name) return nullptr;
            return mapped.member ? store_.substitute(mapped.keys, {{mapped.member, mapped.source}}) : mapped.keys;
        }
        default: return TypeStore::isOpaque(member) ? nullptr : store_.never();
    }
}

// ─── T[K] ──────────────────────────────────────────────────

const Type* TypeOperators::access(const Type* object, const Type* key, bool isHeld) {
    std::vector<const Type*> results;
    for (const Type* member : membersOf(object)) {
        for (const Type* item : membersOf(key)) results.push_back(accessMember(member, item, isHeld));
    }
    return store_.unionOf(results);
}

const Type* TypeOperators::accessMember(const Type* object, const Type* key, bool isHeld) {
    if (object->kind == TypeKind::Error || key->kind == TypeKind::Error) return store_.error();
    if (object->kind == TypeKind::Never || key->kind == TypeKind::Never) return store_.never();

    const Type* known = nullptr;
    switch (object->kind) {
        case TypeKind::Unknown:
        case TypeKind::Dynamic: return object;
        case TypeKind::DynamicTable: return store_.dynamic();
        case TypeKind::String:
        case TypeKind::StringLiteral:
        case TypeKind::Template: {
            const bool isIndex = Subtyping(store_).isSubtype(key, store_.number()) || key == store_.dynamic();
            if (isIndex) return isHeld ? store_.string() : store_.withNull(store_.string());
            if (!TypeStore::isOpaque(key)) return store_.never();
            break;
        }
        case TypeKind::Instance:
        case TypeKind::Table:
            if (!isUnfinished(object)) known = accessTable(*outlineOf(object), key, isHeld);
            break;
        case TypeKind::Readonly: return store_.access(typeAs<ReadonlyType>(object)->type, key, isHeld);
        case TypeKind::Mapped: known = accessMapped(*typeAs<MappedType>(object), key); break;
        case TypeKind::Intersection:
            for (const Type* part : typeAs<IntersectionType>(object)->members) {
                const auto* table = typeAs<TableType>(part);
                const Field* field = table ? table->findField(key) : nullptr;
                if (field && !field->isReadonly) return field->type;
            }
            break;
        default:
            if (!TypeStore::isOpaque(object)) return store_.never(); // reading it would be an error
            // A field that can be written to has the same type in every T that fits the bound.
            if (isFieldName(key)) {
                const TableType* table = outlineOf(store_.constraintOf(object));
                const Field* field = table ? table->findField(key) : nullptr;
                if (field && !field->isReadonly) return field->type;
            }
    }
    if (known) return known;
    AccessType waiting;
    waiting.object = object;
    waiting.key = key;
    waiting.isHeld = isHeld;
    return store_.intern(std::move(waiting));
}

// Empty if it depends on a key that is not known yet
const Type* TypeOperators::accessTable(const TableType& table, const Type* key, bool isHeld) {
    if (const Field* field = table.findField(key)) return field->type;

    Subtyping subtyping(store_);
    const bool isCovered = table.indexer && subtyping.isSubtype(key, table.indexer->key);
    if (isCovered && isHeld) return table.indexer->value;

    std::vector<const Type*> results{store_.null()}; // the field may be missing
    if (!isUnit(key)) {
        for (const Field& field : table.fields) {
            if (subtyping.overlaps(key, field.key)) results.push_back(field.type);
        }
    }
    if (TypeStore::isOpaque(key) && (!isCovered || results.size() > 1)) return nullptr;
    if (table.mayHaveOtherFields()) return store_.unknown();
    if (table.indexer && (isCovered || subtyping.overlaps(key, table.indexer->key))) results.push_back(table.indexer->value);
    return store_.unionOf(results);
}

// `{ [K in 키오브 T]: 상자<T[K]> }[k]` is 상자<T[k]>, but only if it is certain that no 보추 has to be added.
const Type* TypeOperators::accessMapped(const MappedType& mapped, const Type* key) {
    if (mapped.name) return nullptr;
    Substitution known{{mapped.key, key}};
    if (mapped.member) known[mapped.member] = mapped.source;
    if (!Subtyping(store_).isSubtype(key, store_.substitute(mapped.keys, known))) return nullptr;

    const Type* value = store_.substitute(mapped.value, known);
    if (mapped.optional == Modifier::Add) return store_.withNull(value);
    if (mapped.optional == Modifier::Keep && mapped.source && value == store_.access(mapped.source, key, true)) {
        return store_.access(mapped.source, key);
    }
    return mapped.optional == Modifier::Keep && store_.admitsNull(value) ? value : nullptr;
}

// ─── 리드온리 T ───────────────────────────────────────────────

const Type* TypeOperators::readonly(const Type* type) {
    std::vector<const Type*> results;
    for (const Type* member : membersOf(type)) {
        switch (member->kind) {
            case TypeKind::DynamicTable:
                results.push_back(store_.table({}, Indexer{store_.dynamic(), store_.dynamic(), true}));
                break;
            case TypeKind::Table: {
                const auto& table = *typeAs<TableType>(member);
                std::vector<Field> fields = table.fields;
                for (Field& field : fields) field.isReadonly = true;
                std::optional<Indexer> indexer = table.indexer;
                if (indexer) indexer->isReadonly = true;
                results.push_back(store_.table(std::move(fields), indexer, table.extent));
                break;
            }
            case TypeKind::Instance: {
                const auto& object = *typeAs<InstanceType>(member);
                results.push_back(store_.instance(object.info, object.arguments, true));
                break;
            }
            case TypeKind::Parameter:
            case TypeKind::Alias:
            case TypeKind::Access:
            case TypeKind::Intersection:
            case TypeKind::Tuple:
            case TypeKind::Mapped:
            case TypeKind::Conditional: {
                ReadonlyType waiting;
                waiting.type = member;
                results.push_back(store_.intern(std::move(waiting)));
                break;
            }
            default: results.push_back(member); // cannot be changed anyway
        }
    }
    return store_.unionOf(results);
}

// ─── A & B ─────────────────────────────────────────────────

const Type* TypeOperators::intersection(const std::vector<const Type*>& members) {
    const Type* result = store_.unknown();
    for (const Type* type : members) {
        std::vector<const Type*> parts;
        for (const Type* left : membersOf(result)) {
            for (const Type* right : membersOf(type)) parts.push_back(intersectMembers(left, right));
        }
        store_.stepCount_ += static_cast<int>(parts.size());
        result = store_.unionOf(parts);
    }
    return result;
}

const Type* TypeOperators::intersectMembers(const Type* left, const Type* right) {
    if (left == right || right == store_.unknown()) return left;
    if (left == store_.unknown()) return right;
    if (left == store_.error() || right == store_.error()) return store_.error();
    if (left == store_.never() || right == store_.never()) return store_.never();
    if (TypeStore::isOpaque(left) || TypeStore::isOpaque(right)) return intersectOpaque(left, right);

    const TableType* first = store_.asTable(left);
    const TableType* second = store_.asTable(right);
    if (first && second) return mergeTables(*first, *second);
    Subtyping subtyping(store_);
    const auto* object = typeAs<InstanceType>(left);
    const auto* other = typeAs<InstanceType>(right);
    if (object && other && object->isReadonly != other->isReadonly) { // the value has a name through which it can change
        return intersectMembers(store_.writable(left), store_.writable(right));
    }
    if (subtyping.isSubtype(left, right)) return left;
    return subtyping.isSubtype(right, left) ? right : store_.never();
}

// Keeps the types that wait side by side, and combines the others into one.
const Type* TypeOperators::intersectOpaque(const Type* left, const Type* right) {
    std::vector<const Type*> opaque;
    std::vector<const Type*> plain;
    for (const Type* side : {left, right}) {
        const auto* nested = typeAs<IntersectionType>(side);
        for (const Type* part : nested ? nested->members : std::vector{side}) {
            std::vector<const Type*>& parts = TypeStore::isOpaque(part) ? opaque : plain;
            if (!std::ranges::contains(parts, part)) parts.push_back(part);
        }
    }
    const Type* combined = store_.unknown();
    for (const Type* part : plain) combined = intersectMembers(combined, part);
    if (combined == store_.never() || combined == store_.error()) return combined;

    Subtyping subtyping(store_);
    for (const Type* part : opaque) {
        if (!subtyping.overlaps(part, combined)) return store_.never();
        if (subtyping.isSubtype(part, combined)) combined = store_.unknown(); // `T & 게이문자열` is T if T: 게이문자열
    }
    if (combined != store_.unknown()) {
        const auto* nested = typeAs<IntersectionType>(combined); // two tables that cannot be merged yet
        for (const Type* part : nested ? nested->members : std::vector{combined}) opaque.push_back(part);
    }
    if (opaque.size() == 1) return opaque.front();
    IntersectionType waiting;
    waiting.members = std::move(opaque);
    return store_.intern(std::move(waiting));
}

const Type* TypeOperators::mergeTables(const TableType& left, const TableType& right) {
    Subtyping subtyping(store_);
    bool isWaiting = false;
    bool hasConflict = false;
    // Returns the type of a place that has to fit both. If it can be written to, there is no choice.
    const auto combine = [&](const Type* a, bool isReadonlyA, const Type* b, bool isReadonlyB) {
        if (isReadonlyA && isReadonlyB) return store_.intersection({a, b});
        const bool fits = (!isReadonlyA || subtyping.isSubtype(b, a)) && (!isReadonlyB || subtyping.isSubtype(a, b));
        const bool isPossible = isReadonlyA || isReadonlyB ? fits : subtyping.isEqual(a, b);
        if (!isPossible) (a->freeParameters.empty() && b->freeParameters.empty() ? hasConflict : isWaiting) = true;
        return isReadonlyA ? b : a;
    };

    std::vector<Field> fields = left.fields;
    for (const Field& field : right.fields) {
        const auto existing = std::ranges::find(fields, field.key, &Field::key);
        if (existing == fields.end()) {
            fields.push_back(field);
            continue;
        }
        existing->type = combine(existing->type, existing->isReadonly, field.type, field.isReadonly);
        existing->isReadonly &= field.isReadonly;
    }
    std::optional<Indexer> indexer = left.indexer ? left.indexer : right.indexer;
    if (left.indexer && right.indexer) {
        indexer->key = combine(left.indexer->key, false, right.indexer->key, false);
        indexer->value = combine(left.indexer->value, left.indexer->isReadonly, right.indexer->value, right.indexer->isReadonly);
        indexer->isReadonly = left.indexer->isReadonly && right.indexer->isReadonly;
    }
    // A tuple cannot get other fields.
    const bool isClosed = left.extent == Extent::Closed || right.extent == Extent::Closed;
    const TableType& closed = left.extent == Extent::Closed ? left : right;
    if (isClosed && fields.size() > closed.fields.size()) hasConflict = true;

    if (hasConflict) return store_.never();
    if (isWaiting) {
        IntersectionType waiting;
        waiting.members = {store_.table(left.fields, left.indexer, left.extent),
                           store_.table(right.fields, right.indexer, right.extent)};
        return store_.intern(std::move(waiting));
    }
    return store_.table(std::move(fields), indexer, isClosed ? Extent::Closed : Extent::Open);
}

// ─── [A, ...B] ─────────────────────────────────────────────

const Type* TypeOperators::tuple(const std::vector<TupleElement>& elements) {
    std::vector<TupleElement> flat;
    bool isWaiting = false;
    bool hasList = false;
    const auto addList = [&](const Type* element) { flat.push_back({store_.list(element), true}); };
    for (size_t i = 0; i < elements.size(); i++) {
        const auto& [type, isSpread] = elements[i];
        const auto* table = typeAs<TableType>(type);
        hasList |= isSpread;
        if (!isSpread) {
            flat.push_back(elements[i]);
            isWaiting |= hasList && type->kind == TypeKind::Parameter; // `[...모름[], 인퍼 A]` finds the last element
        } else if (const auto* choices = typeAs<UnionType>(type)) {
            std::vector<const Type*> results;
            for (const Type* choice : choices->members) {
                std::vector<TupleElement> variant = elements;
                variant[i].type = choice;
                results.push_back(tuple(variant));
            }
            return store_.unionOf(results);
        } else if (table && isListLike(*table)) {
            for (const Field& field : table->fields) flat.push_back({field.type});
            if (table->indexer) addList(table->indexer->value);
        } else if (const auto* nested = typeAs<TupleType>(type)) {
            flat.insert(flat.end(), nested->elements.begin(), nested->elements.end());
            isWaiting = true;
        } else if (TypeStore::isOpaque(type)) {
            flat.push_back(elements[i]);
            isWaiting = true;
        } else if (type == store_.error() || type == store_.never()) {
            return type;
        } else {
            addList(type == store_.dynamic() || type == store_.dynamicTable() ? store_.dynamic() : store_.unknown());
        }
    }
    if (isWaiting) {
        TupleType waiting;
        waiting.elements = std::move(flat);
        return store_.intern(std::move(waiting));
    }

    // After a list of any length, the positions are not known anymore, so everything from there on is one list.
    std::vector<Field> fields;
    std::vector<const Type*> rest;
    for (const auto& [type, isSpread] : flat) {
        if (isSpread) {
            rest.push_back(typeAs<TableType>(type)->indexer->value);
        } else if (rest.empty()) {
            fields.push_back({store_.numberLiteral(static_cast<double>(fields.size())), type});
        } else {
            rest.push_back(type);
        }
    }
    if (rest.empty()) return store_.table(std::move(fields), std::nullopt, Extent::Closed);
    return store_.table(std::move(fields), Indexer{store_.number(), store_.unionOf(rest)});
}

// ─── { [K in T]: V } ──────────────────────────────────────

const Type* TypeOperators::mapped(const MappedType& type) {
    if (!type.member) return mapKeys(type, type.source);

    // Like in TypeScript, 보추 and other values that are no tables stay as they are.
    std::vector<const Type*> results;
    const std::vector<const Type*> members = membersOf(store_.expand(type.source));
    for (const Type* member : members) {
        if (TypeStore::isOpaque(member)) {
            MappedType waiting = type;
            waiting.source = member;
            results.push_back(store_.intern(std::move(waiting)));
        } else if (isUnfinished(member)) {
            return &type;
        } else if (outlineOf(member)) {
            results.push_back(mapKeys(type, members.size() == 1 ? type.source : member)); // the source may have a name
        } else {
            results.push_back(member);
        }
    }
    return store_.unionOf(results);
}

const Type* TypeOperators::mapKeys(const MappedType& type, const Type* source) {
    const auto wait = [&] {
        MappedType waiting = type;
        waiting.source = source;
        return static_cast<const Type*>(store_.intern(std::move(waiting)));
    };
    Substitution known;
    if (type.member) known[type.member] = source;
    const Type* expandedSource = source ? store_.expand(source) : nullptr;
    const TableType* table = expandedSource ? outlineOf(expandedSource) : nullptr;
    const Type* allKeys = store_.expand(store_.substitute(type.keys, known));
    std::vector<const Type*> keys = membersOf(allKeys);
    if (table && allKeys == store_.expand(store_.keyOf(source))) {
        // In a table with `이름` and `[게이문자열]`, the union of the keys is only 게이문자열. This keeps them apart.
        keys.clear();
        for (const Field& field : table->fields) keys.push_back(field.key);
        if (table->indexer) std::ranges::copy(store_.membersOf(table->indexer->key), std::back_inserter(keys));
    }

    // Whether the value is simply T[K]
    const auto* direct = typeAs<AccessType>(type.value);
    const bool copiesValue = direct && direct->isHeld && isParameter(direct->key, type.key) &&
                             (type.member ? isParameter(direct->object, type.member) : direct->object == type.source);

    std::vector<Field> fields;
    std::vector<const Type*> indexerKeys;
    std::vector<const Type*> indexerValues;
    bool isIndexerReadonly = false;
    for (const Type* key : keys) {
        if (TypeStore::isOpaque(key)) return wait();
        if (key == store_.null()) continue; // cannot be a key
        known[type.key] = key;

        const Field* original = table ? table->findField(key) : nullptr;
        const bool isFromIndexer = table && !original && table->indexer;
        // The bound of an unknown T does not tell whether its field is 리드온리, unless the field can be written to.
        const bool isUncertain = source && !table && type.readonly == Modifier::Keep;
        if (isUncertain) {
            const auto* bound = typeAs<TableType>(store_.constraintOf(source));
            const Field* field = bound ? bound->findField(key) : nullptr;
            if (!field || field->isReadonly) return wait();
        }
        const bool isReadonly = type.readonly == Modifier::Add ||
                                (type.readonly == Modifier::Keep &&
                                 (original ? original->isReadonly : isFromIndexer && table->indexer->isReadonly));

        const Type* value = copiesValue && original        ? original->type
                            : copiesValue && isFromIndexer ? table->indexer->value
                                                           : store_.substitute(type.value, known);
        const bool keepsNull = type.optional == Modifier::Keep && original && !copiesValue;
        if (type.optional == Modifier::Add || (keepsNull && store_.admitsNull(original->type))) {
            value = store_.withNull(value);
        } else if (type.optional == Modifier::Remove) {
            value = store_.withoutNull(value);
        }

        const Type* names = type.name ? store_.expand(store_.substitute(type.name, known)) : key;
        for (const Type* name : membersOf(names)) {
            if (TypeStore::isOpaque(name)) return wait();
            if (name == store_.never() || name == store_.null()) continue; // a way to leave a field out
            if (!isFieldName(name)) {
                indexerKeys.push_back(name);
                indexerValues.push_back(value);
                isIndexerReadonly |= isReadonly;
                continue;
            }
            const auto existing = std::ranges::find(fields, name, &Field::key);
            if (existing == fields.end()) {
                fields.push_back({name, value, isReadonly});
            } else {
                existing->type = store_.unionOf({existing->type, value});
                existing->isReadonly |= isReadonly;
            }
        }
    }
    std::optional<Indexer> indexer;
    if (!indexerKeys.empty()) {
        indexer = Indexer{store_.unionOf(indexerKeys), store_.unionOf(indexerValues), isIndexerReadonly};
    }
    const bool isClosed = type.member && table && table->extent == Extent::Closed;
    return store_.table(std::move(fields), indexer, isClosed ? Extent::Closed : Extent::Open);
}

// ─── T in U ? X : Y ────────────────────────────────────────

const Type* TypeOperators::conditional(const ConditionalType& type) {
    const Type* subject = store_.expand(type.subject);
    if (type.member && subject == store_.never()) return subject; // a union without members

    std::vector<const Type*> results;
    std::vector<const Type*> undecided;
    for (const Type* member : type.member ? membersOf(subject) : std::vector{subject}) {
        if (const Type* result = decide(type, member)) {
            results.push_back(result);
        } else {
            undecided.push_back(member);
        }
    }
    if (!undecided.empty()) {
        ConditionalType waiting = type;
        waiting.subject = store_.unionOf(undecided);
        results.push_back(store_.intern(std::move(waiting)));
    }
    return store_.unionOf(results);
}

// Returns the branch that applies, or nothing if that depends on an unknown T.
const Type* TypeOperators::decide(const ConditionalType& type, const Type* subject) {
    if (subject == store_.error()) return subject;
    if (type.member && TypeStore::isOpaque(subject)) return nullptr;

    Substitution known;
    if (type.member) known[type.member] = subject;
    const Type* pattern = store_.substitute(type.pattern, known);
    const TypeKind patternKind = store_.expand(pattern)->kind;
    if (subject == store_.dynamic() && patternKind != TypeKind::Unknown && patternKind != TypeKind::Dynamic &&
        patternKind != TypeKind::Parameter) {
        const Type* whenFalse = store_.substitute(type.whenFalse, known); // it could be anything
        for (const TypeParameter* parameter : type.inferred) known[parameter] = store_.dynamic();
        return store_.unionOf({store_.substitute(type.whenTrue, known), whenFalse});
    }

    Subtyping matching(store_, Relation::Matching);
    Inference inference(store_, matching, type.inferred);
    inference.infer(pattern, subject, Variance::Covariant);
    if (const auto solution = inference.solvePattern()) {
        if (matching.isSubtype(subject, store_.substitute(pattern, *solution))) {
            known.insert(solution->begin(), solution->end());
            return store_.substitute(type.whenTrue, known);
        }
    }
    if (canMatchLater(type, subject, pattern)) return nullptr;
    return store_.substitute(type.whenFalse, known);
}

// Whether it could fit after all once every T is known
bool TypeOperators::canMatchLater(const ConditionalType& type, const Type* subject, const Type* pattern) {
    Substitution anything;
    bool isGeneric = !subject->freeParameters.empty();
    for (const Type* side : {subject, pattern}) {
        for (const TypeParameter* parameter : side->freeParameters) {
            anything[parameter] = store_.dynamic();
            isGeneric |= !std::ranges::contains(type.inferred, parameter);
        }
    }
    if (!isGeneric) return false;
    Subtyping matching(store_, Relation::Matching);
    return matching.isSubtype(store_.substitute(subject, anything), store_.substitute(pattern, anything));
}

// ─── Text and length ──────────────────────────────────────

const Type* TypeOperators::textCase(TextCase textCase, const Type* text) {
    std::vector<const Type*> results;
    for (const Type* member : membersOf(text)) {
        if (TypeStore::isOpaque(member)) {
            TextCaseType waiting;
            waiting.textCase = textCase;
            waiting.text = member;
            results.push_back(store_.intern(std::move(waiting)));
        } else {
            results.push_back(isText(member) ? templates::changeCase(store_, textCase, member) : member);
        }
    }
    return store_.unionOf(results);
}

const Type* TypeOperators::length(const Type* type) {
    std::vector<const Type*> results;
    for (const Type* member : membersOf(type)) {
        const auto* table = typeAs<TableType>(member);
        const auto* text = typeAs<StringLiteralType>(member);
        if (TypeStore::isOpaque(member)) {
            LengthType waiting;
            waiting.type = member;
            results.push_back(store_.intern(std::move(waiting)));
        } else if (text) {
            results.push_back(store_.numberLiteral(static_cast<double>(utf8::countCharacters(text->value))));
        } else if (table && !table->indexer && isListLike(*table)) {
            results.push_back(store_.numberLiteral(static_cast<double>(table->fields.size())));
        } else {
            results.push_back(member == store_.never() || member == store_.error() ? member : store_.number());
        }
    }
    return store_.unionOf(results);
}

// ─── Bounds ────────────────────────────────────────────────

const Type* TypeOperators::boundOf(const Type* type) {
    switch (type->kind) {
        case TypeKind::Parameter: return typeAs<ParameterType>(type)->parameter->bound;
        case TypeKind::KeyOf: {
            // Every table that fits a type with an indexer only has keys that fit it.
            const Type* object = store_.constraintOf(typeAs<KeyOfType>(type)->object);
            const auto* table = typeAs<TableType>(object);
            return table && table->indexer ? keysOf(table) : nullptr;
        }
        case TypeKind::Access: return boundOfAccess(*typeAs<AccessType>(type));
        case TypeKind::Readonly: {
            const Type* bound = store_.boundOf(typeAs<ReadonlyType>(type)->type);
            return bound ? store_.readonly(bound) : nullptr;
        }
        case TypeKind::Intersection: {
            std::vector<const Type*> bounds;
            for (const Type* part : typeAs<IntersectionType>(type)->members) {
                const Type* bound = TypeStore::isOpaque(part) ? store_.boundOf(part) : part;
                if (bound) bounds.push_back(bound);
            }
            return bounds.empty() ? nullptr : store_.intersection(std::move(bounds));
        }
        case TypeKind::Tuple: return boundOfTuple(*typeAs<TupleType>(type));
        case TypeKind::Mapped: return boundOfMapped(*typeAs<MappedType>(type));
        case TypeKind::Conditional: return boundOfConditional(*typeAs<ConditionalType>(type));
        case TypeKind::TextCase: return store_.string();
        case TypeKind::Length: return store_.number();
        default: return nullptr;
    }
}

const Type* TypeOperators::boundOfAccess(const AccessType& type) {
    const Type* object = store_.expand(type.object);
    if (const auto* mapped = typeAs<MappedType>(object); mapped && !mapped->name) {
        Substitution known{{mapped->key, type.key}};
        if (mapped->member) known[mapped->member] = mapped->source;
        return store_.withNull(store_.substitute(mapped->value, known));
    }
    if (TypeStore::isOpaque(object)) {
        const Type* bound = store_.boundOf(object);
        return bound ? store_.access(bound, type.key, type.isHeld) : nullptr;
    }
    const Type* key = store_.expand(type.key);
    const Type* bound = TypeStore::isOpaque(key) ? store_.boundOf(key) : nullptr;
    if (bound) return store_.access(object, bound, type.isHeld);

    // Whatever the key is, it is in the table, so the value is one of these.
    const TableType* table = outlineOf(object);
    if (!table || (table->mayHaveOtherFields() && object->kind != TypeKind::Instance)) return nullptr;
    std::vector<const Type*> values{store_.null()};
    for (const Field& field : table->fields) values.push_back(field.type);
    if (table->indexer) values.push_back(table->indexer->value);
    return store_.unionOf(values);
}

const Type* TypeOperators::boundOfTuple(const TupleType& type) {
    std::vector<TupleElement> elements = type.elements;
    bool hasList = false;
    for (TupleElement& element : elements) {
        hasList |= element.isSpread;
        const Type* expanded = store_.expand(element.type);
        if (!hasList || !TypeStore::isOpaque(expanded)) continue;
        const Type* bound = store_.boundOf(expanded);
        element.type = bound ? bound : element.isSpread ? store_.list(store_.unknown()) : store_.unknown();
    }
    return store_.tuple(std::move(elements));
}

// What is certain for every T: the fields that its bound has
const Type* TypeOperators::boundOfMapped(const MappedType& type) {
    const Type* source = type.source ? store_.expand(type.source) : nullptr;
    if (!type.member || !source || !TypeStore::isOpaque(source)) return store_.anyTable();
    const auto* bound = typeAs<TableType>(store_.constraintOf(source));
    if (!bound) return nullptr; // could also be a number, which stays as it is
    if (type.name) return store_.anyTable();

    Substitution known{{type.member, type.source}};
    std::vector<Field> fields;
    for (const Field& field : bound->fields) {
        known[type.key] = field.key;
        const Type* value = store_.substitute(type.value, known);
        const bool mayBeMissing = type.optional == Modifier::Add ||
                                  (type.optional == Modifier::Keep && store_.admitsNull(field.type));
        if (type.optional == Modifier::Remove) value = store_.withoutNull(value);
        const bool isReadonly = field.isReadonly || type.readonly == Modifier::Add;
        fields.push_back({field.key, mayBeMissing ? store_.withNull(value) : value, isReadonly});
    }
    std::optional<Indexer> indexer;
    if (bound->indexer) {
        const bool isKnown = !mentions(type.value, type.key) || typeAs<AccessType>(type.value);
        known[type.key] = bound->indexer->key;
        indexer = Indexer{bound->indexer->key, isKnown ? store_.substitute(type.value, known) : store_.unknown(), true};
    }
    return store_.table(std::move(fields), indexer, bound->extent);
}

const Type* TypeOperators::boundOfConditional(const ConditionalType& type) {
    std::vector<const Type*> bounds;
    for (const Type* branch : {type.whenTrue, type.whenFalse}) {
        const bool isMember = type.member && isParameter(branch, type.member);
        if (isMember && type.pattern == store_.null() && branch == type.whenFalse) {
            const Type* bound = store_.boundOf(store_.expand(type.subject));
            if (!bound) return nullptr;
            bounds.push_back(store_.withoutNull(bound));
        } else if (isMember) {
            bounds.push_back(type.subject);
        } else {
            const auto isOwn = [&](const TypeParameter* parameter) {
                return parameter == type.member || std::ranges::contains(type.inferred, parameter);
            };
            if (std::ranges::any_of(branch->freeParameters, isOwn)) {
                const auto* inferred = typeAs<ParameterType>(branch);
                const Type* bound = inferred ? inferred->parameter->bound : nullptr;
                if (!bound || std::ranges::any_of(bound->freeParameters, isOwn)) return nullptr;
                bounds.push_back(bound);
            } else {
                bounds.push_back(branch);
            }
        }
    }
    return store_.unionOf(bounds);
}

}
