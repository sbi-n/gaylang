#include "compiler/types/checker.h"
#include "compiler/types/type_operators.h"

#include <algorithm>
#include <utility>

namespace gay {

namespace {

// What the function wants at this position. Empty if it takes no argument there, or if `...P` hides what it is.
const Type* parameterAt(const Signature& signature, size_t index) {
    if (index < signature.parameters.size()) return signature.parameters[index];
    const auto* list = signature.rest ? typeAs<TableType>(signature.rest) : nullptr;
    return list && list->indexer ? list->indexer->value : nullptr;
}

}

void TypeChecker::finishCall(const Type* result, bool isHarmless) {
    if (!isHarmless) {
        callCount_++;
        flow().forgetAfterCall();
    }
    if (result == store_.never()) flow().isReachable = false;
}

const Type* TypeChecker::checkCall(CallExpr& call, const Type* expected) {
    const auto* name = tryAs<NameExpr>(call.callee.get());
    const auto* member = tryAs<MemberExpr>(call.callee.get());
    const ClassInfo* owner = member ? classNamedBy(*member->object) : nullptr;
    if (const ClassInfo* parent = parentFilledBy(call)) return checkParentConstructor(call, *parent);
    const Type* callee = checkExpression(*call.callee);
    const Symbol* symbol = name ? name->symbol : member ? member->symbol : nullptr;
    const bool isBuiltin = symbol && symbol->kind == SymbolKind::Builtin;
    if (isBuiltin && symbol->builtin == Builtin::Len) return checkLength(call);
    if (member && !isBuiltin && !owner && isMissingSelf(*member, callee, call)) {
        for (const ExprPtr& argument : call.arguments) {
            if (!needsContext(*argument)) checkExpression(*argument);
        }
        report_.error(call.span, "Method `" + member->name + "` is called without its table",
                      "call it with `:` instead of `.`: `:" + member->name + "(...)`");
        return store_.error();
    }
    return checkCallee(callee, {call.span, call.callee->span, nullptr, call.arguments, call.typeArguments, expected, call.facts,
                                isBuiltin ? symbol : nullptr});
}

// Whether `.` was used instead of `:`, as in `통장.입금(500)`: an argument is missing, and the table fits the first one.
bool TypeChecker::isMissingSelf(const MemberExpr& callee, const Type* type, const CallExpr& call) {
    const auto* function = typeAs<FunctionType>(store_.expand(type));
    if (!function || function->parameters.size() <= call.arguments.size()) return false;
    const Type* last = function->parameters[call.arguments.size()];
    const Type* self = store_.expand(function->parameters.front());
    return !store_.admitsNull(last) && self->kind == TypeKind::Table &&
           subtyping_.isSubtype(callee.object->type, self);
}

const Type* TypeChecker::checkMethodCall(MethodCallExpr& call, const Type* expected) {
    const ClassInfo* owner = classNamedBy(*call.object);
    if (owner) {
        report_.error(call.nameSpan, "`" + owner->name + "` is a `게익체` and not an object",
                      "create an object with `" + owner->name + "(...)`, or write `.` to call a function without `나`");
    }
    const Type* object = owner ? store_.error() : checkExpression(*call.object);
    const bool isUnknown = owner || isLibrary(*call.object);
    const auto access = isUnknown ? std::nullopt : accessField(object, call.name, call.nameSpan, Usage::Method);
    if (!access) {
        for (const ExprPtr& argument : call.arguments) checkExpression(*argument);
        return store_.error();
    }
    return checkCallee(methodTypeOf(call, object, access->read),
                       {call.span, call.nameSpan, object, call.arguments, call.typeArguments, expected, call.facts});
}

const Type* TypeChecker::methodTypeOf(const MethodCallExpr& call, const Type* object, const Type* read) {
    // `만약 (버튼.누름 != 보추) { 버튼:누름() }`
    if (auto reference = referenceOf(*call.object)) {
        reference->steps.push_back({PathStep::Kind::Field, call.name});
        if (const Type* known = flow().find(*reference)) return known;
    }
    const Type* combined = combineMethods(object, call.name);
    return combined ? combined : read;
}

// In a union like `원 | 네모`, every variant can have its own method that takes itself.
const Type* TypeChecker::combineMethods(const Type* object, const std::string& name) {
    const std::vector<const Type*> variants = store_.membersOf(object);
    if (variants.size() < 2) return nullptr;

    std::vector<Signature> methods;
    for (const Type* variant : variants) {
        const Type* found = methodOf(store_.constraintOf(variant), name);
        const auto* method = found ? typeAs<FunctionType>(store_.expand(found)) : nullptr;
        if (!method || method->parameters.empty() || !method->typeParameters.empty()) return nullptr;
        if (!subtyping_.isSubtype(variant, method->parameters.front())) return nullptr;
        methods.push_back(*method);
        methods.back().parameters.front() = object;
    }
    return combineFunctions(methods);
}

// If it is not known which of these functions is called, the arguments must fit all of them.
const Type* TypeChecker::combineFunctions(const std::vector<Signature>& functions) {
    Signature combined;
    std::vector<const Type*> results;
    for (const Signature& function : functions) {
        if (!function.typeParameters.empty() || function.rest) return nullptr;
        for (size_t i = 0; i < function.parameters.size(); i++) {
            const Type* parameter = function.parameters[i];
            if (i == combined.parameters.size()) {
                combined.parameters.push_back(parameter);
                continue;
            }
            parameter = subtyping_.intersect(combined.parameters[i], parameter);
            if (parameter == store_.never()) return nullptr;
            combined.parameters[i] = parameter;
        }
        results.push_back(function.result);
    }
    combined.result = store_.unionOf(results);
    return store_.function(std::move(combined));
}

const Type* TypeChecker::checkCallee(const Type* callee, const Call& call) {
    call.facts = {};
    const Type* target = store_.constraintOf(callee);
    if (const auto* choices = typeAs<UnionType>(target)) {
        std::vector<Signature> functions;
        for (const Type* choice : choices->members) {
            if (const auto* function = typeAs<FunctionType>(store_.constraintOf(choice))) functions.push_back(*function);
        }
        const Type* combined = functions.size() == choices->members.size() ? combineFunctions(functions) : nullptr;
        if (combined) target = combined;
    }

    const Type* result = store_.error();
    if (target->kind == TypeKind::Dynamic) {
        call.facts.isDynamic = true;
        result = checkDynamicCall(call);
    } else if (const auto* function = typeAs<FunctionType>(target)) {
        result = checkArguments(*function, call);
    } else {
        for (const ExprPtr& argument : call.arguments) checkExpression(*argument);
        if (target->kind != TypeKind::Error && target->kind != TypeKind::Never) {
            const bool isMaybeNull = store_.admitsNull(target) && target->kind != TypeKind::Unknown;
            report_.error(call.calleeSpan, "This type cannot be called: " + quoted(callee),
                          isMaybeNull ? "it may be `보추`; check `!= 보추` first" : "");
        }
    }
    finishCall(result, call.builtin && call.builtin->isHarmless);
    return result;
}

bool TypeChecker::isLibrary(const Expr& expression) {
    const auto* name = tryAs<NameExpr>(&expression);
    return name && name->symbol && name->symbol->members;
}

// `len` compiles to an instruction that checks its argument at run time, so an `아무거나` needs no other check.
const Type* TypeChecker::checkLength(CallExpr& call) {
    std::vector<const Type*> types;
    for (const ExprPtr& argument : call.arguments) types.push_back(checkExpression(*argument));
    if (types.size() != 1 || !call.typeArguments.empty()) {
        report_.error(call.span, "`len` needs one argument, got " + std::to_string(types.size()));
        return store_.error();
    }
    const bool hasLength = std::ranges::all_of(store_.shapesOf(types.front()), [&](const Type* type) {
        return type == store_.dynamic() || type == store_.error() || type->kind == TypeKind::Table ||
               type == store_.dynamicTable() || subtyping_.isSubtype(type, store_.string());
    });
    if (!hasLength) {
        report_.error(call.arguments.front()->span, "`len` needs a string or a table, got " + quoted(types.front()),
                      store_.admitsNull(types.front()) ? "check `!= 보추` first" : "");
    }
    return store_.number();
}

const Type* TypeChecker::checkDynamicCall(const Call& call) {
    if (call.self) requireAssignable(call.calleeSpan, call.self, store_.dynamic());
    for (const ExprPtr& argument : call.arguments) checkAgainst(*argument, store_.dynamic());
    return store_.dynamic();
}

// ─── Arguments ─────────────────────────────────────────────

const Type* TypeChecker::checkArguments(const Signature& callee, const Call& call) {
    const bool isRecursive = std::ranges::any_of(callee.typeParameters, [&](const TypeParameter* parameter) {
        return std::ranges::contains(context_->typeParameters, parameter);
    });
    Signature function = isRecursive ? store_.withFreshParameters(callee) : callee;
    if (!function.typeParameters.empty()) {
        const auto solution = call.typeArguments.empty() ? inferTypeArguments(function, call)
                                                         : explicitTypeArguments(function, call);
        if (!solution) {
            for (const ExprPtr& argument : call.arguments) {
                if (!argument->type && !needsContext(*argument)) checkExpression(*argument);
            }
            return store_.error();
        }
        if (isRecursive && speculationDepth_ == 0) {
            // The rest of the body may still use the T as a key.
            unfinishedCalls_.push_back({*solution, call.span});
        } else {
            typeResolver_.checkTypeArguments(*solution, call.span);
        }
        function.typeParameters.clear();
        function = *typeAs<FunctionType>(store_.substitute(store_.function(std::move(function)), *solution));
    } else if (!call.typeArguments.empty()) {
        report_.error(call.span, "`<...>` used on a function that is not generic");
    }
    const Type* target = store_.expand(store_.function(std::move(function))); // now `...P` may be known
    call.facts.target = target;
    const Signature& known = *typeAs<FunctionType>(target);
    return passArguments(known, call) ? known.result : store_.error();
}

// All type arguments are known here. Returns false if it is not even clear what the function wants.
bool TypeChecker::passArguments(const Signature& function, const Call& call) {
    const size_t selfCount = call.selfCount();
    if (call.self) {
        if (const Type* parameter = parameterAt(function, 0)) {
            requireAssignable(call.span, call.self, parameter);
        } else {
            report_.error(call.span, "A method must take its own table as the first parameter",
                          "call it with `.` instead of `:`");
        }
    }

    std::vector<TupleElement> further; // for a `...P` that is no list
    for (size_t i = 0; i < call.arguments.size(); i++) {
        const Type* parameter = parameterAt(function, i + selfCount);
        if (!parameter) {
            further.push_back({checkExpression(*call.arguments[i])});
        } else if (call.builtin) {
            passToBuiltin(*call.arguments[i], parameter);
        } else {
            checkAgainst(*call.arguments[i], parameter);
        }
    }

    const size_t accepted = function.parameters.size() - std::min(function.parameters.size(), selfCount);
    if (function.rest && typeAs<UnionType>(function.rest)) {
        requireAssignable(call.span, store_.tuple(std::move(further)), store_.readonly(function.rest));
    } else if (function.rest && !typeAs<TableType>(function.rest)) {
        if (function.rest == store_.error()) return false;
        report_.error(call.calleeSpan, "This function cannot be called, because its parameters are not known here: " +
                                           quoted(call.facts.target));
        return false;
    } else if (!further.empty()) {
        report_.error(call.arguments[accepted]->span, "Too many arguments: expected at most " + std::to_string(accepted));
    }
    reportMissingArgument(function, call);
    return true;
}

// A C++ function checks for itself whether a table that can hold anything is what it needs.
void TypeChecker::passToBuiltin(Expr& argument, const Type* parameter) {
    const Type* actual = checkExpression(argument, parameter);
    const bool holdsAnything = actual == store_.dynamic() ||
                               store_.readonly(store_.expand(actual)) == store_.readonly(store_.dynamicTable());
    const bool wantsTable = store_.expand(parameter)->kind == TypeKind::Table;
    if (!holdsAnything || !wantsTable) requireAssignable(argument, actual, parameter);
}

bool TypeChecker::reportMissingArgument(const Signature& function, const Call& call) {
    for (size_t i = call.arguments.size() + call.selfCount(); i < function.parameters.size(); i++) {
        if (store_.admitsNull(function.parameters[i])) continue; // a missing argument is 보추
        report_.error(call.span, "Missing argument " + std::to_string(i + 1 - call.selfCount()) + " of type " +
                                     quoted(function.parameters[i]));
        return true;
    }
    return false;
}

// Finds an argument that cannot fit, whatever the T are, like a number where the function wants a `T[]`.
bool TypeChecker::reportWrongArgument(const Signature& function, const Call& call) {
    Substitution anything;
    for (const TypeParameter* parameter : function.typeParameters) anything[parameter] = store_.unknown();
    for (size_t i = 0; i < call.arguments.size(); i++) {
        Expr& argument = *call.arguments[i];
        const Type* parameter = parameterAt(function, i + call.selfCount());
        if (!parameter || needsContext(argument)) continue;
        const Type* wanted = store_.substitute(parameter, anything);
        if (argument.type != store_.dynamic() && !subtyping_.overlaps(argument.type, wanted)) {
            requireAssignable(argument, argument.type, wanted);
            return true;
        }
    }
    return false;
}

// Every use of the T in the body is known now.
void TypeChecker::checkUnfinishedCalls() {
    const std::vector<UnfinishedCall> calls = std::exchange(unfinishedCalls_, {});
    typeResolver_.untilNothingNew([&] {
        for (const UnfinishedCall& call : calls) typeResolver_.checkTypeArguments(call.solution, call.span);
    });
}

std::optional<Substitution> TypeChecker::explicitTypeArguments(const Signature& function, const Call& call) {
    std::vector<const Type*> types;
    for (const TypeExprPtr& argument : call.typeArguments) types.push_back(typeResolver_.resolve(*argument));
    if (types.size() > function.typeParameters.size() || !typeResolver_.addDefaults(function.typeParameters, types)) {
        report_.error(call.span, "Wrong number of type arguments: expected " +
                                     TypeResolver::expectedCount(function.typeParameters) + ", got " +
                                     std::to_string(call.typeArguments.size()));
        return std::nullopt;
    }
    Substitution solution;
    for (size_t i = 0; i < types.size(); i++) solution[function.typeParameters[i]] = types[i];
    return solution;
}

// 1) find T from the arguments whose type is clear  2) use it for the x of `(x) => ...`  3) find the rest from the result
std::optional<Substitution> TypeChecker::inferTypeArguments(const Signature& function, const Call& call) {
    Inference inference(store_, subtyping_, function.typeParameters);
    inference.keepLiteralsIn(function.result);
    const size_t selfCount = call.selfCount();
    if (const Type* parameter = call.self ? parameterAt(function, 0) : nullptr) {
        inference.infer(parameter, call.self, Variance::Covariant);
    }
    if (call.expected && !isPattern(call.expected)) inference.inferFromExpected(function.result, call.expected);
    const Substitution forms = call.expected ? formsFor(function, call.expected) : Substitution();

    const FlowState before = flow();
    // Arguments that have to wait until more of T is known. For a generic function, its type is kept.
    std::map<size_t, const FunctionType*> postponed;
    std::vector<TupleElement> further;
    for (size_t i = 0; i < call.arguments.size(); i++) {
        const Type* parameter = parameterAt(function, i + selfCount);
        Expr& argument = *call.arguments[i];
        if (!parameter && !function.rest) continue;
        if (needsContext(argument)) {
            if (parameter) postponed[i] = nullptr;
            if (!parameter) further.push_back({store_.unknown()});
            continue;
        }
        const Speculation speculation(*this); // only collects hints; passArguments checks again with the final T
        if (!parameter) {
            further.push_back({storedType(argument, checkExpression(argument))});
            continue;
        }
        if (!inference.mentions(parameter)) {
            checkExpression(argument, parameter);
            continue;
        }
        const auto* table = tryAs<TableExpr>(&argument);
        if (table && table->items.empty()) continue; // `[]` says nothing about what will be in it
        const Type* type = checkAgainstBound(argument, typeForPattern(argument, store_.substitute(parameter, forms)), parameter);
        const auto* generic = typeAs<FunctionType>(store_.expand(type));
        if (generic && !generic->typeParameters.empty()) {
            postponed[i] = generic;
            continue;
        }
        inference.inferFromArgument(parameter, type, isFreshLiteral(argument), createsTable(argument));
    }
    if (function.rest && !parameterAt(function, function.parameters.size())) {
        inference.infer(function.rest, store_.tuple(std::move(further)), Variance::Covariant);
    }

    std::set<const TypeParameter*> guessed; // counted as 모름 while a function was checked
    for (const auto& [i, generic] : postponed) {
        const Type* parameter = parameterAt(function, i + selfCount);
        inference.widenLiteralsIn(parameter);
        // Fills in only what is known of T so far.
        Substitution known;
        for (const TypeParameter* item : function.typeParameters) {
            if (const Type* solved = inference.solve(item)) known[item] = solved;
        }
        const Type* hint = store_.substitute(parameter, known);
        const FunctionType* wanted = expectedFunction(hint);
        if (generic) {
            const Type* type = wanted ? instantiateFor(*generic, *wanted, inference) : nullptr;
            inference.infer(parameter, type ? type : generic, Variance::Covariant);
            continue;
        }
        if (wanted) {
            Substitution unknown;
            for (const TypeParameter* item : function.typeParameters) {
                unknown[item] = store_.unknown();
                if (!known.contains(item)) guessed.insert(item);
            }
            Signature open = *wanted;
            for (const Type*& type : open.parameters) type = store_.substitute(type, unknown);
            if (open.rest) open.rest = store_.substitute(open.rest, unknown);
            // If the result type is not certain yet, it is inferred from the body.
            const auto* original = expectedFunction(parameter);
            const bool isCertain = !inference.mentions(open.result) &&
                                   (!original || !inference.hasOnlyLiterals(original->result));
            if (!isCertain) {
                const Type* form = original ? store_.substitute(original->result, forms) : store_.unknown();
                open.result = isPattern(form) ? form : store_.unknown();
            }
            open.predicate.reset();
            hint = store_.function(std::move(open));
        }
        const Speculation speculation(*this);
        const Type* type = checkExpression(*call.arguments[i], hint);
        inference.infer(parameter, type, Variance::Covariant);
    }
    flow() = before;

    auto solution = inference.solve();
    const TypeParameter* unsolved = solution ? nullptr : inference.unsolved();
    for (const TypeParameter* item : guessed) {
        if (solution && solution->at(item) == store_.unknown()) unsolved = item; // it only came back out of the function
    }
    if (unsolved) {
        bool hasProblem = false; // in an argument, which may be the reason
        for (const ExprPtr& argument : call.arguments) {
            if (!needsContext(*argument) && checkExpression(*argument) == store_.error()) hasProblem = true;
        }
        if (!hasProblem && !reportMissingArgument(function, call) && !reportWrongArgument(function, call)) {
            report_.error(call.span, "Cannot infer the type argument `" + unsolved->name + "`",
                          "write it explicitly: `f<게이숫자>(...)`");
        }
        return std::nullopt;
    }
    // In `조이고 a = 같은("원")`, the type of a should be 게이문자열, like in `조이고 a = "원"`.
    call.facts.isFreshResult = std::ranges::any_of(store_.membersOf(function.result), [&](const Type* member) {
        const auto* reference = typeAs<ParameterType>(member);
        return reference && inference.isFresh(reference->parameter);
    });
    return solution;
}

// In `짝으로(바꾸기(목록, (x) => [x.이름, x]))`, 짝으로 wants a list of `[K, V]`. So the U of 바꾸기 has that form.
Substitution TypeChecker::formsFor(const Signature& function, const Type* expected) {
    Inference inference(store_, subtyping_, function.typeParameters);
    inference.inferFromExpected(function.result, expected);
    Substitution forms;
    for (const TypeParameter* parameter : function.typeParameters) {
        const auto* origin = parameter->bound ? typeAs<ParameterType>(parameter->bound) : nullptr;
        const Type* form = inference.solve(parameter);
        if (!form || (parameter->bound && !origin)) continue;
        form = isPattern(form) ? store_.withoutNull(form) : formOf(form);
        forms[parameter] = form;
        if (origin) forms.try_emplace(origin->parameter, form); // `<T, U: T>`
    }
    return forms;
}

// A known type says too much for this: the value may still have another one. So this keeps only the lists and tuples.
const Type* TypeChecker::formOf(const Type* type, int depth) {
    static const TypeParameter Hole{"?"};
    const auto* table = typeAs<TableType>(store_.expand(store_.withoutNull(type)));
    if (!table || !isListLike(*table) || depth == 0) return store_.parameter(&Hole);
    std::vector<Field> fields = table->fields;
    for (Field& field : fields) field.type = formOf(field.type, depth - 1);
    std::optional<Indexer> indexer = table->indexer;
    if (indexer) indexer->value = formOf(indexer->value, depth - 1);
    return store_.table(std::move(fields), indexer, table->extent);
}

// If `<T: 도형>` gets `{ 종류: "원" }`, reading it with the bound adds the fields that may be missing.
const Type* TypeChecker::checkAgainstBound(Expr& argument, const Type* type, const Type* parameter) {
    const auto* reference = typeAs<ParameterType>(parameter);
    const Type* bound = reference ? reference->parameter->bound : nullptr;
    if (argument.kind != ExprKind::Table || !bound || subtyping_.isSubtype(store_.withoutFreshness(type), bound)) return type;
    const Speculation speculation(*this);
    const Type* bounded = checkExpression(argument, bound);
    return speculation.foundErrors() ? type : bounded;
}

bool TypeChecker::isPattern(const Type* expected, const std::vector<const TypeParameter*>& own) {
    return std::ranges::any_of(expected->freeParameters, [&](const TypeParameter* parameter) {
        return !std::ranges::contains(context_->typeParameters, parameter) && !std::ranges::contains(own, parameter) &&
               !openedParameters_.contains(parameter);
    });
}

// The type of an argument for a parameter type like `[...T]`, which decides whether `[1, "a"]` is a list or a tuple.
const Type* TypeChecker::typeForPattern(Expr& value, const Type* pattern) {
    if (value.kind == ExprKind::Call || value.kind == ExprKind::MethodCall) return checkExpression(value, pattern);
    auto* table = tryAs<TableExpr>(&value);
    const Type* outline = pattern ? store_.constraintOf(pattern) : nullptr;
    if (!table || !outline || needsContext(value) || hasMethods(*table)) return checkExpression(value);

    const TableType* shape = typeAs<TableType>(outline);
    if (typeAs<UnionType>(outline)) shape = chooseShape(*table, store_.shapesOf(outline));
    if (!shape) return checkExpression(value);

    checkDuplicateFields(*table);
    const bool hasPositions = std::ranges::any_of(shape->fields, [](const Field& field) {
        return field.key->kind == TypeKind::NumberLiteral;
    });
    const auto* readonly = typeAs<ReadonlyType>(store_.expand(pattern));
    const Type* form = readonly ? store_.expand(readonly->type) : store_.expand(pattern);
    const bool hasSpread = form->kind == TypeKind::Tuple;
    const bool isTuple = (hasPositions || hasSpread || form->kind == TypeKind::Mapped) && isListLike(*shape) &&
                         std::ranges::all_of(table->items, [](const TableExpr::Item& item) {
                             return item.kind == TableExpr::ItemKind::Positional;
                         });
    std::vector<const Type*> values;
    std::vector<Field> fields;
    for (TableExpr::Item& item : table->items) {
        if (item.key) checkExpression(*item.key);
        const Type* key = item.kind == TableExpr::ItemKind::Named ? store_.stringLiteral(item.name)
                          : item.kind == TableExpr::ItemKind::Positional
                              ? store_.numberLiteral(static_cast<double>(fields.size()))
                              : nullptr;
        const Field* field = key ? shape->findField(key) : nullptr;
        const Type* inner = field ? field->type : shape->indexer ? shape->indexer->value : nullptr;
        // With `...T`, the element is T[게이숫자]. Its bound alone would not keep the literals of a `T: 리드온리 게이문자열[]`.
        if (hasSpread && !field) inner = store_.access(form, store_.number(), true);
        const Type* type = typeForPattern(*item.value, inner);
        const bool isTable = item.value->kind == ExprKind::Table;
        values.push_back(isTable || keepsLiterals(inner) ? type : storedType(*item.value, type));
        if (key) fields.push_back({key, values.back()});
    }
    value.guard = nullptr;
    value.type = isTuple ? store_.table(std::move(fields), std::nullopt, Extent::Fresh)
                         : buildTable(*table, values, Extent::Fresh);
    return value.type;
}

// Whether "원" should stay "원" in such a place instead of becoming a 게이문자열
bool TypeChecker::keepsLiterals(const Type* wanted) {
    if (!wanted) return false;
    const bool isOpen = TypeStore::isOpaque(store_.expand(wanted));
    return std::ranges::any_of(store_.shapesOf(wanted), [&](const Type* shape) {
        const bool isPrimitive = shape->kind == TypeKind::String || shape->kind == TypeKind::Number;
        return (isUnit(shape) && shape != store_.null()) || shape->kind == TypeKind::Template || (isOpen && isPrimitive);
    });
}

// For a generic function passed as an argument, like `같은` in `적용(1, 같은)`, finds its T from the arguments it will get.
const Type* TypeChecker::instantiateFor(const FunctionType& generic, const FunctionType& wanted, const Inference& outer) {
    Inference inference(store_, subtyping_, generic.typeParameters);
    for (size_t i = 0; i < generic.parameters.size(); i++) {
        const Type* argument = parameterAt(wanted, i);
        if (argument && !outer.mentions(argument)) inference.infer(generic.parameters[i], argument, Variance::Covariant);
    }
    const auto solution = inference.solve();
    if (!solution) return nullptr;
    Signature plain = generic;
    plain.typeParameters.clear();
    return store_.substitute(store_.function(std::move(plain)), *solution);
}

}
