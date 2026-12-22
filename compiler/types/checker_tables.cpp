#include "compiler/types/checker.h"
#include "compiler/types/type_operators.h"

#include <algorithm>
#include <set>
#include <utility>

namespace gay {

// ─── Table literals ────────────────────────────────────

void TypeChecker::checkDuplicateFields(const TableExpr& table) {
    std::set<std::string> names;
    for (const TableExpr::Item& item : table.items) {
        if (item.kind == TableExpr::ItemKind::Named && !names.insert(item.name).second) {
            report_.error(item.keySpan, "Duplicate field `" + item.name + "`");
        }
    }
}

const Type* TypeChecker::checkTable(TableExpr& table, const Type* expected) {
    checkDuplicateFields(table);
    std::vector<const Type*> candidates;
    if (expected) {
        candidates = store_.shapesOf(expected);
    }
    if (std::ranges::any_of(candidates, [](const Type* type) { return type->kind == TypeKind::Table; })) {
        const TableType* shape = chooseShape(table, candidates);
        if (shape) return checkTableAgainst(table, expected, *shape);
        report_.error(table.span, "This table matches no variant of " + quoted(expected));
        for (TableExpr::Item& item : table.items) {
            if (!needsContext(*item.value)) checkExpression(*item.value);
        }
        return store_.error();
    }
    const bool isDynamic = std::ranges::any_of(candidates, [](const Type* type) {
        return type->kind == TypeKind::Dynamic || type->kind == TypeKind::DynamicTable;
    });
    return isDynamic ? checkDynamicTable(table) : inferTable(table);
}

const Type* TypeChecker::checkDynamicTable(TableExpr& table) {
    for (TableExpr::Item& item : table.items) {
        if (item.key) checkAgainst(*item.key, store_.dynamic());
        const auto* method = tryAs<FunctionExpr>(item.value.get());
        if (method && method->function->hasSelf()) {
            const Type* type = checkFunction(*method->function, nullptr, store_.dynamicTable(), &flow());
            item.value->guard = nullptr;
            item.value->type = type;
            requireAssignable(*item.value, type, store_.dynamic());
        } else {
            checkAgainst(*item.value, store_.dynamic());
        }
    }
    return store_.dynamicTable();
}

// Decides from the outline alone whether the literal can have this type. Details are reported after choosing.
bool TypeChecker::canMatchShape(const TableExpr& table, const TableType& shape, int depth) {
    std::set<const Type*> names;
    double nextIndex = 0;
    for (const TableExpr::Item& item : table.items) {
        const Type* key = nullptr;
        if (item.kind == TableExpr::ItemKind::Named) key = store_.stringLiteral(item.name);
        if (item.kind == TableExpr::ItemKind::Positional) key = store_.numberLiteral(nextIndex++);
        names.insert(key);

        const Field* field = key ? shape.findField(key) : nullptr;
        const bool isCovered = shape.indexer && (!key || subtyping_.isSubtype(key, shape.indexer->key));
        if (!field && !isCovered) return false;
        const Type* wanted = field ? field->type : store_.withNull(shape.indexer->value);
        if (!canHold(wanted, *item.value, depth)) return false;
    }
    return std::ranges::all_of(shape.fields, [&](const Field& field) {
        return names.contains(field.key) || store_.admitsNull(field.type);
    });
}

// False if it is clear without checking the expression that it does not fit
bool TypeChecker::canHold(const Type* wanted, const Expr& value, int depth) {
    constexpr int MaxDepth = 3; // shapes rarely differ only further inside
    const std::vector<const Type*> shapes = store_.shapesOf(wanted);
    const bool isOpen = std::ranges::any_of(shapes, [](const Type* shape) {
        return shape->kind == TypeKind::Unknown || shape->kind == TypeKind::Dynamic || shape->kind == TypeKind::Error;
    });
    if (isOpen) return true;

    const auto accepts = [&](const Type* type) { return subtyping_.isSubtype(type, wanted); };
    switch (value.kind) {
        case ExprKind::String: return accepts(store_.stringLiteral(as<StringExpr>(value).value));
        case ExprKind::Number: return accepts(store_.numberLiteral(as<NumberExpr>(value).value));
        case ExprKind::Boolean: return accepts(store_.booleanLiteral(as<BooleanExpr>(value).value));
        case ExprKind::Null: return accepts(store_.null());
        case ExprKind::Template:
            return accepts(store_.string()) || std::ranges::any_of(shapes, [](const Type* shape) {
                return shape->kind == TypeKind::Template || shape->kind == TypeKind::StringLiteral;
            });
        case ExprKind::Table:
            return std::ranges::any_of(shapes, [&](const Type* shape) {
                const auto* table = typeAs<TableType>(shape);
                return shape->kind == TypeKind::DynamicTable ||
                       (table && (depth >= MaxDepth || canMatchShape(as<TableExpr>(value), *table, depth + 1)));
            });
        case ExprKind::Name: {
            const Symbol* symbol = as<NameExpr>(value).symbol;
            const Type* known = symbol ? flow().find({symbol, {}}) : nullptr;
            if (!known && symbol) known = symbol->type;
            return !known || subtyping_.overlaps(known, wanted);
        }
        default: return true;
    }
}

const TableType* TypeChecker::chooseShape(TableExpr& table, const std::vector<const Type*>& candidates) {
    std::vector<const TableType*> shapes;
    for (const Type* candidate : candidates) {
        if (const auto* shape = typeAs<TableType>(candidate)) shapes.push_back(shape);
    }
    if (shapes.size() == 1) return shapes.front();

    std::vector<const TableType*> matching;
    for (const TableType* shape : shapes) {
        if (canMatchShape(table, *shape)) matching.push_back(shape);
    }
    if (matching.size() == 1) return matching.front();

    // If the outline is not enough, tries them one by one.
    for (const TableType* shape : matching) {
        const FlowState before = flow();
        const Speculation speculation(*this);
        checkTableAgainst(table, shape, *shape);
        flow() = before;
        if (!speculation.foundErrors()) return shape;
    }
    if (!matching.empty()) return matching.front();

    // If `종류: "원"` fits and another field is wrong, choosing that shape makes it possible to say which one.
    for (const TableType* shape : shapes) {
        const bool matchesTag = std::ranges::any_of(table.items, [&](const TableExpr::Item& item) {
            const auto* text = tryAs<StringExpr>(item.value.get());
            const bool isTag = text && item.kind == TableExpr::ItemKind::Named;
            const Field* field = isTag ? shape->findField(store_.stringLiteral(item.name)) : nullptr;
            const auto* tag = field ? typeAs<StringLiteralType>(store_.expand(field->type)) : nullptr;
            return tag && tag->value == text->value;
        });
        if (matchesTag) return shape;
    }
    return nullptr;
}

const Type* TypeChecker::checkTableAgainst(TableExpr& table, const Type* expected, const TableType& shape) {
    double nextIndex = 0;
    std::set<const Type*> names;
    for (TableExpr::Item& item : table.items) {
        const Type* key = nullptr;
        switch (item.kind) {
            case TableExpr::ItemKind::Named: key = store_.stringLiteral(item.name); break;
            case TableExpr::ItemKind::Positional: key = store_.numberLiteral(nextIndex++); break;
            case TableExpr::ItemKind::Computed:
                key = checkExpression(*item.key, shape.indexer ? shape.indexer->key : nullptr);
                break;
        }
        names.insert(key);

        const auto access = accessTable(shape, key, item.key.get());
        if (!access) {
            const Type* shapeType = store_.expand(expected) == &shape ? expected : &shape;
            reportMissingKey(shapeType, shape, key, item.keySpan);
            if (!needsContext(*item.value)) checkExpression(*item.value);
            continue;
        }
        const Type* actual = checkExpression(*item.value, access->writes.front());
        requireAll(*item.value, actual, access->writes);
    }

    std::string missing;
    for (const Field& field : shape.fields) {
        if (names.contains(field.key) || store_.admitsNull(field.type)) continue;
        missing += (missing.empty() ? "`" : ", `") + nameOfKey(field.key) + "`";
    }
    if (!missing.empty()) report_.error(table.span, "Missing fields: " + missing, "expected " + quoted(expected));
    return &shape;
}

const Type* TypeChecker::inferTable(TableExpr& table) {
    if (hasMethods(table)) return inferTableWithSelf(table);

    std::vector<const Type*> values;
    for (TableExpr::Item& item : table.items) values.push_back(inferItem(item, nullptr));
    return buildTable(table, values, Extent::Fresh);
}

const Type* TypeChecker::inferItem(TableExpr::Item& item, const Type* self) {
    if (item.key) checkExpression(*item.key);
    Expr& value = *item.value;
    if (auto* function = tryAs<FunctionExpr>(&value); function && self) {
        value.guard = nullptr;
        value.type = checkFunction(*function->function, nullptr, self, &flow());
        return store_.withoutInferredPredicates(value.type);
    }
    const auto* nested = tryAs<TableExpr>(&value);
    if (nested && nested->items.empty() && item.kind == TableExpr::ItemKind::Named) {
        report_.error(value.span, "Cannot infer what this empty table will hold", "add a type to the outer variable");
        value.type = store_.error();
        return value.type;
    }
    return storedType(value, checkExpression(value));
}

const Type* TypeChecker::checkReadonly(ReadonlyExpr& expression) {
    return store_.readonly(constantType(*expression.operand));
}

// `리드온리 ["위", "아래"]` is the tuple `리드온리 ["위", "아래"]` instead of a 게이문자열[].
const Type* TypeChecker::constantType(Expr& value) {
    auto* table = tryAs<TableExpr>(&value);
    const auto isComputed = [](const TableExpr::Item& item) { return item.kind == TableExpr::ItemKind::Computed; };
    if (!table || hasMethods(*table) || std::ranges::any_of(table->items, isComputed)) {
        return store_.withoutFreshness(checkExpression(value));
    }
    checkDuplicateFields(*table);
    std::vector<Field> fields;
    double nextIndex = 0;
    for (TableExpr::Item& item : table->items) {
        const bool isNamed = item.kind == TableExpr::ItemKind::Named;
        const Type* key = isNamed ? store_.stringLiteral(item.name) : store_.numberLiteral(nextIndex++);
        const Type* type = constantType(*item.value);
        if (!std::ranges::contains(fields, key, &Field::key)) fields.push_back({key, type, true});
    }
    value.guard = nullptr;
    value.type = store_.table(std::move(fields), std::nullopt, Extent::Closed);
    return value.type;
}

// The type of `나` is this table itself, so it is recursive. The return types of methods can depend on each other,
// so this starts without them and checks the bodies again until nothing changes.
const Type* TypeChecker::inferTableWithSelf(TableExpr& table) {
    TypeAlias* alias = store_.newAlias("나");
    alias->parameters = context_->typeParameters;
    alias->hiddenParameterCount = alias->parameters.size();
    alias->isUnderConstruction = true;
    std::vector<const Type*> arguments;
    for (const TypeParameter* parameter : context_->typeParameters) arguments.push_back(store_.parameter(parameter));
    const Type* self = store_.alias(alias, arguments);

    const auto isMethod = [](const TableExpr::Item& item) { return item.value->kind == ExprKind::Function; };
    std::vector<const Type*> values(table.items.size(), store_.error());
    for (size_t i = 0; i < table.items.size(); i++) {
        if (!isMethod(table.items[i])) values[i] = inferItem(table.items[i], nullptr);
    }
    alias->body = buildTable(table, values, Extent::Open);

    const int outerEnvironment = context_->environment;
    const auto inferMethods = [&] {
        context_->environment = environmentCount_++; // `나` has a new meaning, so earlier answers are invalid
        for (size_t i = 0; i < table.items.size(); i++) {
            if (!isMethod(table.items[i])) continue;
            values[i] = inferItem(table.items[i], self);
            alias->body = buildTable(table, values, Extent::Open);
        }
    };
    const auto isSame = [&](const Type* left, const Type* right) { return store_.isSameShape(left, right); };
    bool isSettled = false;
    for (size_t round = 0; round <= table.items.size() && !isSettled; round++) {
        const Speculation speculation(*this);
        const std::vector<const Type*> previous = values;
        inferMethods();
        isSettled = std::ranges::equal(values, previous, isSame);
    }
    inferMethods();
    context_->environment = outerEnvironment;
    alias->isUnderConstruction = false;

    for (size_t i = 0; i < table.items.size(); i++) {
        const auto* function = typeAs<FunctionType>(values[i]);
        if (!isMethod(table.items[i]) || !function || report_.diagnostics().hasErrors()) continue;
        const auto& node = *as<FunctionExpr>(*table.items[i].value).function;
        // If every call returns a table that is one level deeper, the type grows forever.
        const bool isGrowing = !isSettled && !node.returnAnnotation;
        if (function->result == store_.error() || isGrowing) {
            report_.error(table.items[i].keySpan, "Cannot infer the return type of methods that call each other",
                          "add a return type");
        }
    }
    return buildTable(table, values, Extent::Fresh);
}

const Type* TypeChecker::buildTable(const TableExpr& table, const std::vector<const Type*>& values, Extent extent) {
    std::vector<Field> fields;
    std::vector<const Type*> keys;
    std::vector<const Type*> elements;
    for (size_t i = 0; i < table.items.size(); i++) {
        const TableExpr::Item& item = table.items[i];
        if (item.kind == TableExpr::ItemKind::Named) {
            const Type* key = store_.stringLiteral(item.name);
            if (!std::ranges::contains(fields, key, &Field::key)) fields.push_back({key, values[i]});
            continue;
        }
        keys.push_back(item.key ? store_.widenLiterals(item.key->type) : store_.number());
        elements.push_back(values[i]);
    }

    std::optional<Indexer> indexer;
    if (!keys.empty()) {
        const Type* key = store_.unionOf(keys);
        // If a named field can also be read through [key], they are merged.
        const bool isMixed = std::ranges::any_of(fields, [&](const Field& field) { return mayBeKey(key, field.key); });
        if (isMixed) {
            key = store_.unionOf({key, store_.string()});
            for (const Field& field : fields) elements.push_back(field.type);
            fields.clear();
        }
        const Type* expanded = store_.expand(key);
        if (expanded != store_.dynamic() && expanded != store_.error() && store_.admitsNull(key)) {
            report_.error(table.span, "`보추` cannot be a key, the key type is " + quoted(key));
        }
        typeResolver_.markAsKey(key, KeyUse::AsValue);
        indexer = Indexer{key, store_.unionOf(elements)};
    }
    return store_.table(std::move(fields), indexer, extent);
}

// ─── Field access ───────────────────────────────────────

// Whether a key of this type can be that name at run time
bool TypeChecker::mayBeKey(const Type* key, const Type* name) {
    return subtyping_.overlaps(key, name);
}

std::optional<TypeChecker::Access> TypeChecker::accessTable(const TableType& table, const Type* key, Expr* keyExpression) {
    std::vector<const Type*> reads;
    Access access;
    const auto add = [&](const Type* type, bool isReadonly) {
        reads.push_back(type);
        if (!std::ranges::contains(access.writes, type)) access.writes.push_back(type);
        if (isReadonly) access.obstacle = "This is `리드온리`, so it cannot be changed";
    };

    // A key that is only known at run time is checked before it is used.
    if (store_.expand(key) == store_.dynamic() && table.indexer) {
        if (!subtyping_.isRuntimeCheckable(table.indexer->key)) return std::nullopt;
        if (keyExpression && store_.expand(table.indexer->key) != store_.dynamic()) {
            // In a union of tables, the key has to fit every variant.
            const Type* other = keyExpression->guard;
            const Type* accepted = other ? subtyping_.intersect(other, table.indexer->key) : table.indexer->key;
            if (accepted == store_.never()) return std::nullopt;
            keyExpression->guard = accepted;
        }
        key = table.indexer->key;
    }

    for (const Type* member : store_.membersOf(key)) {
        if (member->kind == TypeKind::Error) return Access{store_.error(), {store_.error()}};
        if (member->kind == TypeKind::Never) return Access{store_.never(), {store_.unknown()}};
        if (const Field* field = table.findField(member)) {
            add(field->type, field->isReadonly);
            continue;
        }
        const bool mayBeNull = member->kind == TypeKind::Null || member->kind == TypeKind::Unknown;
        if (mayBeNull || !table.indexer || !subtyping_.isSubtype(member, table.indexer->key)) return std::nullopt;
        typeResolver_.markAsKey(member, KeyUse::AsValue);
        add(store_.withNull(table.indexer->value), table.indexer->isReadonly);
        if (isUnit(member)) continue; // a field with this name was already found above
        for (const Field& field : table.fields) {
            if (mayBeKey(member, field.key)) add(field.type, field.isReadonly);
        }
    }
    access.read = store_.unionOf(reads);
    return access;
}

void TypeChecker::reportMissingKey(const Type* object, const TableType& table, const Type* key, Span span) {
    const auto* literal = typeAs<StringLiteralType>(store_.expand(key));
    if (!literal && isListLike(table) && store_.expand(key)->kind == TypeKind::NumberLiteral) {
        report_.error(span, quoted(object) + " has no element " + quoted(key), "positions start at 0");
        return;
    }
    if (!literal) {
        std::string hint;
        if (table.indexer && store_.admitsNull(key)) hint = "the key may be `보추`; check `!= 보추` first";
        if (table.indexer && key == store_.unknown()) hint = "check the key first, for example `type(key) == \"게이문자열\"`";
        if (!table.indexer) hint = "to use any key, annotate the variable: `{ [게이문자열]: ValueType }`";
        if (TypeStore::isOpaque(store_.expand(key))) hint = "it must be a key of the table: `K: 키오브 T`";
        report_.error(span, "Cannot use a " + quoted(key) + " key on " + quoted(object), hint);
        return;
    }
    std::string names;
    for (const Field& field : table.fields) names += (names.empty() ? "`" : ", `") + nameOfKey(field.key) + "`";
    std::string hint;
    if (!names.empty()) {
        hint = "available: " + names + "; to add fields freely, annotate the variable as " + quoted(store_.dynamicTable());
    }
    report_.error(span, "No field `" + literal->value + "` on " + quoted(object), hint);
}

void TypeChecker::reportStringField(const Type* object, Span span) {
    const bool isAlwaysString = std::ranges::all_of(store_.shapesOf(object), [&](const Type* shape) {
        return subtyping_.isSubtype(shape, store_.string());
    });
    if (!isAlwaysString) {
        report_.error(span, "Cannot access a field of a value that may be a string: " + quoted(object),
                      "check its type first, for example `type(e) == \"게이블\"`");
        return;
    }
    report_.error(span, "Strings have no fields", "`x[0]` is a character of the string, `len(x)` is its length");
}

std::optional<TypeChecker::Access> TypeChecker::accessMembers(const Type* object, const Type* key, Expr* keyExpression,
                                                              Span span, Usage usage) {
    std::vector<const Type*> reads;
    Access result;
    const std::vector<const Type*> shapes = store_.shapesOf(object);
    const auto add = [&](const Access& access) {
        reads.push_back(access.read);
        result.writes.insert(result.writes.end(), access.writes.begin(), access.writes.end());
        if (!access.obstacle.empty()) result.obstacle = access.obstacle;
    };
    for (const Type* type : shapes) {
        switch (type->kind) {
            case TypeKind::Error: return Access{type, {type}};
            case TypeKind::Never: continue;
            case TypeKind::Dynamic:
            case TypeKind::DynamicTable:
                if (!requireAssignable(span, key, store_.dynamic())) return std::nullopt;
                reads.push_back(store_.dynamic());
                result.writes.push_back(store_.dynamic());
                continue;
            case TypeKind::Table: {
                const auto& table = *typeAs<TableType>(type);
                const auto access = accessTable(table, key, keyExpression);
                if (!access) {
                    if (shapes.size() > 1 && store_.expand(key)->kind == TypeKind::StringLiteral) {
                        report_.error(span, "Field `" + typeAs<StringLiteralType>(store_.expand(key))->value +
                                                "` does not exist on every variant: " + quoted(type),
                                      "narrow it with `만약` first");
                    } else {
                        reportMissingKey(object, table, key, span);
                    }
                    return std::nullopt;
                }
                add(*access);
                continue;
            }
            case TypeKind::Instance: {
                const auto& instance = *typeAs<InstanceType>(type);
                std::optional<Access> access;
                if (!keyExpression) {
                    access = accessObject(instance, typeAs<StringLiteralType>(key)->value, span, usage);
                } else if (const TableType* fields = store_.outlineOf(instance)) {
                    access = accessTable(*fields, key, keyExpression);
                    if (!access) report_.error(span, quoted(key) + " is not the name of a field of " + quoted(type));
                } else {
                    report_.error(span, "The fields of " + quoted(type) + " are not known yet", "add a type to each of them");
                }
                if (!access) return std::nullopt;
                add(*access);
                continue;
            }
            case TypeKind::Null:
                report_.error(span, "Cannot access a field of a value that may be `보추`: " + quoted(object),
                              "check `!= 보추` first");
                return std::nullopt;
            case TypeKind::String:
            case TypeKind::StringLiteral:
            case TypeKind::Template:
                if (!keyExpression) {
                    reportStringField(object, span);
                    return std::nullopt;
                }
                if (!requireAssignable(*keyExpression, key, store_.number())) return std::nullopt;
                reads.push_back(store_.withNull(store_.string()));
                result.obstacle = "The characters of a string cannot be changed";
                result.hint = "build a new string";
                continue;
            default:
                report_.error(span, "This type has no fields: " + quoted(object),
                              type->kind == TypeKind::Unknown ? "its contents are unknown; add a type where the value comes from"
                                                              : "");
                return std::nullopt;
        }
    }
    if (reads.empty()) return Access{store_.never(), {store_.unknown()}};
    result.read = store_.unionOf(reads);
    return result;
}

std::optional<TypeChecker::Access> TypeChecker::accessField(const Type* object, const std::string& name, Span span,
                                                            Usage usage) {
    return accessMembers(object, store_.stringLiteral(name), nullptr, span, usage);
}

std::optional<TypeChecker::Access> TypeChecker::accessKey(const Type* object, Expr& key, Span span) {
    const Type* keyType = checkExpression(key);
    if (auto access = accessGeneric(object, keyType)) return access;
    return accessMembers(object, keyType, &key, span);
}

// `표[k]` with a `K: 키오브 T` has the type T[K].
std::optional<TypeChecker::Access> TypeChecker::accessGeneric(const Type* object, const Type* key) {
    const bool isGeneric = std::ranges::any_of(store_.membersOf(key), TypeStore::isOpaque);
    if (!isGeneric || !subtyping_.isSubtype(key, store_.keyOf(object))) return std::nullopt;
    const Type* place = store_.access(object, key);
    const bool isKnown = std::ranges::none_of(store_.membersOf(place), [](const Type* member) {
        return member->kind == TypeKind::Access;
    });
    if (isKnown) return std::nullopt; // like in a `{ [K]: 게이숫자 }`
    return Access{.read = place, .writes = {place}, .isGeneric = true};
}

std::optional<TypeChecker::Access> TypeChecker::accessTarget(Expr& target) {
    std::optional<Access> access;
    if (auto* member = tryAs<MemberExpr>(&target)) {
        if (classNamedBy(*member->object)) {
            report_.error(target.span, "What belongs to a `게익체` itself cannot be changed");
            return std::nullopt;
        }
        const Type* object = checkMemberObject(*member, true);
        if (isLibrary(*member->object) && !member->symbol) return std::nullopt; // already reported by the Resolver
        access = accessField(object, member->name, member->nameSpan);
        if (access && ownFieldOf(target)) access->obstacle.clear(); // a constructor can also set what is 리드온리
    } else {
        auto& index = as<IndexExpr>(target);
        const Type* object = checkExpression(*index.object);
        access = accessKey(object, *index.key, index.key->span);
        if (access && access->isGeneric) typeResolver_.checkWrite(object, index.key->type, target.span);
    }
    if (access && !access->obstacle.empty()) {
        report_.error(target.span, access->obstacle, access->hint);
        return std::nullopt;
    }
    return access;
}

}
