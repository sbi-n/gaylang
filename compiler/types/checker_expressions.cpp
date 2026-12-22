#include "compiler/types/checker.h"

#include <algorithm>
#include <utility>

namespace gay {

namespace {

CallFacts* factsOf(Expr& expression) {
    if (auto* call = tryAs<CallExpr>(&expression)) return &call->facts;
    auto* method = tryAs<MethodCallExpr>(&expression);
    return method ? &method->facts : nullptr;
}

}

const Type* TypeChecker::checkExpression(Expr& expression, const Type* expected) {
    expression.guard = nullptr;
    const bool isCostly = expression.kind == ExprKind::Call || expression.kind == ExprKind::MethodCall ||
                          expression.kind == ExprKind::Table;
    if (speculationDepth_ == 0 || !isCostly) {
        expression.type = store_.evaluate(checkExpressionKind(expression, expected));
        if (speculationDepth_ == 0 && typeResolver_.reportProblem(expression.span)) expression.type = store_.error();
        return expression.type;
    }

    Diagnostics& diagnostics = report_.diagnostics();
    const auto [entry, isNew] = speculated_.try_emplace(Question{&expression, expected, context_->environment, flow()});
    Answer& answer = entry->second;
    if (isNew) {
        const size_t mark = diagnostics.mark();
        const size_t callsBefore = callCount_;
        answer.type = store_.evaluate(checkExpressionKind(expression, expected));
        answer.after = flow();
        answer.callCount = callCount_ - callsBefore;
        answer.diagnostics = diagnostics.since(mark);
        if (const CallFacts* facts = factsOf(expression)) answer.facts = *facts;
    } else {
        for (const Diagnostic& diagnostic : answer.diagnostics) diagnostics.add(diagnostic);
        callCount_ += answer.callCount;
        flow() = answer.after;
        if (CallFacts* facts = factsOf(expression)) *facts = answer.facts;
    }
    expression.type = answer.type;
    return expression.type;
}

const Type* TypeChecker::checkExpressionKind(Expr& expression, const Type* expected) {
    switch (expression.kind) {
        case ExprKind::Null: return store_.null();
        case ExprKind::Boolean: return store_.booleanLiteral(as<BooleanExpr>(expression).value);
        case ExprKind::Number: return store_.numberLiteral(as<NumberExpr>(expression).value);
        case ExprKind::String: return store_.stringLiteral(as<StringExpr>(expression).value);
        case ExprKind::Template: return checkTemplate(as<TemplateExpr>(expression), expected);
        case ExprKind::Name: return checkName(as<NameExpr>(expression));
        case ExprKind::Table: return checkTable(as<TableExpr>(expression), expected);
        case ExprKind::Function:
            return checkFunction(*as<FunctionExpr>(expression).function, expectedFunction(expected), nullptr, &flow());
        case ExprKind::Unary: return checkUnary(as<UnaryExpr>(expression));
        case ExprKind::NonNull: return checkNonNull(as<NonNullExpr>(expression));
        case ExprKind::Readonly: return checkReadonly(as<ReadonlyExpr>(expression));
        case ExprKind::Binary: return checkBinary(as<BinaryExpr>(expression));
        case ExprKind::Logical: return checkLogical(as<LogicalExpr>(expression), expected);
        case ExprKind::InstanceCheck: {
            ConditionFlow condition = checkInstanceCheck(as<InstanceCheckExpr>(expression));
            flow() = FlowState::join(condition.whenTrue, condition.whenFalse, store_);
            return store_.boolean();
        }
        case ExprKind::Member: return checkMember(as<MemberExpr>(expression));
        case ExprKind::Index: {
            auto& index = as<IndexExpr>(expression);
            const auto access = accessKey(checkExpression(*index.object), *index.key, index.key->span);
            return access ? narrowed(expression, access->read) : store_.error();
        }
        case ExprKind::Call: return checkCall(as<CallExpr>(expression), expected);
        case ExprKind::MethodCall: return checkMethodCall(as<MethodCallExpr>(expression), expected);
    }
    return store_.error();
}

// A `/users/${id}` is a 게이문자열, except where a more precise text is wanted.
const Type* TypeChecker::checkTemplate(TemplateExpr& expression, const Type* expected) {
    const Type* printable = store_.unionOf({store_.string(), store_.number(), store_.boolean(), store_.null()});
    std::vector<const Type*> types;
    for (const ExprPtr& value : expression.values) {
        const Type* type = checkExpression(*value);
        types.push_back(type != store_.dynamic() && subtyping_.isSubtype(type, printable) ? type : store_.string());
    }
    const bool isPrecise = expected && std::ranges::any_of(store_.shapesOf(expected), [](const Type* shape) {
        return shape->kind == TypeKind::Template || shape->kind == TypeKind::StringLiteral;
    });
    return isPrecise ? store_.evaluate(store_.templateOf(expression.texts, std::move(types))) : store_.string();
}

const Type* TypeChecker::checkName(NameExpr& expression) {
    if (!expression.symbol) return store_.error();
    Symbol& symbol = *expression.symbol;
    if (symbol.kind == SymbolKind::Class) return checkClassName(expression);
    if (&symbol == created_ && &expression != passedSelf_) requireComplete(expression.span, "`나` cannot be used");
    const Type* type = typeOfSymbol(symbol, expression.span);
    // If a table goes to two places, each could decide on its own type for a missing field.
    if (symbol.escapeCount > 1 || symbol.escapesInClosure) type = store_.withoutFreshness(type);
    return narrowed(expression, type);
}

const Type* TypeChecker::checkMember(MemberExpr& expression) {
    if (const ClassInfo* info = classNamedBy(*expression.object)) return checkClassFunction(expression, *info);
    const Type* object = checkMemberObject(expression, false);
    if (expression.symbol) return expression.symbol->type;
    if (isLibrary(*expression.object)) return store_.error(); // already reported by the Resolver
    const auto access = accessField(object, expression.name, expression.nameSpan);
    return access ? narrowed(expression, access->read) : store_.error();
}

const Type* TypeChecker::narrowed(const Expr& expression, const Type* type) {
    const auto reference = referenceOf(expression);
    if (!reference) return type;
    const Type* found = flow().find(*reference);
    return found ? found : type;
}

const Type* TypeChecker::checkUnary(UnaryExpr& expression) {
    if (expression.op == UnaryOperator::Not) {
        ConditionFlow condition = checkCondition(expression);
        flow() = FlowState::join(condition.whenTrue, condition.whenFalse, store_);
        return expression.type;
    }
    const Type* operand = checkExpression(*expression.operand);
    if (const auto* literal = typeAs<NumberLiteralType>(operand)) return store_.numberLiteral(-literal->value);
    if (operand != store_.dynamic() && !subtyping_.isSubtype(operand, store_.number())) {
        report_.error(expression.operand->span, "`-` needs a number, got " + quoted(operand),
                      subtyping_.explain(operand, store_.number()));
    }
    return store_.number();
}

const Type* TypeChecker::checkNonNull(NonNullExpr& expression) {
    const Type* operand = checkExpression(*expression.operand);
    if (operand == store_.null()) {
        report_.error(expression.span, "`!` used on a value that is always `보추`");
        return store_.error();
    }
    return store_.nonNull(operand);
}

// ─── Binary operators ────────────────────────────────────

namespace {

bool isEquality(BinaryOperator op) {
    return op == BinaryOperator::Equal || op == BinaryOperator::NotEqual;
}

bool isOrdering(BinaryOperator op) {
    return op == BinaryOperator::Less || op == BinaryOperator::LessEqual || op == BinaryOperator::Greater ||
           op == BinaryOperator::GreaterEqual;
}

const char* symbolOf(BinaryOperator op) {
    switch (op) {
        case BinaryOperator::Add: return "+";
        case BinaryOperator::Subtract: return "-";
        case BinaryOperator::Multiply: return "*";
        case BinaryOperator::Divide: return "/";
        case BinaryOperator::FloorDivide: return "~/";
        case BinaryOperator::Modulo: return "%";
        case BinaryOperator::Power: return "**";
        case BinaryOperator::Equal: return "==";
        case BinaryOperator::NotEqual: return "!=";
        case BinaryOperator::Less: return "<";
        case BinaryOperator::LessEqual: return "<=";
        case BinaryOperator::Greater: return ">";
        case BinaryOperator::GreaterEqual: return ">=";
    }
    return "?";
}

}

const Type* TypeChecker::checkBinary(BinaryExpr& expression) {
    if (isEquality(expression.op)) {
        ConditionFlow condition = checkEquality(expression);
        flow() = FlowState::join(condition.whenTrue, condition.whenFalse, store_);
        return store_.boolean();
    }
    const Type* left = checkExpression(*expression.left);
    const Type* right = checkExpression(*expression.right);
    return binaryResult(expression.op, left, right, expression.left->span, expression.right->span, expression.span);
}

const Type* TypeChecker::binaryResult(BinaryOperator op, const Type* left, const Type* right, Span leftSpan,
                                      Span rightSpan, Span span) {
    const auto isA = [&](const Type* type, const Type* wanted) { return subtyping_.isSubtype(type, wanted); };
    const auto isDynamic = [&](const Type* type) { return type == store_.dynamic(); };
    const auto isEither = [&](const Type* wanted) {
        return (isA(left, wanted) || isDynamic(left)) && (isA(right, wanted) || isDynamic(right));
    };
    if (left == store_.error() || right == store_.error()) return store_.error();

    // Points at the operand that is wrong.
    const auto reportOperands = [&](const Type* wanted, const std::string& what) {
        const bool isLeftWrong = !isA(left, wanted) && !isDynamic(left);
        const Type* wrong = isLeftWrong ? left : right;
        report_.error(isLeftWrong ? leftSpan : rightSpan,
                      "`" + std::string(symbolOf(op)) + "` needs " + what + ", got " + quoted(wrong),
                      subtyping_.explain(wrong, wanted));
        return store_.error();
    };

    if (isOrdering(op)) {
        if (isEither(store_.number()) || isEither(store_.string())) return store_.boolean();
        const Type* wanted = isA(left, store_.string()) ? store_.string() : store_.number();
        return reportOperands(wanted, wanted == store_.string() ? "two strings" : "two numbers or two strings");
    }

    if (op != BinaryOperator::Add) {
        return isEither(store_.number()) ? store_.number() : reportOperands(store_.number(), "numbers");
    }

    const bool isLeftNumber = isA(left, store_.number());
    const bool isRightNumber = isA(right, store_.number());
    const bool isLeftString = isA(left, store_.string());
    const bool isRightString = isA(right, store_.string());
    if (isLeftNumber && isRightNumber) return store_.number();

    const Type* joinable = store_.unionOf({store_.string(), store_.number(), store_.boolean()});
    if (isLeftString || isRightString) {
        const Type* other = isLeftString ? right : left;
        if (isA(other, joinable) || isDynamic(other)) return store_.string();
        report_.error(isLeftString ? rightSpan : leftSpan, "Cannot join " + quoted(other) + " to a string",
                      store_.admitsNull(other) ? "give a default with `?? \"\"`, or write `` `${value}` ``"
                                               : "write `` `${value}` ``");
        return store_.error();
    }
    const bool isPossible = (isDynamic(left) && (isDynamic(right) || isA(right, joinable))) ||
                            (isDynamic(right) && isA(left, joinable));
    if (isPossible) return store_.dynamic();
    if (isLeftNumber || isRightNumber) return reportOperands(store_.number(), "two numbers or a string");
    report_.error(span, "`+` cannot be used on " + quoted(left) + " and " + quoted(right));
    return store_.error();
}

const Type* TypeChecker::checkLogical(LogicalExpr& expression, const Type* expected) {
    if (expression.op != LogicalOperator::Coalesce) {
        ConditionFlow condition = checkLogicalCondition(expression, expected);
        flow() = FlowState::join(condition.whenTrue, condition.whenFalse, store_);
        return expression.type;
    }

    // a ?? b: b is only evaluated if a is 보추.
    const Type* left = checkExpression(*expression.left, expected);
    FlowState whenPresent = flow();
    refine(whenPresent, *expression.left, [&](const Type* type) { return store_.nonNull(type); });
    refine(flow(), *expression.left, [&](const Type* type) { return narrowing_.toEqual(type, store_.null()); });

    const Type* present = store_.nonNull(left);
    const Type* right = checkExpression(*expression.right, expected ? expected : present);
    flow() = FlowState::join(whenPresent, flow(), store_);
    return store_.unionOf({present, right});
}

// ─── Conditions ────────────────────────────────────────────

TypeChecker::ConditionFlow TypeChecker::checkBranchCondition(Expr& expression) {
    ConditionFlow condition = checkCondition(expression);
    const Type* type = expression.type;
    const bool isAlwaysTrue = expression.kind != ExprKind::Boolean && type->kind != TypeKind::Error &&
                              type->kind != TypeKind::Never && narrowing_.toFalsy(type) == store_.never() &&
                              !typeAs<BooleanLiteralType>(store_.expand(type));
    if (isAlwaysTrue) {
        const bool isNumber = subtyping_.isSubtype(type, store_.number());
        const bool isString = subtyping_.isSubtype(type, store_.string());
        report_.warning(expression.span, "This condition is always true, its type is " + quoted(type),
                        isNumber   ? "`0` is also true; compare with `!= 0`"
                        : isString ? "`\"\"` is also true; compare with `!= \"\"`"
                                   : "only `구라` and `보추` count as false");
    }
    return condition;
}

// Checks the expression, and returns what is known if it is true and if it is false.
TypeChecker::ConditionFlow TypeChecker::checkCondition(Expr& expression, const Type* expected) {
    if (auto* unary = tryAs<UnaryExpr>(&expression); unary && unary->op == UnaryOperator::Not) {
        ConditionFlow operand = checkCondition(*unary->operand);
        expression.guard = nullptr;
        expression.type = store_.boolean();
        return {std::move(operand.whenFalse), std::move(operand.whenTrue)};
    }
    if (auto* binary = tryAs<BinaryExpr>(&expression); binary && isEquality(binary->op)) {
        expression.guard = nullptr;
        expression.type = store_.boolean();
        return checkEquality(*binary);
    }
    if (auto* logical = tryAs<LogicalExpr>(&expression); logical && logical->op != LogicalOperator::Coalesce) {
        expression.guard = nullptr;
        return checkLogicalCondition(*logical, expected);
    }
    if (auto* check = tryAs<InstanceCheckExpr>(&expression)) {
        expression.guard = nullptr;
        expression.type = store_.boolean();
        return checkInstanceCheck(*check);
    }

    const Type* type = checkExpression(expression, expected);
    ConditionFlow result{flow(), flow()};
    if (narrowing_.toTruthy(type) == store_.never()) result.whenTrue.isReachable = false;
    if (narrowing_.toFalsy(type) == store_.never()) result.whenFalse.isReachable = false;
    refine(result.whenTrue, expression, [&](const Type* item) { return narrowing_.toTruthy(item); });
    refine(result.whenFalse, expression, [&](const Type* item) { return narrowing_.toFalsy(item); });
    refineByPredicate(expression, result);
    if (const auto* name = tryAs<NameExpr>(&expression)) {
        if (const auto known = conditions_.find(name->symbol); known != conditions_.end()) {
            result.whenTrue.add(known->second.whenTrue, store_, subtyping_);
            result.whenFalse.add(known->second.whenFalse, store_, subtyping_);
        }
    }
    return result;
}

void TypeChecker::refineByPredicate(const Expr& expression, ConditionFlow& condition) {
    const auto* call = tryAs<CallExpr>(&expression);
    const auto* method = tryAs<MethodCallExpr>(&expression);
    if (!call && !method) return;
    const Type* target = call ? call->facts.target : method->facts.target;
    const auto* function = target ? typeAs<FunctionType>(target) : nullptr;
    if (!function || !function->predicate) return;

    const TypePredicate& predicate = *function->predicate;
    const std::vector<ExprPtr>& arguments = call ? call->arguments : method->arguments;
    const size_t index = method ? predicate.parameter - 1 : predicate.parameter;
    const bool isSelf = method && predicate.parameter == 0;
    if (!isSelf && index >= arguments.size()) return;
    const Expr& subject = isSelf ? *method->object : *arguments[index];
    if (!isUnaffectedByCalls(subject)) return;
    refine(condition.whenTrue, subject, [&](const Type* type) { return narrowing_.toSubtype(type, predicate.type); });
    if (!predicate.isExact) return;
    refine(condition.whenFalse, subject, [&](const Type* type) { return narrowing_.toOther(type, predicate.type); });
}

TypeChecker::ConditionFlow TypeChecker::checkLogicalCondition(LogicalExpr& expression, const Type* expected) {
    const bool isAnd = expression.op == LogicalOperator::And;
    ConditionFlow left = checkCondition(*expression.left, isAnd ? nullptr : expected);

    // The right side of `&&` only runs if the left is true, that of `||` only if the left is false.
    flow() = isAnd ? left.whenTrue : left.whenFalse;
    ConditionFlow right = checkCondition(*expression.right, expected);

    const Type* leftType = expression.left->type;
    const Type* kept = isAnd ? narrowing_.toFalsy(leftType) : narrowing_.toTruthy(leftType);
    expression.type = store_.unionOf({kept, expression.right->type});

    if (isAnd) return {std::move(right.whenTrue), FlowState::join(left.whenFalse, right.whenFalse, store_)};
    return {FlowState::join(left.whenTrue, right.whenTrue, store_), std::move(right.whenFalse)};
}

namespace {

// The value, if this has the form `type(value)`
const Expr* argumentOfTypeCall(const Expr& expression) {
    const auto* call = tryAs<CallExpr>(&expression);
    if (!call || call->arguments.size() != 1) return nullptr;
    const auto* callee = tryAs<NameExpr>(call->callee.get());
    const bool isTypeCall = callee && callee->symbol && callee->symbol->kind == SymbolKind::Builtin &&
                            callee->symbol->builtin == Builtin::Type;
    return isTypeCall ? call->arguments.front().get() : nullptr;
}

}

TypeChecker::ConditionFlow TypeChecker::checkEquality(BinaryExpr& expression) {
    const Type* left = checkExpression(*expression.left);
    const size_t callsBefore = callCount_;
    const Type* right = checkExpression(*expression.right, left);
    const bool hasCalled = callCount_ != callsBefore;

    // Comparing with 보추 can be a check just in case, so it is allowed.
    const bool comparesNull = left == store_.null() || right == store_.null();
    const bool isUnreachable = left == store_.never() || right == store_.never();
    if (!comparesNull && !isUnreachable && !subtyping_.overlaps(left, right)) {
        report_.error(expression.span, "These can never be equal: " + quoted(left) + " and " + quoted(right));
    }

    ConditionFlow result{flow(), flow()};
    const auto narrowSide = [&](const Expr& side, const Type* other) {
        refine(result.whenTrue, side, [&](const Type* type) { return narrowing_.toEqual(type, other); });
        refine(result.whenFalse, side, [&](const Type* type) { return narrowing_.toNotEqual(type, other); });
        const auto* typeName = typeAs<StringLiteralType>(store_.expand(other));
        const Expr* subject = argumentOfTypeCall(side);
        if (!typeName || !subject) return;
        refine(result.whenTrue, *subject, [&](const Type* type) {
            return narrowing_.toTypeName(type, typeName->value, true);
        });
        refine(result.whenFalse, *subject, [&](const Type* type) {
            return narrowing_.toTypeName(type, typeName->value, false);
        });
    };
    // A function on the right side may have changed the place after the left side was read.
    const Expr* leftPlace = argumentOfTypeCall(*expression.left);
    if (!leftPlace) leftPlace = expression.left.get();
    if (!hasCalled || isUnaffectedByCalls(*leftPlace)) narrowSide(*expression.left, right);
    narrowSide(*expression.right, left);

    if (expression.op == BinaryOperator::NotEqual) std::swap(result.whenTrue, result.whenFalse);
    return result;
}

TypeChecker::ConditionFlow TypeChecker::checkInstanceCheck(InstanceCheckExpr& expression) {
    const Type* value = checkExpression(*expression.value);
    ConditionFlow result{flow(), flow()};
    if (!expression.symbol) return result;
    const InstanceType& opened = openedType(expression);
    const bool isImpossible = value != store_.never() && narrowing_.toInstance(value, opened) == store_.never();
    if (isImpossible) {
        const auto* negation = tryAs<UnaryExpr>(expression.value.get());
        const bool isNegated = negation && negation->op == UnaryOperator::Not;
        report_.error(expression.span, "This can never be a `" + expression.className + "`, its type is " + quoted(value),
                      isNegated ? "`!` comes first here; write `!(x in " + expression.className + ")`" : "");
        return result;
    }
    refine(result.whenTrue, *expression.value, [&](const Type* type) { return narrowing_.toInstance(type, opened); });
    refine(result.whenFalse, *expression.value, [&](const Type* type) {
        return narrowing_.toOtherInstance(type, *opened.info);
    });
    return result;
}

bool TypeChecker::isUnaffectedByCalls(const Expr& expression) {
    const auto reference = referenceOf(expression);
    return !reference || (reference->steps.empty() && !reference->root->isAssignedInClosure);
}

// Narrows the type of the place that the expression names. Narrowing `도형.종류` also narrows `도형`.
void TypeChecker::refine(FlowState& state, const Expr& expression,
                         const std::function<const Type*(const Type*)>& narrow) {
    if (!expression.type) return;
    const auto reference = referenceOf(expression);
    if (reference) {
        const Type* current = state.find(*reference);
        if (!current) current = expression.type;
        const Type* refined = narrow(current);
        if (refined == store_.never() && current != store_.never()) state.isReachable = false;
        if (refined != current) state.set(*reference, refined);
    }

    const Expr* object = nullptr;
    const Type* key = nullptr;
    if (const auto* member = tryAs<MemberExpr>(&expression)) {
        object = member->object.get();
        key = store_.stringLiteral(member->name);
    } else if (const auto* index = tryAs<IndexExpr>(&expression); index && index->key->type) {
        object = index->object.get();
        key = store_.expand(index->key->type);
    }
    if (!key || !isUnit(key)) return;
    refine(state, *object, [&](const Type* type) {
        return store_.filter(type, [&](const Type* member) {
            const Type* field = fieldTypeOf(member, key);
            return !field || narrow(field) != store_.never();
        });
    });
}

const Type* TypeChecker::fieldTypeOf(const Type* expanded, const Type* key) {
    if (const auto* table = typeAs<TableType>(expanded)) {
        const Field* field = table->findField(key);
        return field ? field->type : nullptr;
    }
    const auto* object = typeAs<InstanceType>(expanded);
    const auto* name = typeAs<StringLiteralType>(key);
    const ClassField* field = object && name ? object->info->findField(name->value) : nullptr;
    return field && field->type ? store_.memberType(*object, *field->owner, field->type) : nullptr;
}

// ─── Assignability ───────────────────────────────────────

const Type* TypeChecker::checkAgainst(Expr& expression, const Type* expected) {
    const Type* actual = checkExpression(expression, expected);
    requireAssignable(expression, actual, expected);
    return actual;
}

bool TypeChecker::requireAssignable(Expr& expression, const Type* actual, const Type* expected) {
    if (actual == store_.dynamic() && !subtyping_.isSubtype(actual, expected) &&
        subtyping_.isRuntimeCheckable(expected)) {
        expression.guard = expected;
        return true;
    }
    return requireAssignable(expression.span, actual, expected);
}

const Type* TypeChecker::commonOf(const std::vector<const Type*>& types) {
    if (types.empty()) return store_.error();
    const Type* common = types.front();
    for (size_t i = 1; i < types.size(); i++) common = subtyping_.intersect(common, types[i]);
    return common;
}

void TypeChecker::requireAll(Expr& expression, const Type* actual, const std::vector<const Type*>& accepted) {
    if (accepted.size() > 1 && actual == store_.dynamic()) {
        const Type* common = commonOf(accepted); // a single check has to cover all of them
        if (common != store_.never()) {
            requireAssignable(expression, actual, common);
            return;
        }
        std::string types;
        for (const Type* type : accepted) types += (types.empty() ? "" : " and ") + quoted(type);
        report_.error(expression.span, "No value fits every variant of this table: " + types, "narrow the table with `만약` first");
        return;
    }
    for (const Type* type : accepted) requireAssignable(expression, actual, type);
}

bool TypeChecker::requireAssignable(Span span, const Type* actual, const Type* expected) {
    if (subtyping_.isSubtype(actual, expected)) return true;
    report_.error(span, "Type mismatch: expected " + quoted(expected) + ", got " + quoted(actual),
                  subtyping_.explain(actual, expected));
    return false;
}

void TypeChecker::collectSources(const Expr& expression, const Type* type, Sources& sources) {
    switch (expression.kind) {
        case ExprKind::Boolean:
        case ExprKind::Number:
        case ExprKind::String:
        case ExprKind::Unary: sources.fresh.push_back(type); return;
        case ExprKind::Name: {
            // After `쪼이고 a = 1`, the b in `조이고 b = a` should be a 게이숫자 to be useful.
            const Symbol* symbol = as<NameExpr>(expression).symbol;
            (symbol && symbol->hasFreshType ? sources.fresh : sources.fixed).push_back(type);
            return;
        }
        case ExprKind::Logical: {
            const auto& logical = as<LogicalExpr>(expression);
            const auto keep = [&](const Type* left) {
                return logical.op == LogicalOperator::And  ? narrowing_.toFalsy(left)
                       : logical.op == LogicalOperator::Or ? narrowing_.toTruthy(left)
                                                           : store_.nonNull(left);
            };
            Sources left;
            collectSources(*logical.left, logical.left->type, left);
            for (const Type* item : left.fixed) sources.fixed.push_back(keep(item));
            for (const Type* item : left.fresh) sources.fresh.push_back(keep(item));
            collectSources(*logical.right, logical.right->type, sources);
            return;
        }
        case ExprKind::Call:
            (as<CallExpr>(expression).facts.isFreshResult ? sources.fresh : sources.fixed).push_back(type);
            return;
        default: sources.fixed.push_back(type); return;
    }
}

bool TypeChecker::createsTable(const Expr& expression) {
    const auto* logical = tryAs<LogicalExpr>(&expression);
    if (!logical) return expression.kind == ExprKind::Table;
    return createsTable(*logical->right) && (logical->op == LogicalOperator::And || createsTable(*logical->left));
}

bool TypeChecker::isFreshLiteral(const Expr& expression) {
    if (!expression.type) return false;
    Sources sources;
    collectSources(expression, expression.type, sources);
    const Type* fixed = store_.unionOf(sources.fixed);
    return std::ranges::any_of(sources.fresh, [&](const Type* type) { return !subtyping_.isSubtype(type, fixed); });
}

const Type* TypeChecker::storedType(const Expr& expression, const Type* type) {
    return subtyping_.settle(store_.withoutInferredPredicates(widened(expression, type)));
}

const Type* TypeChecker::widened(const Expr& expression, const Type* type) {
    Sources sources;
    collectSources(expression, type, sources);
    if (sources.fresh.empty()) return type;
    // In `k ?? "원"`, "원" is not widened if k already has a type that includes it.
    const Type* fixed = store_.unionOf(sources.fixed);
    std::vector<const Type*> stored{fixed};
    for (const Type* fresh : sources.fresh) {
        stored.push_back(subtyping_.isSubtype(fresh, fixed) ? fresh : store_.widenLiterals(fresh));
    }
    return store_.unionOf(stored);
}

}
