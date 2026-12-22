#include "compiler/types/checker.h"

#include <algorithm>
#include <utility>

namespace gay {

void TypeChecker::check(Module& module) {
    FunctionContext context;
    context_ = &context;
    checkBlock(module.main.body);
    context_ = nullptr;
    module.main.type = store_.function({.result = store_.null()});
}

TypeChecker::Speculation::Speculation(TypeChecker& checker)
    : checker_(checker), mark_(checker.report_.diagnostics().mark()),
      errorsBefore_(checker.report_.diagnostics().errorCount()), problemBefore_(checker.store_.takeProblem()) {
    checker_.speculationDepth_++;
}

TypeChecker::Speculation::~Speculation() {
    checker_.report_.diagnostics().rollback(mark_);
    checker_.store_.setProblem(problemBefore_);
    checker_.speculationDepth_--;
}

bool TypeChecker::Speculation::foundErrors() const {
    return checker_.report_.diagnostics().errorCount() > errorsBefore_;
}

int TypeChecker::environmentOf(Environment environment) {
    const auto [entry, isNew] = environments_.try_emplace(std::move(environment), environmentCount_);
    if (isNew) environmentCount_++;
    return entry->second;
}

void TypeChecker::checkBlock(Block& block) {
    std::vector<TypeAliasStmt*> aliases;
    std::vector<ClassStmt*> classes;
    for (const StmtPtr& statement : block.statements) {
        auto* alias = tryAs<TypeAliasStmt>(statement.get());
        if (alias && !alias->needsValues) aliases.push_back(alias);
        auto* declaration = tryAs<ClassStmt>(statement.get());
        if (declaration && !declaration->needsValues) classes.push_back(declaration);
    }
    declareTypes(aliases, classes);
    for (const StmtPtr& statement : block.statements) {
        checkStatement(*statement);
        if (speculationDepth_ == 0) typeResolver_.reportProblem(statement->span);
    }
}

void TypeChecker::declareTypes(const std::vector<TypeAliasStmt*>& aliases, const std::vector<ClassStmt*>& classes) {
    if (aliases.empty() && classes.empty()) return;
    typeResolver_.declareTypes(aliases, context_->typeParameters, [&] { declareClasses(classes); });
}

void TypeChecker::checkStatement(Stmt& statement) {
    switch (statement.kind) {
        case StmtKind::Expression: checkExpression(*as<ExpressionStmt>(statement).expression); return;
        case StmtKind::Variable: checkVariable(as<VariableStmt>(statement)); return;
        case StmtKind::Assign: checkAssign(as<AssignStmt>(statement)); return;
        case StmtKind::If: checkIf(as<IfStmt>(statement)); return;
        case StmtKind::While: checkWhile(as<WhileStmt>(statement)); return;
        case StmtKind::For: checkFor(as<ForStmt>(statement)); return;
        case StmtKind::ForIn: checkForIn(as<ForInStmt>(statement)); return;
        case StmtKind::Return: checkReturn(as<ReturnStmt>(statement)); return;
        case StmtKind::Try: checkTry(as<TryStmt>(statement)); return;
        case StmtKind::Block: checkBlock(as<BlockStmt>(statement).block); return;
        case StmtKind::Break:
            if (!context_->breaks.empty()) context_->breaks.back().push_back(flow());
            flow().isReachable = false;
            return;
        case StmtKind::Continue: flow().isReachable = false; return;
        case StmtKind::Function: checkFunctionStatement(as<FunctionStmt>(statement)); return;
        case StmtKind::Class: checkClass(as<ClassStmt>(statement)); return;
        case StmtKind::TypeAlias: {
            auto& alias = as<TypeAliasStmt>(statement);
            if (alias.needsValues) declareTypes({&alias}, {});
            return;
        }
        case StmtKind::Import: return;
    }
}

// ─── Variables and assignment ───────────────────────────

namespace {

// Whether the value may tell something about other variables
bool isCondition(const Expr& expression) {
    if (const auto* unary = tryAs<UnaryExpr>(&expression)) return unary->op == UnaryOperator::Not;
    if (const auto* logical = tryAs<LogicalExpr>(&expression)) return logical->op != LogicalOperator::Coalesce;
    const auto* binary = tryAs<BinaryExpr>(&expression);
    const bool isEquality = binary && (binary->op == BinaryOperator::Equal || binary->op == BinaryOperator::NotEqual);
    return isEquality || expression.kind == ExprKind::Call || expression.kind == ExprKind::InstanceCheck;
}

}

void TypeChecker::checkVariable(VariableStmt& statement) {
    Symbol& symbol = *statement.symbol;
    const Type* declared = statement.annotation ? typeResolver_.resolve(*statement.annotation) : nullptr;

    if (!statement.initializer) {
        if (!declared) {
            report_.error(statement.nameSpan, "Cannot infer the type of `" + statement.name + "`",
                          "add a type or an initial value");
            declared = store_.error();
        } else if (!store_.admitsNull(declared)) {
            report_.error(statement.nameSpan, "`" + statement.name + "` has no initial value",
                          "add a value, or add `| 보추` to the type");
        }
        symbol.type = declared;
        flow().set({&symbol, {}}, narrowing_.toAssigned(declared, store_.null()));
        return;
    }

    if (declared) {
        symbol.type = declared; // set first, for functions that call themselves
        const Type* actual = checkAgainst(*statement.initializer, declared);
        const Type* narrowed = narrowing_.toAssigned(declared, actual);
        if (narrowed != declared) flow().set({&symbol, {}}, narrowed);
        return;
    }

    symbol.type = nullptr; // a lambda body can be checked several times, so forget the last result
    symbol.isBeingInferred = true;
    const Type* actual = nullptr;
    if (auto* function = tryAs<FunctionExpr>(statement.initializer.get())) {
        actual = checkRecursive(symbol, *function->function, [&] { return checkExpression(*statement.initializer); });
    } else if (statement.isConst && isCondition(*statement.initializer)) {
        ConditionFlow condition = checkCondition(*statement.initializer);
        actual = statement.initializer->type;
        if (statement.initializer->kind != ExprKind::Call) {
            flow() = FlowState::join(condition.whenTrue, condition.whenFalse, store_);
        }
        conditions_[&symbol] = {condition.whenTrue.forClosure(), condition.whenFalse.forClosure()};
    } else {
        actual = checkExpression(*statement.initializer);
    }
    symbol.isBeingInferred = false;
    symbol.type = inferredVariableType(statement, actual);
    symbol.hasFreshType = statement.isConst && isFreshLiteral(*statement.initializer);
}

const Type* TypeChecker::inferredVariableType(const VariableStmt& statement, const Type* type) {
    const Expr& value = *statement.initializer;
    if (!tellsContent(value, statement.name, statement.nameSpan, statement.isConst, "조이고 ")) return store_.error();
    if (!statement.isConst) return storedType(value, type);
    // There are no other fields for sure if the table was created here and only has this name.
    return value.kind == ExprKind::Table && !statement.symbol->isShared ? type : subtyping_.settle(type);
}

bool TypeChecker::tellsContent(const Expr& value, const std::string& name, Span nameSpan, bool isConst,
                               const std::string& keyword) {
    const auto* table = tryAs<TableExpr>(&value);
    if (table && table->items.empty()) {
        report_.error(nameSpan, "Cannot infer what this empty table will hold",
                      "add a type: `" + name + ": 게이숫자[]`, `" + name + ": { [게이문자열]: 게이숫자 }`, `" + name +
                          ": { [아무거나]: 아무거나 }`");
        return false;
    }
    if (!isConst && value.type == store_.null()) {
        report_.error(nameSpan, "Cannot infer what `" + name + "` will hold later",
                      "add a type: `" + keyword + name + ": 게이숫자 | 보추`");
        return false;
    }
    return true;
}

void TypeChecker::checkAssign(AssignStmt& statement) {
    const auto* name = tryAs<NameExpr>(statement.target.get());
    const bool isCreated = name && name->symbol && name->symbol == created_;
    if (isCreated) report_.error(name->span, "`나` always stays the object that this constructor fills in");
    if (isCreated || (name && name->symbol && name->symbol->isConst)) { // the second is already reported by the Resolver
        checkExpression(*statement.value);
        return;
    }

    // `x += 1` reads x, computes, and writes it back.
    const Type* current = statement.op ? checkExpression(*statement.target) : nullptr;

    std::vector<const Type*> accepted;
    if (name) {
        if (name->symbol) accepted = {typeOfSymbol(*name->symbol, name->span)};
        statement.target->type = accepted.empty() ? store_.error() : accepted.front();
    } else if (auto access = accessTarget(*statement.target)) {
        accepted = access->writes;
        statement.target->type = access->read;
    } else {
        statement.target->type = store_.error();
    }

    const Type* expected = accepted.size() == 1 ? accepted.front() : nullptr;
    const size_t callsBefore = callCount_;
    const Type* actual = checkExpression(*statement.value, statement.op ? nullptr : expected);
    const bool hasCalled = callCount_ != callsBefore;
    if (statement.op) {
        actual = binaryResult(*statement.op, current, actual, statement.target->span, statement.value->span, statement.span);
        const Type* common = commonOf(accepted);
        const bool needsGuard = actual == store_.dynamic() && !subtyping_.isSubtype(actual, common) &&
                                subtyping_.isRuntimeCheckable(common);
        if (needsGuard) {
            statement.target->guard = common; // check the result before it is written
        } else {
            for (const Type* type : accepted) requireAssignable(statement.span, actual, type);
        }
    } else {
        requireAll(*statement.value, actual, accepted);
    }
    if (const ClassField* field = ownFieldOf(*statement.target)) flow().missingFields.erase(field);

    const auto reference = referenceOf(*statement.target);
    if (name) {
        if (!name->symbol) return;
        flow().forgetSymbol(name->symbol);
    } else {
        const auto* index = tryAs<IndexExpr>(statement.target.get());
        const auto* member = tryAs<MemberExpr>(statement.target.get());
        flow().forgetWrites(index ? index->key->type : store_.stringLiteral(member->name), store_);
    }
    // If f replaced x in `x.v = f()`, the place that was written is not x.v anymore.
    const bool isSamePlace = name || !hasCalled;
    if (reference && accepted.size() == 1 && isSamePlace) {
        const Type* narrowedType = narrowing_.toAssigned(accepted.front(), actual);
        if (narrowedType != accepted.front() || !name) flow().set(*reference, narrowedType);
    }
}

// ─── Branches and loops ─────────────────────────────────

void TypeChecker::checkIf(IfStmt& statement) {
    ConditionFlow condition = checkBranchCondition(*statement.condition);

    flow() = std::move(condition.whenTrue);
    checkBlock(statement.thenBlock);
    FlowState afterThen = std::move(flow());

    flow() = std::move(condition.whenFalse);
    if (statement.otherwise) checkStatement(*statement.otherwise);
    flow() = FlowState::join(afterThen, flow(), store_);
}

void TypeChecker::forgetAssigned(FlowState& state, const AssignedSymbols& assigned) {
    for (const Symbol* symbol : assigned) state.forgetSymbol(symbol);
    state.forgetAfterCall();
}

void TypeChecker::checkLoop(Expr* condition, const AssignedSymbols& assigned, const std::function<void()>& body) {
    // It must hold for the second round too, so whatever the body can change is unknown from the start.
    forgetAssigned(flow(), assigned);

    ConditionFlow branches{flow(), flow()};
    if (condition) {
        branches = checkBranchCondition(*condition);
    } else {
        branches.whenFalse.isReachable = false;
    }

    context_->breaks.emplace_back();
    flow() = branches.whenTrue;
    body();
    const std::vector<FlowState> breaks = std::move(context_->breaks.back());
    context_->breaks.pop_back();

    flow() = branches.whenFalse;
    for (const FlowState& state : breaks) flow() = FlowState::join(flow(), state, store_);
}

void TypeChecker::checkWhile(WhileStmt& statement) {
    checkLoop(statement.condition.get(), statement.assigned, [&] { checkBlock(statement.body); });
}

void TypeChecker::checkFor(ForStmt& statement) {
    if (statement.initializer) checkStatement(*statement.initializer);
    checkLoop(statement.condition.get(), statement.assigned, [&] {
        checkBlock(statement.body);
        if (!statement.update) return;
        // A `계속` also leads here, so what is known at the end of the body does not count.
        flow().isReachable = true;
        forgetAssigned(flow(), statement.assigned);
        checkStatement(*statement.update);
    });
}

void TypeChecker::checkForIn(ForInStmt& statement) {
    const Type* subject = checkExpression(*statement.subject);

    // If the table has no other name, it has no other fields than those written.
    const auto* name = tryAs<NameExpr>(statement.subject.get());
    const bool isUnshared = statement.subject->kind == ExprKind::Table ||
                            (name && name->symbol && name->symbol->escapeCount == 0);

    std::vector<const Type*> keys;
    std::vector<const Type*> values;
    for (const Type* constraint : store_.shapesOf(subject)) {
        if (constraint->kind == TypeKind::Error || constraint->kind == TypeKind::Never) {
            keys.push_back(store_.error());
            values.push_back(store_.error());
        } else if (constraint->kind == TypeKind::Dynamic || constraint->kind == TypeKind::DynamicTable) {
            keys.push_back(store_.dynamic());
            values.push_back(store_.dynamic());
        } else if (constraint->kind == TypeKind::String || constraint->kind == TypeKind::StringLiteral ||
                   constraint->kind == TypeKind::Template) {
            keys.push_back(store_.number());
            values.push_back(store_.string());
        } else if (const auto* table = typeAs<TableType>(constraint)) {
            const bool isClosed = !table->mayHaveOtherFields() && (table->indexer || table->extent == Extent::Closed || isUnshared);
            if (!isClosed) {
                keys.push_back(store_.unknown());
                values.push_back(store_.unknown());
                continue;
            }
            for (const Field& field : table->fields) {
                keys.push_back(field.key);
                values.push_back(store_.withoutNull(field.type));
            }
            if (table->indexer) {
                keys.push_back(table->indexer->key);
                values.push_back(store_.withoutNull(table->indexer->value));
            }
        } else {
            const bool isMissing = constraint->kind == TypeKind::Null;
            report_.error(statement.subject->span, "Only tables and strings can be iterated, got " + quoted(subject),
                          isMissing ? "check `!= 보추` first" : "");
            keys.push_back(store_.error());
            values.push_back(store_.error());
        }
    }

    if (statement.key.symbol) statement.key.symbol->type = store_.unionOf(keys);
    if (statement.value && statement.value->symbol) statement.value->symbol->type = store_.unionOf(values);

    const FlowState before = flow();
    checkLoop(nullptr, statement.assigned, [&] { checkBlock(statement.body); });
    // The loop may run zero times or until its end.
    FlowState afterLoop = before;
    forgetAssigned(afterLoop, statement.assigned);
    flow() = FlowState::join(flow(), afterLoop, store_);
}

void TypeChecker::checkReturn(ReturnStmt& statement) {
    const Type* declared = context_->declaredResult;
    if (context_->created) {
        requireComplete(statement.span, "The constructor cannot end");
        if (statement.value) report_.error(statement.value->span, "A constructor returns nothing", "write `반환` without a value");
    } else if (!statement.value) {
        if (declared) {
            requireAssignable(statement.span, store_.null(), declared);
        } else {
            context_->results.push_back(store_.null());
        }
    } else {
        checkResult(*statement.value);
    }
    flow().isReachable = false;
}

void TypeChecker::checkTry(TryStmt& statement) {
    // An error can happen anywhere, so whatever the body can change is unknown in the 처리 and the 결국.
    FlowState uncertain = flow();
    forgetAssigned(uncertain, statement.assigned);

    checkBlock(statement.body);
    if (statement.catchBlock) {
        const FlowState afterBody = std::move(flow());
        flow() = uncertain;
        if (statement.catchSymbol) {
            statement.catchSymbol->type = store_.unionOf({store_.string(), store_.unknownTable(), store_.anyObject()});
        }
        checkBlock(*statement.catchBlock);
        flow() = FlowState::join(afterBody, flow(), store_);
    }
    if (statement.finallyBlock) {
        // A 결국 also runs after an error, so it cannot rely on the end of the body. The code after it only runs if the
        // body did finish. That case is checked separately, and what is known there carries on.
        FlowState afterAll = flow();
        if (!report_.diagnostics().hasErrors()) {
            const Speculation speculation(*this);
            checkBlock(*statement.finallyBlock);
            afterAll = flow();
        }
        flow() = uncertain;
        checkBlock(*statement.finallyBlock);
        const bool isReachable = flow().isReachable && afterAll.isReachable;
        flow() = std::move(afterAll);
        flow().isReachable = isReachable;
        // A `중단` also leaves through the 결국.
        for (std::vector<FlowState>& states : context_->breaks) {
            for (FlowState& state : states) forgetAssigned(state, statement.assigned);
        }
    }
}

}
