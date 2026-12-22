#include "compiler/types/checker.h"

#include <algorithm>
#include <utility>

namespace gay {

namespace {

constexpr int MaxRounds = 10; // for the return type of a recursive function

bool isUnannotatedSelf(const FunctionNode& function) {
    return function.hasSelf() && !function.parameters.front().annotation;
}

// The body if it only returns one expression: `(x) => e` or `(x) => { 반환 e }`
Expr* singleResultOf(FunctionNode& function) {
    if (function.expressionBody) return function.expressionBody.get();
    if (function.body.statements.size() != 1) return nullptr;
    auto* statement = tryAs<ReturnStmt>(function.body.statements.front().get());
    return statement ? statement->value.get() : nullptr;
}

}

bool needsContext(const Expr& expression) {
    if (const auto* function = tryAs<FunctionExpr>(&expression)) {
        return std::ranges::any_of(function->function->parameters, [](const FunctionNode::Parameter& parameter) {
            return !parameter.annotation;
        });
    }
    if (const auto* constant = tryAs<ReadonlyExpr>(&expression)) return needsContext(*constant->operand);
    if (const auto* table = tryAs<TableExpr>(&expression)) {
        return std::ranges::any_of(table->items, [](const TableExpr::Item& item) {
            const auto* method = tryAs<FunctionExpr>(item.value.get());
            const bool isMethod = method && isUnannotatedSelf(*method->function);
            return !isMethod && needsContext(*item.value);
        });
    }
    return false;
}

bool hasMethods(const TableExpr& table) {
    return std::ranges::any_of(table.items, [](const TableExpr::Item& item) {
        const auto* function = tryAs<FunctionExpr>(item.value.get());
        return function && isUnannotatedSelf(*function->function);
    });
}

// ─── Function declarations ───────────────────────────────

void TypeChecker::checkFunctionStatement(FunctionStmt& statement) {
    FunctionNode& function = *statement.function;
    Symbol& symbol = *statement.symbol;
    symbol.type = nullptr; // a lambda body can be checked several times, so forget the last result
    if (function.returnAnnotation) { // the type is known without looking at the body
        Signature signature;
        signature.typeParameters = typeResolver_.resolveTypeParameters(function.typeParameters);
        signature.parameters = parameterTypes(function, nullptr, nullptr);
        typeResolver_.resolveReturnType(*function.returnAnnotation, signature);
        symbol.type = store_.function(std::move(signature));
    }
    symbol.type = checkRecursive(symbol, function, [&] { return checkFunction(function, nullptr, nullptr, &flow()); });
}

// The return type of a recursive function depends on itself. This starts with 절대, as if the inner calls never came
// back, and repeats until the assumed type is also the one that comes out.
const Type* TypeChecker::checkRecursive(Symbol& symbol, FunctionNode& function, const std::function<const Type*()>& check) {
    OpenFunction& open = openFunctions_[&symbol];
    open = {&function, store_.never()};
    const size_t mark = report_.diagnostics().mark();
    const int outerEnvironment = context_->environment;

    const Type* type = check();
    bool isSettled = !open.isUsed;
    for (int round = 0; !isSettled && round < MaxRounds; round++) {
        const auto* found = typeAs<FunctionType>(type);
        isSettled = !found || store_.isSameShape(found->result, open.result);
        if (isSettled) break;
        open.result = found->result;
        report_.diagnostics().rollback(mark);
        context_->environment = environmentCount_++; // the calls have a new type, so earlier answers are invalid
        type = check();
    }
    context_->environment = outerEnvironment;
    openFunctions_.erase(&symbol);
    if (!isSettled) {
        report_.error(symbol.declaration, "Recursive function `" + symbol.name + "` needs a return type",
                      "every call returns a new type: `게이함수 " + symbol.name + "(...): 게이숫자`");
        return store_.error();
    }
    return type;
}

const Type* TypeChecker::typeOfSymbol(Symbol& symbol, Span span) {
    if (symbol.type) return symbol.type;
    if (const auto entry = openFunctions_.find(&symbol); entry != openFunctions_.end()) {
        OpenFunction& open = entry->second;
        open.isUsed = true;
        Signature signature;
        signature.typeParameters = typeResolver_.resolveTypeParameters(open.function->typeParameters);
        signature.parameters = parameterTypes(*open.function, nullptr, nullptr);
        signature.result = open.result;
        return store_.function(std::move(signature));
    }
    if (symbol.isBeingInferred) {
        report_.error(span, "`" + symbol.name + "` is used while its own type is being inferred", "add a type to the variable");
    }
    return store_.error(); // or an import that failed and is already reported
}

// ─── Function bodies ─────────────────────────────────────

const FunctionType* TypeChecker::expectedFunction(const Type* expected) {
    if (!expected) return nullptr;
    const FunctionType* found = nullptr;
    for (const Type* shape : store_.shapesOf(expected)) {
        const auto* function = typeAs<FunctionType>(shape);
        if (!function) continue;
        if (found) return nullptr; // if there are several candidates, choose none
        found = function;
    }
    return found;
}

std::vector<const Type*> TypeChecker::parameterTypes(FunctionNode& function, const Signature* expected, const Type* self) {
    const auto* rest = expected && expected->rest ? typeAs<TableType>(store_.expand(expected->rest)) : nullptr;
    std::vector<const Type*> types;
    for (size_t i = 0; i < function.parameters.size(); i++) {
        FunctionNode::Parameter& parameter = function.parameters[i];
        const Type* type;
        if (parameter.annotation) {
            type = typeResolver_.resolve(*parameter.annotation);
        } else if (expected && i < expected->parameters.size()) {
            type = expected->parameters[i];
        } else if (rest && rest->indexer) {
            type = store_.withNull(rest->indexer->value); // there may be fewer arguments
        } else if (i == 0 && self && parameter.name == SelfName) {
            type = self;
        } else if (self && currentClass_ && currentClass_->hasUnknownParent) {
            type = store_.error(); // the method that this one replaces would tell it
        } else {
            report_.error(parameter.span, "Cannot infer the type of `" + parameter.name + "`",
                          "add a type: `" + parameter.name + ": 게이숫자`");
            type = store_.error();
        }
        types.push_back(parameter.isOptional ? store_.withNull(type) : type);
    }
    return types;
}

const Type* TypeChecker::checkFunction(FunctionNode& function, const FunctionType* expected, const Type* self,
                                       const FlowState* outerFlow) {
    auto [signature, resultPattern] = headerOf(function, expected, self);
    checkFunctionBody(function, signature, resultPattern, outerFlow);
    function.type = store_.function(std::move(signature));
    return function.type;
}

TypeChecker::Header TypeChecker::headerOf(FunctionNode& function, const FunctionType* expected, const Type* self) {
    Header header;
    Signature& signature = header.signature;
    signature.typeParameters = typeResolver_.resolveTypeParameters(function.typeParameters);
    const Signature* wanted = expected;
    if (expected && !expected->typeParameters.empty() && signature.typeParameters.empty()) {
        // `쪼이고 f: <T>(x: T) => T = (x) => x` is generic too, with a T of its own.
        const auto [entry, isNew] = adopted_.try_emplace({&function, expected});
        if (isNew) entry->second = store_.withOwnParameters(*expected);
        wanted = &entry->second;
        signature.typeParameters = wanted->typeParameters;
    }
    signature.parameters = parameterTypes(function, wanted, self);
    if (function.returnAnnotation) {
        typeResolver_.resolveReturnType(*function.returnAnnotation, signature);
    } else if (wanted && wanted->typeParameters == signature.typeParameters) {
        if (isPattern(wanted->result, signature.typeParameters)) {
            header.resultPattern = wanted->result;
        } else if (wanted->result != store_.unknown()) {
            signature.result = wanted->result;
        }
        const auto& predicate = wanted->predicate;
        if (predicate && predicate->parameter < signature.parameters.size() &&
            !subtyping_.isSubtype(signature.parameters[predicate->parameter], predicate->type)) {
            signature.predicate = predicate;
        }
    }
    return header;
}

// Runs a check inside of a function, whose parameters have the types of the signature.
void TypeChecker::enterFunction(FunctionNode& function, const Signature& signature, const FlowState* outerFlow,
                                FunctionContext& context, const std::function<void()>& check) {
    context.declaredResult = signature.result;
    context.typeParameters = context_->typeParameters;
    context.typeParameters.insert(context.typeParameters.end(), signature.typeParameters.begin(), signature.typeParameters.end());
    if (outerFlow) context.flow = outerFlow->forClosure();
    context.flow.isReachable = true;
    beginCreation(function, context);
    context.environment = environmentOf({context_->environment, &function, signature.parameters, context.flow});
    if (signature.predicate) {
        context.predicate = &*signature.predicate;
        context.subject = function.parameters[signature.predicate->parameter].symbol;
    }
    for (size_t i = 0; i < signature.parameters.size(); i++) {
        if (Symbol* symbol = function.parameters[i].symbol) symbol->type = signature.parameters[i];
    }

    FunctionContext* outer = std::exchange(context_, &context);
    const size_t callsBefore = callCount_; // creating a function does not run the calls in its body
    check();
    callCount_ = callsBefore;
    context_ = outer;
}

// Fills in the result of the signature if it is not known, and what the function tells about its arguments.
void TypeChecker::checkFunctionBody(FunctionNode& function, Signature& signature, const Type* resultPattern,
                                    const FlowState* outerFlow) {
    std::optional<TypePredicate> inferred;
    if (signature.predicate) {
        checkPredicateType(function, signature);
        signature.predicate->isExact = isExact(function, signature, outerFlow);
    } else if (!function.returnAnnotation) {
        inferred = inferPredicate(function, signature, outerFlow);
    }

    FunctionContext context;
    context.resultPattern = resultPattern;
    enterFunction(function, signature, outerFlow, context, [&] { checkResults(function); });
    if (!signature.result) signature.result = withoutOpened(subtyping_.settle(store_.unionOf(context.results)));
    if (inferred) signature.predicate = std::move(inferred);
    if (context_->typeParameters.empty() && speculationDepth_ == 0) checkUnfinishedCalls();
}

void TypeChecker::checkResults(FunctionNode& function) {
    if (function.expressionBody) {
        checkResult(*function.expressionBody);
        return;
    }
    checkBlock(function.body);
    if (!flow().isReachable) return;

    // A function that reaches its end returns 보추.
    const uint32_t end = function.body.span.end;
    if (context_->created) requireComplete({end - 1, end}, "The constructor cannot end");
    if (!context_->declaredResult) {
        context_->results.push_back(store_.null());
    } else if (!subtyping_.isSubtype(store_.null(), context_->declaredResult)) {
        report_.error({end - 1, end}, "Not every path has a `반환`, the return type is " + quoted(context_->declaredResult));
    }
}

// A value that the function returns
void TypeChecker::checkResult(Expr& value) {
    if (context_->predicate) {
        checkPredicateResult(value);
    } else if (context_->declaredResult) {
        checkAgainst(value, context_->declaredResult);
    } else {
        context_->results.push_back(widened(value, typeForPattern(value, context_->resultPattern)));
    }
}

// ─── Predicates ───────────────────────────────────────────

void TypeChecker::checkPredicateType(const FunctionNode& function, const Signature& signature) {
    const TypePredicate& predicate = *signature.predicate;
    const FunctionNode::Parameter& parameter = function.parameters[predicate.parameter];
    const Type* declared = signature.parameters[predicate.parameter];
    if (!subtyping_.isSubtype(predicate.type, declared)) {
        report_.error(function.returnAnnotation ? function.returnAnnotation->span : parameter.span,
                      "`" + parameter.name + "` can never be " + quoted(predicate.type) + ", its type is " + quoted(declared));
    }
    if (parameter.symbol && parameter.symbol->isReassigned) {
        report_.error(parameter.span,
                      "`" + parameter.name + "` changes in this function, so the result tells nothing about the argument",
                      "copy it to a variable first");
    }
}

// Unlike in TypeScript, a function that returns `x in T` has to prove it.
void TypeChecker::checkPredicateResult(Expr& value) {
    ConditionFlow condition = checkCondition(value, store_.boolean());
    requireAssignable(value, value.type, store_.boolean());
    const auto subjectIn = [&](const FlowState& state) {
        const Type* known = context_->subject ? state.find({context_->subject, {}}) : nullptr;
        return known ? known : context_->subject ? context_->subject->type : store_.error();
    };
    const Type* wanted = context_->predicate->type;
    const Type* found = subjectIn(condition.whenTrue);
    if (condition.whenTrue.isReachable && !subtyping_.isSubtype(found, wanted)) {
        report_.error(value.span, "This does not prove that `" + context_->subject->name + "` is " + quoted(wanted) +
                                      ": it can be `찐` for " + quoted(found),
                      subtyping_.explain(found, wanted));
    }
    if (condition.whenFalse.isReachable && subjectIn(condition.whenFalse) != store_.never()) context_->canBeFalse = true;
    flow() = FlowState::join(condition.whenTrue, condition.whenFalse, store_);
}

// Whether 구라 also tells something: it does if an argument that has the type never leads to it.
bool TypeChecker::isExact(FunctionNode& function, Signature signature, const FlowState* outerFlow) {
    const Speculation speculation(*this);
    signature.parameters[signature.predicate->parameter] = signature.predicate->type;
    FunctionContext context;
    enterFunction(function, signature, outerFlow, context, [&] { checkResults(function); });
    return !context.canBeFalse && !speculation.foundErrors();
}

// `(x) => x != 보추` tells what x is, even if nobody wrote it down.
std::optional<TypePredicate> TypeChecker::inferPredicate(FunctionNode& function, const Signature& signature,
                                                         const FlowState* outerFlow) {
    Expr* condition = singleResultOf(function);
    const bool isCondition = condition && (condition->kind == ExprKind::Binary || condition->kind == ExprKind::Logical ||
                                           condition->kind == ExprKind::Unary || condition->kind == ExprKind::Call ||
                                           condition->kind == ExprKind::MethodCall ||
                                           condition->kind == ExprKind::InstanceCheck);
    // Each level checks the levels inside of it twice, so this only looks at a few of them.
    constexpr int MaxDepth = 3;
    if (!isCondition || function.parameters.empty() || predicateDepth_ >= MaxDepth) return std::nullopt;

    const Speculation speculation(*this);
    predicateDepth_++;
    std::optional<TypePredicate> found = findPredicate(function, *condition, signature, outerFlow, speculation);
    predicateDepth_--;
    return found;
}

std::optional<TypePredicate> TypeChecker::findPredicate(FunctionNode& function, Expr& condition, const Signature& signature,
                                                        const FlowState* outerFlow, const Speculation& speculation) {
    ConditionFlow known;
    FunctionContext context;
    enterFunction(function, signature, outerFlow, context, [&] { known = checkCondition(condition, signature.result); });
    if (speculation.foundErrors() || !subtyping_.isSubtype(condition.type, store_.boolean())) return std::nullopt;

    for (size_t i = 0; i < function.parameters.size(); i++) {
        const Symbol* symbol = function.parameters[i].symbol;
        const Type* type = symbol && !symbol->isReassigned ? known.whenTrue.find({symbol, {}}) : nullptr;
        if (!type || type == store_.never() || subtyping_.isSubtype(signature.parameters[i], type)) continue;
        Signature assumed = signature;
        assumed.predicate = TypePredicate{i, function.parameters[i].name, type};
        assumed.predicate->isInferred = true;
        assumed.result = store_.boolean();
        assumed.predicate->isExact = isExact(function, assumed, outerFlow);
        return assumed.predicate;
    }
    return std::nullopt;
}

}
