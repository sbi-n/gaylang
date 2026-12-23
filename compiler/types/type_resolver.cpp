#include "compiler/types/type_resolver.h"

#include "compiler/types/type_operators.h"

#include <algorithm>
#include <iterator>
#include <ranges>
#include <utility>

namespace gay {

const Type* TypeResolver::resolve(const TypeExpr& node) {
    const Type* type = resolveNode(node);
    if (isDeclaring_) return type;
    runDeferredChecks();
    store_.expand(type);
    return reportProblem(node.span) ? store_.error() : type;
}

void TypeResolver::runDeferredChecks() {
    const auto checks = std::exchange(deferredChecks_, {});
    untilNothingNew([&] {
        for (const DeferredCheck& check : checks) {
            check.run();
            reportProblem(check.span);
        }
    });
}

// In `유형 A<K> = B<K>`, if the K of B is a key, so is the K of A.
void TypeResolver::untilNothingNew(const std::function<void()>& check) {
    do {
        hasNewUses_ = false;
        check();
    } while (hasNewUses_);
}

const Type* TypeResolver::resolveNode(const TypeExpr& node) {
    switch (node.kind) {
        case TypeExprKind::Null: return store_.null();
        case TypeExprKind::Name: return resolveName(as<NameTypeExpr>(node));
        case TypeExprKind::Literal: return resolveLiteral(as<LiteralTypeExpr>(node));
        case TypeExprKind::Template: return resolveTemplate(as<TemplateTypeExpr>(node));
        case TypeExprKind::List: return store_.list(resolveNode(*as<ListTypeExpr>(node).element));
        case TypeExprKind::Tuple: return resolveTuple(as<TupleTypeExpr>(node));
        case TypeExprKind::Table: return resolveTable(as<TableTypeExpr>(node));
        case TypeExprKind::Arrow: return resolveArrow(as<ArrowTypeExpr>(node));
        case TypeExprKind::Intersection: return resolveIntersection(as<IntersectionTypeExpr>(node));
        case TypeExprKind::KeyOf: return store_.keyOf(resolveNode(*as<KeyOfTypeExpr>(node).object));
        case TypeExprKind::Access: return resolveAccess(as<AccessTypeExpr>(node));
        case TypeExprKind::Readonly: return store_.readonly(resolveNode(*as<ReadonlyTypeExpr>(node).type));
        case TypeExprKind::Mapped: return resolveMapped(as<MappedTypeExpr>(node));
        case TypeExprKind::Conditional: return resolveConditional(as<ConditionalTypeExpr>(node));
        case TypeExprKind::Infer: return resolveInferred(as<InferTypeExpr>(node), nullptr);
        case TypeExprKind::TypeOf: return store_.withoutFreshness(typeOfValue_(*as<TypeOfTypeExpr>(node).value));
        case TypeExprKind::Union: {
            std::vector<const Type*> members;
            for (const TypeExprPtr& member : as<UnionTypeExpr>(node).members) members.push_back(resolveNode(*member));
            return store_.unionOf(members);
        }
        case TypeExprKind::Predicate: return store_.boolean();
    }
    return store_.error();
}

const Type* TypeResolver::resolveName(const NameTypeExpr& node) {
    if (!node.symbol || node.symbol->kind == TypeSymbolKind::Unknown) return store_.error();
    if (node.symbol->kind == TypeSymbolKind::Builtin || node.symbol->kind == TypeSymbolKind::Parameter) {
        if (!node.arguments.empty()) report_.error(node.span, "`" + node.name + "` does not take `<...>`");
        if (node.symbol->kind == TypeSymbolKind::Builtin) return node.symbol->type;
        return store_.parameter(node.symbol->parameter.get());
    }
    if (node.symbol->kind == TypeSymbolKind::Class) {
        const ClassInfo* info = node.symbol->classInfo.get();
        const auto arguments = resolveArguments(node, info->parameters);
        if (!arguments) return store_.error();
        checkArgumentsLater(info->parameters, *arguments, node.span);
        return store_.instance(info, *arguments);
    }

    TypeAlias* alias = node.symbol->alias.get();
    if (const auto statement = pending_.find(alias); statement != pending_.end()) resolveAlias(*statement->second);

    const auto visibleCount = static_cast<ptrdiff_t>(alias->parameters.size() - alias->hiddenParameterCount);
    auto arguments = resolveArguments(node, {alias->parameters.begin(), alias->parameters.begin() + visibleCount});
    if (!arguments) return store_.error();
    std::transform(alias->parameters.begin() + visibleCount, alias->parameters.end(), std::back_inserter(*arguments),
                   [&](const TypeParameter* hidden) { return store_.parameter(hidden); });
    checkArgumentsLater(alias->parameters, *arguments, node.span);
    return store_.alias(alias, std::move(*arguments));
}

std::optional<std::vector<const Type*>> TypeResolver::resolveArguments(const NameTypeExpr& node,
                                                                       const std::vector<const TypeParameter*>& parameters) {
    std::vector<const Type*> arguments;
    Substitution known;
    for (size_t i = 0; i < node.arguments.size(); i++) {
        const Type* bound = i < parameters.size() ? parameters[i]->bound : nullptr;
        arguments.push_back(resolveIn(*node.arguments[i], bound ? store_.substitute(bound, known) : nullptr));
        if (i < parameters.size()) known[parameters[i]] = arguments.back();
    }
    if (arguments.size() <= parameters.size() && addDefaults(parameters, arguments)) return arguments;
    report_.error(node.span, "Wrong number of type arguments for `" + node.name + "`: expected " +
                                 expectedCount(parameters) + ", got " + std::to_string(node.arguments.size()));
    return std::nullopt;
}

void TypeResolver::checkArgumentsLater(const std::vector<const TypeParameter*>& parameters,
                                       const std::vector<const Type*>& arguments, Span span) {
    std::vector<const Type*> assumed;
    for (const Type* argument : arguments) assumed.push_back(assume(argument));
    check(span, [this, parameters, assumed, span] {
        Substitution substitution;
        for (size_t i = 0; i < assumed.size(); i++) substitution[parameters[i]] = assumed[i];
        checkTypeArguments(substitution, span);
    });
}

bool TypeResolver::addDefaults(const std::vector<const TypeParameter*>& parameters, std::vector<const Type*>& arguments) {
    Substitution known;
    for (size_t i = 0; i < parameters.size(); i++) {
        if (i == arguments.size()) {
            if (!parameters[i]->fallback) return false;
            arguments.push_back(store_.substitute(parameters[i]->fallback, known));
        }
        known[parameters[i]] = arguments[i];
    }
    return true;
}

std::string TypeResolver::expectedCount(const std::vector<const TypeParameter*>& parameters) {
    const auto required = std::ranges::count_if(parameters, [](const TypeParameter* parameter) { return !parameter->fallback; });
    const std::string count = std::to_string(parameters.size());
    return static_cast<size_t>(required) == parameters.size() ? count : std::to_string(required) + " to " + count;
}

const Type* TypeResolver::resolveLiteral(const LiteralTypeExpr& node) {
    if (const auto* boolean = tryAs<BooleanExpr>(node.value.get())) return store_.booleanLiteral(boolean->value);
    if (const auto* number = tryAs<NumberExpr>(node.value.get())) return store_.numberLiteral(number->value);
    return store_.stringLiteral(as<StringExpr>(*node.value).value);
}

const Type* TypeResolver::resolveTemplate(const TemplateTypeExpr& node) {
    std::vector<const Type*> types;
    for (const TypeExprPtr& part : node.types) {
        types.push_back(resolveIn(*part, store_.string()));
        check(part->span, [this, type = assume(types.back()), span = part->span] { checkTemplatePart(type, span); });
    }
    return store_.templateOf(node.texts, std::move(types));
}

const Type* TypeResolver::resolveTuple(const TupleTypeExpr& node) {
    std::vector<TupleElement> elements;
    for (const TupleTypeExpr::Element& element : node.elements) {
        if (element.isSpread) {
            const Type* type = resolveIn(*element.type, store_.list(store_.unknown(), true));
            elements.push_back({type, true});
            const Span span = element.type->span;
            check(span, [this, assumed = assume(type), span] { checkSpread(assumed, span); });
        } else {
            const Type* type = resolveNode(*element.type);
            elements.push_back({element.isOptional ? store_.withNull(type) : type});
        }
    }
    return store_.tuple(std::move(elements));
}

const Type* TypeResolver::resolveTable(const TableTypeExpr& node) {
    std::vector<Field> fields;
    for (const TableTypeExpr::Field& field : node.fields) {
        const Type* key = store_.stringLiteral(field.name);
        if (std::ranges::contains(fields, key, &Field::key)) {
            report_.error(field.nameSpan, "Duplicate field `" + field.name + "`");
            continue;
        }
        const Type* type = resolveNode(*field.type);
        fields.push_back({key, field.isOptional ? store_.withNull(type) : type, field.isReadonly});
    }

    std::optional<Indexer> indexer;
    for (const TableTypeExpr::Indexer& item : node.indexers) {
        if (indexer) {
            report_.error(item.span, "Only one `[key]: value` is allowed", "combine the key types with `|`");
            break;
        }
        indexer = Indexer{resolveNode(*item.key), resolveNode(*item.value), item.isReadonly};
        checkKey(indexer->key, item.span);
    }
    return store_.table(std::move(fields), indexer);
}

const Type* TypeResolver::resolveArrow(const ArrowTypeExpr& node) {
    Signature signature;
    signature.typeParameters = resolveTypeParameters(node.typeParameters);
    for (const ArrowTypeExpr::Parameter& parameter : node.parameters) {
        if (parameter.isRest) {
            signature.rest = resolveIn(*parameter.type, store_.list(store_.unknown(), true));
            const Span span = parameter.type->span;
            check(span, [this, assumed = assume(signature.rest), span] { checkSpread(assumed, span); });
        } else {
            const Type* type = resolveNode(*parameter.type);
            signature.parameters.push_back(parameter.isOptional ? store_.withNull(type) : type);
        }
    }
    resolveReturnType(*node.result, signature);
    return store_.function(std::move(signature));
}

void TypeResolver::resolveReturnType(const TypeExpr& node, Signature& signature) {
    const auto* predicate = tryAs<PredicateTypeExpr>(&node);
    signature.result = predicate ? store_.boolean() : resolve(node);
    if (!predicate) return;
    const Type* type = resolve(*predicate->type);
    if (predicate->parameter < signature.parameters.size()) {
        signature.predicate = TypePredicate{predicate->parameter, predicate->name, type};
    }
}

// A & B combines the fields of both tables.
const Type* TypeResolver::resolveIntersection(const IntersectionTypeExpr& node) {
    std::vector<const Type*> members;
    for (const TypeExprPtr& member : node.members) members.push_back(resolveNode(*member));
    check(node.span, [this, members, &node] { checkIntersection(members, node); });
    return store_.intersection(std::move(members));
}

const Type* TypeResolver::resolveAccess(const AccessTypeExpr& node) {
    const Type* object = resolveNode(*node.object);
    const Type* key = resolveNode(*node.key);
    const Span span = node.key->span;
    check(span, [this, assumedObject = assume(object), assumedKey = assume(key), span] {
        checkAccess(assumedObject, assumedKey, span);
    });
    // Reading a list can give 보추, but `{ [K 인 키오브 T]: T[K] }` copies what the list holds.
    const auto* parameter = typeAs<ParameterType>(key);
    return store_.access(object, key, parameter && mappedKeys_.contains(parameter->parameter));
}

const Type* TypeResolver::resolveMapped(const MappedTypeExpr& node) {
    const auto modifierOf = [](MappedTypeExpr::Change change) {
        return change == MappedTypeExpr::Change::Add      ? Modifier::Add
               : change == MappedTypeExpr::Change::Remove ? Modifier::Remove
                                                          : Modifier::Keep;
    };
    Mapping mapping;
    mapping.optional = modifierOf(node.optional);
    mapping.readonly = modifierOf(node.readonly);

    // `{ [K 인 키오브 T]: ... }` keeps the modifiers of T, also if the keys come from a `P: 키오브 T`.
    if (const auto* keys = tryAs<KeyOfTypeExpr>(node.key.bound.get())) {
        mapping.source = resolveNode(*keys->object);
        mapping.keys = store_.keyOf(mapping.source);
        if (const auto* parameter = typeAs<ParameterType>(mapping.source)) mapping.member = parameter->parameter;
    } else {
        mapping.keys = resolveNode(*node.key.bound);
        const auto* parameter = typeAs<ParameterType>(mapping.keys);
        const auto* bound = parameter && parameter->parameter->bound ? typeAs<KeyOfType>(parameter->parameter->bound) : nullptr;
        if (bound) mapping.source = bound->object;
    }
    checkKey(mapping.keys, node.key.bound->span);

    TypeParameter* key = node.key.symbol->parameter.get();
    key->bound = mapping.keys;
    mapping.key = key;
    mappedKeys_.insert(key);
    if (node.name) {
        mapping.name = resolveNode(*node.name);
        checkKey(mapping.name, node.name->span);
    }
    mapping.value = resolveNode(*node.value);
    return store_.mapped(mapping);
}

const Type* TypeResolver::resolveConditional(const ConditionalTypeExpr& node) {
    Condition condition;
    condition.subject = resolveNode(*node.subject);
    if (const auto* parameter = typeAs<ParameterType>(condition.subject)) condition.member = parameter->parameter;
    condition.pattern = resolveNode(*node.pattern);
    for (const TypeSymbol* symbol : node.inferred) condition.inferred.push_back(symbol->parameter.get());

    assumptions_.push_back({condition.subject, condition.pattern});
    condition.whenTrue = resolveNode(*node.whenTrue);
    assumptions_.pop_back();
    condition.whenFalse = resolveNode(*node.whenFalse);
    return store_.conditional(std::move(condition));
}

const Type* TypeResolver::resolveInferred(const InferTypeExpr& node, const Type* impliedBound) {
    if (!node.parameter.symbol) return store_.error();
    TypeParameter* parameter = node.parameter.symbol->parameter.get();
    if (node.parameter.bound) {
        parameter->bound = resolveNode(*node.parameter.bound);
    } else if (impliedBound && !parameter->bound) {
        parameter->bound = impliedBound;
    }
    return store_.parameter(parameter);
}

const Type* TypeResolver::resolveIn(const TypeExpr& node, const Type* impliedBound) {
    const auto* inferred = tryAs<InferTypeExpr>(&node);
    return inferred ? resolveInferred(*inferred, impliedBound) : resolveNode(node);
}

const Type* TypeResolver::assume(const Type* type) {
    for (const auto& [subject, pattern] : assumptions_) {
        const Type* both = store_.intersection({subject, pattern});
        if (const auto* parameter = typeAs<ParameterType>(subject)) {
            type = store_.substitute(type, {{parameter->parameter, both}});
        } else if (type == subject) {
            type = both;
        }
    }
    return type;
}

// ─── Checks ────────────────────────────────────────────────

void TypeResolver::checkIntersection(const std::vector<const Type*>& members, const IntersectionTypeExpr& node) {
    if (store_.expand(store_.intersection(members)) != store_.never()) return;

    // No value fits. Finds the first part that does not go together with the ones before it.
    for (size_t count = 2; count <= members.size(); count++) {
        const Type* before = store_.expand(store_.intersection({members.begin(), members.begin() + static_cast<ptrdiff_t>(count) - 1}));
        const Type* added = store_.expand(members[count - 1]);
        if (before == store_.never() || added == store_.never()) return;
        if (store_.expand(store_.intersection({before, added})) != store_.never()) continue;

        const Span span = node.members[count - 1]->span;
        const TableType* left = store_.asTable(before);
        const TableType* right = store_.asTable(added);
        if (!left || !right) {
            const bool areFunctions = before->kind == TypeKind::Function && added->kind == TypeKind::Function;
            report_.error(span, areFunctions ? "`&` cannot combine function types"
                                             : "No value can be both " + store_.quoted(before) + " and " + store_.quoted(added));
            return;
        }
        for (const Field& field : right->fields) {
            const Field* existing = left->findField(field.key);
            if (!existing || subtyping_.isEqual(existing->type, field.type)) continue;
            report_.error(span, "Field `" + nameOfKey(field.key) + "` has different types: " + store_.quoted(existing->type) +
                                    " and " + store_.quoted(field.type));
            return;
        }
        const bool haveIndexers = left->indexer && right->indexer;
        report_.error(span, haveIndexers ? "Only one of the combined types can have `[key]: value`"
                                         : "A tuple cannot get other fields");
        return;
    }
}

void TypeResolver::checkAccess(const Type* object, const Type* key, Span span) {
    for (const Type* member : store_.membersOf(key)) {
        if (hasKey(object, member)) continue;
        const Type* expanded = store_.expand(object);
        const auto* instance = typeAs<InstanceType>(expanded);
        const TableType* table = instance ? store_.outlineOf(*instance) : store_.asTable(expanded);
        std::string hint;
        if (TypeStore::isOpaque(expanded)) {
            const bool isName = member->kind == TypeKind::StringLiteral;
            hint = "it must have this key for every " + store_.quoted(object) +
                   (isName ? ", so add a bound like `{ " + nameOfKey(member) + ": 모름 }`" : "");
        } else if (table && !table->fields.empty()) {
            for (const Field& field : table->fields) hint += (hint.empty() ? "available: `" : ", `") + nameOfKey(field.key) + "`";
        }
        report_.error(span, isUnit(member) ? "No field `" + nameOfKey(member) + "` on " + store_.quoted(object)
                                           : store_.quoted(member) + " is not a key of " + store_.quoted(object),
                      hint);
        return;
    }
}

bool TypeResolver::hasKey(const Type* object, const Type* key) {
    if (key == store_.error() || subtyping_.isSubtype(key, store_.keyOf(object))) return true;
    // `T[게이숫자]` is also fine for a `T: 리드온리 모름[]`, even though a tuple does not have every number as a key.
    return std::ranges::all_of(store_.shapesOf(object), [&](const Type* shape) {
        switch (shape->kind) {
            case TypeKind::Error:
            case TypeKind::Never:
            case TypeKind::Dynamic:
            case TypeKind::DynamicTable: return true;
            case TypeKind::String:
            case TypeKind::StringLiteral:
            case TypeKind::Template: return subtyping_.isSubtype(key, store_.number());
            case TypeKind::Table: {
                const auto& table = *typeAs<TableType>(shape);
                if (table.findField(key) || (table.indexer && subtyping_.isSubtype(key, table.indexer->key))) return true;
                return isListLike(table) && key == store_.number(); // any position of a tuple
            }
            case TypeKind::Instance: {
                const TableType* fields = store_.outlineOf(*typeAs<InstanceType>(shape));
                return !fields || fields->findField(key);
            }
            default: return false;
        }
    });
}

void TypeResolver::checkKey(const Type* key, Span span) {
    markAsKey(key, KeyUse::InType);
    check(span, [this, assumed = assume(key), span] {
        const Type* expanded = store_.expand(assumed);
        const bool isAnything = expanded == store_.dynamic() || expanded == store_.error() || expanded == store_.unknown();
        if (!isAnything && store_.admitsNull(expanded)) report_.error(span, "`보추` cannot be a key");
    });
}

// The type after `...` stands for several others, so it must be a list or a tuple.
void TypeResolver::checkSpread(const Type* type, Span span) {
    if (subtyping_.isSubtype(type, store_.list(store_.unknown(), true))) return;
    const bool isList = std::ranges::all_of(store_.shapesOf(type), [&](const Type* shape) {
        const auto* table = typeAs<TableType>(shape);
        return (table && isListLike(*table)) || shape->kind == TypeKind::Never || shape->kind == TypeKind::Error ||
               shape->kind == TypeKind::Dynamic;
    });
    if (isList) return;
    const bool isOpaque = TypeStore::isOpaque(store_.expand(type));
    report_.error(span, "`...` needs a list or a tuple, got " + store_.quoted(type),
                  isOpaque ? "add a bound: `" + store_.toString(type) + ": 리드온리 모름[]`" : "");
}

void TypeResolver::checkTemplatePart(const Type* type, Span span) {
    const Type* printable = store_.unionOf({store_.string(), store_.number(), store_.boolean(), store_.null()});
    if (type == store_.dynamic() || subtyping_.isSubtype(type, printable)) return;
    const bool isOpaque = TypeStore::isOpaque(store_.expand(type));
    report_.error(span, store_.quoted(type) + " cannot be a part of a text",
                  isOpaque ? "make sure that it is a text or a number: `T: 게이문자열` or `T & 게이문자열`" : "");
}

bool TypeResolver::reportProblem(Span span) {
    const auto problem = store_.takeProblem();
    if (!problem || !problem->type->freeParameters.empty()) return false; // it may well be fine for the T that are used
    if (problem->isCircular) {
        report_.error(span, "The type " + store_.quoted(problem->type) + " needs itself to be computed");
    } else {
        report_.error(span, "The type " + store_.quoted(problem->type) + " is too large, or never ends",
                      "recursion needs a case where it stops");
    }
    return true;
}

// ─── Type parameters ─────────────────────────────────────

void TypeResolver::markAsKey(const Type* type, KeyUse use) {
    std::vector<const Type*> members{type};
    if (const auto* unionType = typeAs<UnionType>(type)) members = unionType->members;
    for (const Type* member : members) {
        const auto* reference = typeAs<ParameterType>(member);
        if (!reference || reference->parameter->origin().keyUse >= use) continue;
        reference->parameter->origin().keyUse = use;
        hasNewUses_ = true;
    }
}

namespace {

// The K in `K` or `K & 게이문자열`
const TypeParameter* parameterIn(const Type* key) {
    if (const auto* reference = typeAs<ParameterType>(key)) return reference->parameter;
    const auto* parts = typeAs<IntersectionType>(key);
    if (!parts) return nullptr;
    const auto found = std::ranges::find(parts->members, TypeKind::Parameter, &Type::kind);
    return found == parts->members.end() ? nullptr : typeAs<ParameterType>(*found)->parameter;
}

}

// `표[k] = v` is only safe if v fits every place that k may stand for. If k has the type K, that is up to the callers.
void TypeResolver::checkWrite(const Type* object, const Type* key, Span span) {
    std::vector<const Type*> known;
    for (const Type* member : store_.membersOf(key)) {
        const TypeParameter* parameter = parameterIn(member);
        if (!TypeStore::isOpaque(member)) {
            known.push_back(member);
        } else if (parameter) {
            std::vector<WrittenPlace>& writes = parameter->origin().writes;
            if (std::ranges::contains(writes, WrittenPlace{object, member})) continue;
            writes.push_back({object, member});
            hasNewUses_ = true;
        } else {
            report_.error(span, store_.quoted(member) + " can stand for several fields, so writing to them is not safe",
                          "use a type parameter for the key: `<K: " + store_.toString(member) + ">`");
        }
    }
    if (known.empty()) return;
    const std::vector<Field> places = subtyping_.placesOf(object, store_.unionOf(known));
    for (const Field& place : places) {
        if (place.isReadonly) {
            report_.error(span, "This writes to `" + nameOfKey(place.key) + "` of " + store_.quoted(object) + ", which is `리드온리`");
            return;
        }
        if (!subtyping_.isEqual(place.type, places.front().type)) {
            report_.error(span, "This writes to one of the fields " + store_.quoted(store_.unionOf(known)) + " of " +
                                    store_.quoted(object) + ", but their types differ",
                          "use one key at a time");
            return;
        }
    }
}

void TypeResolver::checkTypeArguments(const Substitution& substitution, Span span) {
    for (const auto& [parameter, type] : substitution) checkTypeArgument(*parameter, type, substitution, span);
}

void TypeResolver::checkTypeArgument(const TypeParameter& parameter, const Type* type, const Substitution& substitution,
                                     Span span) {
    if (parameter.bound) {
        const Type* bound = store_.substitute(parameter.bound, substitution);
        if (!subtyping_.isSubtype(type, bound)) {
            report_.error(span,
                          store_.quoted(type) + " does not satisfy the bound " + store_.quoted(bound) + " of `" + parameter.name + "`",
                          subtyping_.explain(type, bound));
        }
    }
    Substitution origins;
    for (const auto& [item, argument] : substitution) origins[&item->origin()] = argument;
    for (const auto& [object, key] : std::vector(parameter.origin().writes)) {
        checkWrite(store_.substitute(object, origins), store_.substitute(key, origins), span);
    }
    markAsKey(type, parameter.origin().keyUse);
    if (!subtyping_.fitsKeyUse(parameter, type)) {
        report_.error(span, "`" + parameter.name + "` is used as a table key, so it cannot be " + store_.quoted(type),
                      type == store_.null() ? "" : "it may be `보추`; check `!= 보추` first");
    }
}

// `<T: U, U: T>` means nothing, and finding out what T is would never end.
void TypeResolver::checkBoundCycles(const std::vector<const TypeParameter*>& parameters, Span span) {
    const std::function<bool(const Type*, const TypeParameter*, std::set<const Type*>&)> reaches =
        [&](const Type* type, const TypeParameter* target, std::set<const Type*>& visited) {
            return std::ranges::any_of(store_.membersOf(type), [&](const Type* member) {
                const auto* reference = typeAs<ParameterType>(member);
                if (!reference) return false;
                if (reference->parameter == target) return true;
                const Type* bound = reference->parameter->bound;
                return bound && visited.insert(member).second && reaches(bound, target, visited);
            });
        };
    std::vector<const TypeParameter*> cyclic;
    for (const TypeParameter* parameter : parameters) {
        std::set<const Type*> visited;
        if (parameter->bound && reaches(parameter->bound, parameter, visited)) cyclic.push_back(parameter);
    }
    for (const TypeParameter* parameter : cyclic) {
        report_.error(span, "The bound of `" + parameter->name + "` refers to itself");
        const_cast<TypeParameter*>(parameter)->bound = store_.error();
    }
}

std::vector<const TypeParameter*> TypeResolver::resolveTypeParameters(const std::vector<TypeParameterNode>& nodes) {
    std::vector<const TypeParameter*> parameters;
    for (const TypeParameterNode& node : nodes) {
        TypeParameter* parameter = node.symbol->parameter.get();
        if (node.bound) parameter->bound = resolve(*node.bound);
        parameters.push_back(parameter);
    }
    for (size_t i = 0; i < nodes.size(); i++) {
        if (!nodes[i].fallback) continue;
        TypeParameter* parameter = nodes[i].symbol->parameter.get();
        parameter->fallback = resolve(*nodes[i].fallback);
        const Span span = nodes[i].fallback->span;
        const auto notKnownYet = parameters | std::views::drop(i);
        const bool refersToLater = std::ranges::any_of(notKnownYet, [&](const TypeParameter* later) {
            return std::ranges::contains(parameter->fallback->freeParameters, later);
        });
        if (refersToLater) {
            report_.error(span, "The default of `" + parameter->name + "` can only use the type parameters before it");
            parameter->fallback = store_.error();
        }
        check(span, [this, parameter, span] { checkTypeArgument(*parameter, parameter->fallback, {}, span); });
    }
    if (nodes.empty()) return parameters;
    check(nodes.front().span, [this, parameters, span = nodes.front().span] { checkBoundCycles(parameters, span); });
    if (!isDeclaring_) runDeferredChecks();
    return parameters;
}

// ─── Type declarations ───────────────────────────────────

void TypeResolver::declareTypes(const std::vector<TypeAliasStmt*>& aliases, const std::vector<const TypeParameter*>& enclosing,
                                const std::function<void()>& declareClasses) {
    for (TypeAliasStmt* statement : aliases) {
        TypeAlias& alias = *statement->symbol->alias;
        alias.parameters.clear(); // a lambda body can be checked several times
        for (const TypeParameterNode& node : statement->typeParameters) {
            alias.parameters.push_back(node.symbol->parameter.get());
        }
        alias.parameters.insert(alias.parameters.end(), enclosing.begin(), enclosing.end());
        alias.hiddenParameterCount = enclosing.size();
        pending_[&alias] = statement;
    }
    const bool wasDeclaring = std::exchange(isDeclaring_, true);
    declareClasses();
    for (TypeAliasStmt* statement : aliases) resolveAlias(*statement);
    isDeclaring_ = wasDeclaring;
    checkRecursion(aliases);
    runDeferredChecks();
}

void TypeResolver::resolveAlias(TypeAliasStmt& statement) {
    TypeAlias& alias = *statement.symbol->alias;
    if (!pending_.erase(&alias)) return;

    const auto outerAssumptions = std::exchange(assumptions_, {});
    resolveTypeParameters(statement.typeParameters);
    alias.body = resolve(*statement.definition);
    assumptions_ = outerAssumptions;
}

// `유형 A = A | 보추` means nothing, and `유형 F<T> = F<T[]>` never ends.
void TypeResolver::checkRecursion(const std::vector<TypeAliasStmt*>& statements) {
    const auto earlier = store_.takeProblem();
    for (TypeAliasStmt* statement : statements) {
        TypeAlias& alias = *statement->symbol->alias;
        std::vector<const Type*> arguments;
        for (const TypeParameter* parameter : alias.parameters) arguments.push_back(store_.parameter(parameter));
        store_.expand(store_.alias(&alias, arguments));
        const auto problem = store_.takeProblem();
        if (!problem) continue;
        if (problem->isCircular) {
            report_.error(statement->nameSpan, "Type `" + alias.name + "` refers directly to itself",
                          "recursion is only possible inside a table or function type");
        } else {
            report_.error(statement->nameSpan, "Type `" + alias.name + "` is too large, or never ends",
                          "recursion needs a case where it stops");
        }
        alias.body = store_.error();
        store_.forgetProblems();
        // Its parts would only fail for the same reason.
        const Span own = statement->definition->span;
        std::erase_if(deferredChecks_, [&](const DeferredCheck& check) {
            return check.span.begin >= own.begin && check.span.end <= own.end;
        });
    }
    store_.setProblem(earlier);
}

}
