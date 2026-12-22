#include "compiler/semantic/resolver.h"

#include "compiler/types/type.h"

#include <algorithm>
#include <utility>

namespace gay {

template <typename Body>
void Resolver::inNewScope(Body body) {
    Scope* outer = std::exchange(scope_, arena_.newScope(scope_));
    body();
    scope_ = outer;
}

void Resolver::resolve(Module& module, const Scope& outer) {
    module_ = &module;
    scope_ = arena_.newScope(&outer);
    topLevel_ = scope_;
    functions_.push_back({&module.main});
    resolveStatements(module.main.body);
    functions_.pop_back();
    assignGlobalSlots();
}

// ─── Symbols ───────────────────────────────────────────────

Symbol* Resolver::declare(const std::string& name, Span span, SymbolKind kind, bool isConst) {
    Symbol* symbol = arena_.newSymbol();
    symbol->name = name;
    symbol->kind = kind;
    symbol->declaration = span;
    symbol->isConst = isConst;
    symbol->module = module_;
    symbol->owner = current().node;
    symbol->isTopLevel = scope_ == topLevel_;
    declared_.push_back(symbol);

    if (!scope_->values.emplace(name, symbol).second) {
        report_.error(span, "`" + name + "` is already declared in this block", "choose another name");
    }
    return symbol;
}

TypeSymbol* Resolver::declareType(const std::string& name, Span span, TypeSymbolKind kind) {
    const TypeSymbol* known = scope_->findType(name);
    const bool isBuiltin = known && known->kind == TypeSymbolKind::Builtin;
    const bool isWord = name == "게이블" || name == "키오브" || name == "인퍼" || name == "타입오브";
    if (isBuiltin || isWord) report_.error(span, "`" + name + "` is a name of the language", "choose another name");

    TypeSymbol* symbol = arena_.newTypeSymbol();
    symbol->name = name;
    symbol->kind = kind;
    symbol->declaration = span;
    const auto [entry, isNew] = scope_->types.emplace(name, symbol);
    // A second 게익체 of the same name is also a second value, which is reported anyway.
    const bool isSecondClass = kind == TypeSymbolKind::Class && entry->second->kind == TypeSymbolKind::Class;
    if (!isNew && !isSecondClass) report_.error(span, "Type `" + name + "` is already declared in this block");
    return symbol;
}

void Resolver::capture(Symbol& symbol) {
    if (symbol.kind == SymbolKind::Builtin || symbol.owner == current().node) return;
    symbol.isCaptured = true;
    if (initializing_.contains(&symbol)) symbol.needsEarlyBox = true;
    if (symbol.isTopLevel) return; // it lives in a global slot and need not be captured

    // Every function from the one inside the owner to the current one passes it on.
    auto function = std::ranges::find(functions_, symbol.owner, &ActiveFunction::node);
    ++function;
    for (; function != functions_.end(); ++function) {
        std::vector<Symbol*>& captures = function->node->captures;
        if (!std::ranges::contains(captures, &symbol)) captures.push_back(&symbol);
    }
}

void Resolver::assignGlobalSlots() {
    for (Symbol* symbol : declared_) {
        if (!symbol->isTopLevel) continue;
        const bool isExported = exports_.values.contains(symbol->name);
        if (symbol->isCaptured || isExported || keepsTopLevelAlive_) symbol->globalSlot = arena_.newGlobalSlot();
        if (keepsTopLevelAlive_ && !symbol->isConst) {
            symbol->isReassigned = true;
            symbol->isAssignedInClosure = true;
        }
        symbol->isShared = isExported || keepsTopLevelAlive_;
    }
}

AssignedSymbols Resolver::withAssignedRegion(const std::function<void()>& body) {
    current().assignedRegions.emplace_back();
    body();
    const std::set<Symbol*> assigned = std::move(current().assignedRegions.back());
    current().assignedRegions.pop_back();
    return {assigned.begin(), assigned.end()};
}

// ─── Statements ────────────────────────────────────────────

void Resolver::resolveBlock(Block& block) {
    inNewScope([&] { resolveStatements(block); });
}

void Resolver::resolveStatements(Block& block) {
    declareTypes(block);
    openBlocks_.push_back(&block);
    for (const StmtPtr& statement : block.statements) resolveStatement(*statement);
    openBlocks_.pop_back();
}

// Type declarations in a block can refer to each other in any order.
void Resolver::declareTypes(Block& block) {
    std::vector<TypeAliasStmt*> aliases;
    std::vector<ClassStmt*> classes;
    for (const StmtPtr& statement : block.statements) {
        if (auto* declaration = tryAs<ClassStmt>(statement.get())) {
            declareClass(*declaration);
            classes.push_back(declaration);
        }
        auto* alias = tryAs<TypeAliasStmt>(statement.get());
        if (!alias) continue;
        alias->symbol = declareType(alias->name, alias->nameSpan, TypeSymbolKind::Alias);
        alias->symbol->alias = std::make_shared<TypeAlias>();
        alias->symbol->alias->name = alias->name;
        if (alias->isExported) exports_.types.emplace(alias->name, alias->symbol);
        aliases.push_back(alias);
    }
    findTypesThatNeedValues(aliases, classes);
}

void Resolver::declareClass(ClassStmt& statement) {
    if (scope_ != topLevel_) {
        report_.error(statement.nameSpan, "A `게익체` can only be declared at the top level of a file");
    }
    statement.typeSymbol = declareType(statement.name, statement.nameSpan, TypeSymbolKind::Class);
    statement.typeSymbol->classInfo = std::make_shared<ClassInfo>();
    statement.typeSymbol->classInfo->name = statement.name;
    if (statement.isExported) exports_.types.emplace(statement.name, statement.typeSymbol);
}

void Resolver::resolveStatement(Stmt& statement) {
    switch (statement.kind) {
        case StmtKind::Expression: resolveExpression(*as<ExpressionStmt>(statement).expression); return;
        case StmtKind::Variable: resolveVariable(as<VariableStmt>(statement)); return;
        case StmtKind::Assign: resolveAssign(as<AssignStmt>(statement)); return;
        case StmtKind::If: resolveIf(as<IfStmt>(statement)); return;
        case StmtKind::While: {
            auto& loop = as<WhileStmt>(statement);
            loop.assigned = withAssignedRegion([&] {
                resolveBorrowed(*loop.condition);
                resolveLoopBody(loop.body);
            });
            return;
        }
        case StmtKind::For: resolveFor(as<ForStmt>(statement)); return;
        case StmtKind::ForIn: resolveForIn(as<ForInStmt>(statement)); return;
        case StmtKind::Break:
        case StmtKind::Continue: {
            const char* keyword = statement.kind == StmtKind::Break ? "`중단`" : "`계속`";
            if (current().loopDepth == 0) {
                report_.error(statement.span, std::string(keyword) + " can only be used inside a loop");
            } else if (current().isInsideFinally && current().loopDepth <= current().finallyDepth) {
                report_.error(statement.span, std::string(keyword) + " cannot leave a `결국` block");
            }
            return;
        }
        case StmtKind::Return: {
            auto& result = as<ReturnStmt>(statement);
            if (functions_.size() == 1) report_.error(statement.span, "`반환` can only be used inside a function");
            if (current().isInsideFinally) {
                report_.error(statement.span, "`반환` cannot be used inside `결국`",
                              "it would discard the pending error or return value");
            }
            if (result.value) resolveExpression(*result.value);
            return;
        }
        case StmtKind::Try: resolveTry(as<TryStmt>(statement)); return;
        case StmtKind::Block: resolveBlock(as<BlockStmt>(statement).block); return;
        case StmtKind::Function: {
            auto& function = as<FunctionStmt>(statement);
            const std::string& name = function.function->name;
            function.symbol = declare(name, function.nameSpan, SymbolKind::Function, true);
            if (function.isExported) exports_.values.emplace(name, function.symbol);

            initializing_[function.symbol] = SelfUse::Allowed; // recursion
            resolveFunction(*function.function);
            initializing_.erase(function.symbol);
            return;
        }
        case StmtKind::Class: resolveClass(as<ClassStmt>(statement)); return;
        case StmtKind::TypeAlias: {
            auto& alias = as<TypeAliasStmt>(statement);
            unreachedTypes_.erase(alias.symbol);
            inNewScope([&] {
                declareTypeParameters(alias.typeParameters);
                resolveType(alias.definition.get());
            });
            return;
        }
        case StmtKind::Import: resolveImport(as<ImportStmt>(statement)); return;
    }
}

void Resolver::resolveClass(ClassStmt& statement) {
    statement.symbol = declare(statement.name, statement.nameSpan, SymbolKind::Class, true);
    statement.symbol->classInfo = statement.typeSymbol->classInfo.get();
    if (statement.isExported) exports_.values.emplace(statement.name, statement.symbol);

    unreachedTypes_.erase(statement.typeSymbol);
    initializing_[statement.symbol] = SelfUse::Allowed; // nothing in it runs before there is an object
    inNewScope([&] {
        declareTypeParameters(statement.typeParameters);
        resolveType(statement.base.get());
        if (statement.base) checkBase(statement, as<NameTypeExpr>(*statement.base));
        functions_.push_back({&statement.constructor()}); // computes the values of the fields
        for (ClassStmt::Field& field : statement.fields) {
            resolveType(field.annotation.get());
            if (field.initializer) resolveExpression(*field.initializer);
        }
        functions_.pop_back();
        for (ClassStmt::Method& method : statement.methods) {
            if (method.hasSelf()) resolveFunction(*method.function);
        }
    });
    // A function without `나` does not belong to an object, so it does not know what T is.
    classOfStatic_ = &statement;
    for (ClassStmt::Method& method : statement.methods) {
        if (!method.hasSelf()) resolveFunction(*method.function);
    }
    classOfStatic_ = nullptr;
    initializing_.erase(statement.symbol);
}

// Creating an object also runs the code of the parent, so that one has to exist already.
void Resolver::checkBase(const ClassStmt& statement, NameTypeExpr& base) {
    if (!base.symbol || base.symbol->kind == TypeSymbolKind::Unknown) return; // already reported
    const Symbol* value = scope_->findValue(base.name);
    if (base.symbol == statement.typeSymbol) {
        report_.error(base.span, "`" + base.name + "` cannot extend itself");
    } else if (base.symbol->kind != TypeSymbolKind::Class) {
        report_.error(base.span, "`" + base.name + "` is not a `게익체`");
    } else if (!value || value->classInfo != base.symbol->classInfo.get()) {
        report_.error(base.span, "`" + base.name + "` is not known yet", "it is declared below; move the declaration above this");
    } else {
        return;
    }
    base.symbol = nullptr;
}

void Resolver::resolveVariable(VariableStmt& statement) {
    resolveType(statement.annotation.get());
    const auto declareVariable = [&] {
        statement.symbol = declare(statement.name, statement.nameSpan, SymbolKind::Variable, statement.isConst);
        if (statement.isExported) exports_.values.emplace(statement.name, statement.symbol);
    };

    // A function or table can use its own name inside. For anything else, the name means the one outside.
    const Expr* initializer = statement.initializer.get();
    const bool canUseItself = tryAs<FunctionExpr>(initializer) || tryAs<TableExpr>(initializer);
    if (canUseItself) {
        declareVariable();
        resolveInitializer(*statement.initializer, *statement.symbol);
        initializing_.erase(statement.symbol);
    } else {
        if (statement.initializer) resolveExpression(*statement.initializer);
        declareVariable();
    }
}

// Only a function that is called later can use the name. It must not be in a place that could call it at once.
void Resolver::resolveInitializer(Expr& expression, Symbol& symbol) {
    if (auto* function = tryAs<FunctionExpr>(&expression)) {
        initializing_[&symbol] = SelfUse::Allowed;
        resolveFunction(*function->function);
        initializing_[&symbol] = SelfUse::Forbidden;
        return;
    }
    initializing_[&symbol] = SelfUse::Forbidden;
    if (auto* table = tryAs<TableExpr>(&expression)) {
        for (TableExpr::Item& item : table->items) {
            if (item.key) resolveExpression(*item.key);
            resolveInitializer(*item.value, symbol);
        }
        return;
    }
    resolveExpression(expression);
}

void Resolver::resolveAssign(AssignStmt& statement) {
    if (auto* name = tryAs<NameExpr>(statement.target.get())) {
        resolveName(*name, true);
        if (Symbol* symbol = name->symbol) {
            symbol->isReassigned = true;
            if (symbol->owner != current().node) symbol->isAssignedInClosure = true;
            for (std::set<Symbol*>& region : current().assignedRegions) region.insert(symbol);

            if (symbol->kind == SymbolKind::Builtin) {
                report_.error(name->span, "Cannot assign to the builtin `" + symbol->name + "`");
            } else if (symbol->kind == SymbolKind::Function) {
                report_.error(name->span, "Cannot assign to the function `" + symbol->name + "`");
            } else if (symbol->kind == SymbolKind::Class) {
                report_.error(name->span, "Cannot assign to the `게익체` `" + symbol->name + "`");
            } else if (symbol->isConst) {
                report_.error(name->span, "Cannot reassign `" + symbol->name + "`",
                              "declare it with `조이고` instead of `쪼이고` if it should change");
            }
        }
    } else {
        resolveBorrowed(*statement.target);
    }
    resolveExpression(*statement.value);
}

void Resolver::resolveIf(IfStmt& statement) {
    resolveBorrowed(*statement.condition);
    resolveBlock(statement.thenBlock);
    if (statement.otherwise) resolveStatement(*statement.otherwise);
}

void Resolver::resolveLoopBody(Block& body) {
    current().loopDepth++;
    resolveBlock(body);
    current().loopDepth--;
}

void Resolver::resolveFor(ForStmt& statement) {
    inNewScope([&] {
        if (statement.initializer) resolveStatement(*statement.initializer);
        statement.assigned = withAssignedRegion([&] {
            if (statement.condition) resolveBorrowed(*statement.condition);
            resolveLoopBody(statement.body);
            if (statement.update) resolveStatement(*statement.update);
        });
    });
}

void Resolver::resolveForIn(ForInStmt& statement) {
    resolveBorrowed(*statement.subject);
    statement.assigned = withAssignedRegion([&] {
        inNewScope([&] {
            const auto declareVariable = [&](ForInStmt::Variable& variable) {
                if (variable.name == "_") return;
                variable.symbol = declare(variable.name, variable.span, SymbolKind::Variable, true);
            };
            declareVariable(statement.key);
            if (statement.value) declareVariable(*statement.value);
            resolveLoopBody(statement.body);
        });
    });
}

void Resolver::resolveTry(TryStmt& statement) {
    statement.assigned = withAssignedRegion([&] {
        resolveBlock(statement.body);
        if (statement.catchBlock) {
            inNewScope([&] {
                if (!statement.catchName.empty() && statement.catchName != "_") {
                    statement.catchSymbol = declare(statement.catchName, statement.catchNameSpan, SymbolKind::Variable, true);
                }
                resolveBlock(*statement.catchBlock);
            });
        }
        if (statement.finallyBlock) {
            // A 결국 is copied for every way out, so each level of nesting doubles the code.
            constexpr int MaxNestedFinally = 6;
            if (++nestedFinally_ > MaxNestedFinally) {
                report_.error(statement.finallyBlock->span, "`결국` blocks are nested too deeply", "move the inner one to a function");
            }
            const bool wasInside = std::exchange(current().isInsideFinally, true);
            const int outerDepth = std::exchange(current().finallyDepth, current().loopDepth);
            resolveBlock(*statement.finallyBlock);
            current().isInsideFinally = wasInside;
            current().finallyDepth = outerDepth;
            nestedFinally_--;
        }
    });
}

void Resolver::resolveImport(ImportStmt& statement) {
    if (scope_ != topLevel_) {
        report_.error(statement.span, "`가져오기` can only be used at the top level of a file");
        return;
    }
    // After an error, the name counts as known, so that its uses are not reported too.
    const auto declareUnknown = [&](const std::string& name) {
        Symbol* symbol = arena_.newSymbol();
        symbol->name = name;
        symbol->isTopLevel = true;
        scope_->values.emplace(name, symbol);
        TypeSymbol* type = arena_.newTypeSymbol();
        type->name = name;
        type->kind = TypeSymbolKind::Unknown;
        scope_->types.emplace(name, type);
    };
    const ModuleExports* exports = findImport_(statement);

    for (const ImportStmt::Name& name : statement.names) {
        if (!exports) { // the reason is already reported
            declareUnknown(name.name);
            continue;
        }
        const auto value = exports->values.find(name.name);
        const auto type = exports->types.find(name.name);
        if (value == exports->values.end() && type == exports->types.end()) {
            report_.error(name.span, "\"" + statement.path + "\" does not export `" + name.name + "`",
                          "check that the file declares it with `내보내기`");
            declareUnknown(name.name);
            continue;
        }
        bool isDuplicate = false;
        if (value != exports->values.end()) isDuplicate |= !scope_->values.emplace(name.name, value->second).second;
        if (type != exports->types.end()) isDuplicate |= !scope_->types.emplace(name.name, type->second).second;
        if (isDuplicate) report_.error(name.span, "`" + name.name + "` already exists in this file");
    }
}

// ─── Expressions ────────────────────────────────────────────

void Resolver::resolveName(NameExpr& name, bool isBorrowed) {
    Symbol* symbol = scope_->findValue(name.name);
    if (!symbol) {
        std::string hint = "declare it first with `조이고` or `쪼이고`";
        if (name.name == SelfName) hint = "only methods know the object, as their first parameter: `이름(나, ...) { ... }`";
        if (isDeclaredBelow(name.name)) hint = "it is declared below; move the declaration above this";
        report_.error(name.span, "Cannot find name `" + name.name + "`", hint);
        return;
    }
    const auto selfUse = initializing_.find(symbol);
    if (selfUse != initializing_.end() && selfUse->second == SelfUse::Forbidden) {
        report_.error(name.span, "`" + name.name + "` has no value yet");
        return;
    }
    name.symbol = symbol;
    if (!isBorrowed) {
        symbol->escapeCount++;
        if (symbol->owner != current().node) symbol->escapesInClosure = true;
    }
    capture(*symbol);
}

bool Resolver::isDeclaredBelow(const std::string& name) const {
    return std::ranges::any_of(openBlocks_, [&](const Block* block) {
        return std::ranges::any_of(block->statements, [&](const StmtPtr& statement) {
            const auto* variable = tryAs<VariableStmt>(statement.get());
            const auto* function = tryAs<FunctionStmt>(statement.get());
            const auto* declaration = tryAs<ClassStmt>(statement.get());
            return (variable && variable->name == name) || (function && function->function->name == name) ||
                   (declaration && declaration->name == name);
        });
    });
}

void Resolver::resolveBorrowed(Expr& expression) {
    if (auto* name = tryAs<NameExpr>(&expression)) {
        resolveName(*name, true);
    } else {
        resolveExpression(expression);
    }
}

namespace {

const Scope* membersOf(const Expr& expression) {
    const auto* name = tryAs<NameExpr>(&expression);
    return name && name->symbol ? name->symbol->members : nullptr;
}

std::string listNames(const Scope& scope) {
    std::vector<const Symbol*> symbols;
    for (const auto& [_, symbol] : scope.values) symbols.push_back(symbol);
    std::ranges::sort(symbols, {}, &Symbol::globalSlot);
    std::string names;
    for (const Symbol* symbol : symbols) names += (names.empty() ? "" : ", ") + symbol->name;
    return names;
}

}

// The members of a library are known names, so `수학.내림` needs no search at run time.
void Resolver::resolveMember(MemberExpr& member) {
    resolveBorrowed(*member.object);
    const Scope* library = membersOf(*member.object);
    if (!library) return;
    member.symbol = library->findValue(member.name);
    if (member.symbol) return;
    const std::string& name = as<NameExpr>(*member.object).name;
    report_.error(member.nameSpan, "`" + name + "` has no `" + member.name + "`", "available: " + listNames(*library));
}

// Only the name is needed, so the 게익체 may be declared below.
void Resolver::resolveInstanceCheck(InstanceCheckExpr& check) {
    resolveBorrowed(*check.value);
    const std::string& name = check.className;
    TypeSymbol* symbol = scope_->findType(name);
    if (symbol && unreachedTypes_.contains(symbol)) return reportUnreached(check.nameSpan, name);
    if (symbol && symbol->kind == TypeSymbolKind::Class) {
        check.symbol = symbol;
        return;
    }
    if (symbol && symbol->kind == TypeSymbolKind::Unknown) return;
    std::string hint = "`x in 고양이` tells whether x is an object of that `게익체`";
    if (scope_->findValue(name)) {
        hint = "for a key write `" + name + "[열쇠] != 보추`, for an element `게이블.포함(" + name + ", 값)`";
    } else if (symbol && symbol->kind == TypeSymbolKind::Builtin) {
        hint = "write `type(x) == \"" + name + "\"`";
    } else if (symbol) {
        hint = "a `유형` does not exist at run time; write a function that returns `x in " + name + "`";
    }
    report_.error(check.nameSpan, "`" + name + "` is not a `게익체`", hint);
}

void Resolver::resolveArguments(const Expr* callee, std::vector<ExprPtr>& arguments) {
    // Builtin functions only read the tables they get, and may change the first one. They keep none of them.
    const auto* name = tryAs<NameExpr>(callee);
    const auto* member = tryAs<MemberExpr>(callee);
    const Symbol* function = name ? name->symbol : member ? member->symbol : nullptr;
    const bool isBuiltin = function && function->kind == SymbolKind::Builtin;
    for (size_t i = 0; i < arguments.size(); i++) {
        if (isBuiltin && (function->isHarmless || i == 0)) {
            resolveBorrowed(*arguments[i]);
        } else {
            resolveExpression(*arguments[i]);
        }
    }
}

void Resolver::resolveExpression(Expr& expression) {
    switch (expression.kind) {
        case ExprKind::Null:
        case ExprKind::Boolean:
        case ExprKind::Number:
        case ExprKind::String: return;
        case ExprKind::Template:
            for (const ExprPtr& value : as<TemplateExpr>(expression).values) resolveBorrowed(*value);
            return;
        case ExprKind::Name: resolveName(as<NameExpr>(expression), false); return;
        case ExprKind::Table:
            for (TableExpr::Item& item : as<TableExpr>(expression).items) {
                if (item.key) resolveExpression(*item.key);
                resolveExpression(*item.value);
            }
            return;
        case ExprKind::Function:
            resolveFunction(*as<FunctionExpr>(expression).function);
            return;
        case ExprKind::Unary: resolveBorrowed(*as<UnaryExpr>(expression).operand); return;
        case ExprKind::NonNull: resolveExpression(*as<NonNullExpr>(expression).operand); return;
        case ExprKind::Readonly: resolveExpression(*as<ReadonlyExpr>(expression).operand); return;
        case ExprKind::Binary: {
            auto& binary = as<BinaryExpr>(expression);
            resolveBorrowed(*binary.left);
            resolveBorrowed(*binary.right);
            return;
        }
        case ExprKind::Logical: {
            auto& logical = as<LogicalExpr>(expression);
            resolveExpression(*logical.left);
            resolveExpression(*logical.right);
            return;
        }
        case ExprKind::InstanceCheck: resolveInstanceCheck(as<InstanceCheckExpr>(expression)); return;
        case ExprKind::Member: resolveMember(as<MemberExpr>(expression)); return;
        case ExprKind::Index: {
            auto& index = as<IndexExpr>(expression);
            resolveBorrowed(*index.object);
            resolveExpression(*index.key);
            return;
        }
        case ExprKind::Call: {
            auto& call = as<CallExpr>(expression);
            resolveBorrowed(*call.callee);
            resolveTypes(call.typeArguments);
            resolveArguments(call.callee.get(), call.arguments);
            return;
        }
        case ExprKind::MethodCall: {
            auto& call = as<MethodCallExpr>(expression);
            resolveExpression(*call.object); // becomes the first argument
            if (membersOf(*call.object)) {
                const std::string& library = as<NameExpr>(*call.object).name;
                report_.error(call.nameSpan, "The functions of `" + library + "` do not take it as an argument",
                              "write `.` instead of `:`");
            }
            resolveTypes(call.typeArguments);
            resolveArguments(nullptr, call.arguments);
            return;
        }
    }
}

void Resolver::resolveFunction(FunctionNode& function) {
    functions_.push_back({&function});
    inNewScope([&] {
        declareTypeParameters(function.typeParameters);
        std::vector<std::string> names;
        for (FunctionNode::Parameter& parameter : function.parameters) {
            names.push_back(parameter.name);
            resolveType(parameter.annotation.get());
            if (parameter.name == "_") continue;
            parameter.symbol = declare(parameter.name, parameter.span, SymbolKind::Parameter, false);
        }
        resolveReturnType(function.returnAnnotation.get(), names);
        if (function.expressionBody) {
            resolveExpression(*function.expressionBody);
        } else {
            resolveBlock(function.body);
        }
    });
    functions_.pop_back();
}

// ─── Types ─────────────────────────────────────────────────

namespace {

// The direct parts of a type expression
std::vector<TypeExpr*> partsOf(TypeExpr& type) {
    std::vector<TypeExpr*> parts;
    const auto add = [&](const TypeExprPtr& part) {
        if (part) parts.push_back(part.get());
    };
    switch (type.kind) {
        case TypeExprKind::Null:
        case TypeExprKind::Literal:
        case TypeExprKind::TypeOf: break;
        case TypeExprKind::Name: std::ranges::for_each(as<NameTypeExpr>(type).arguments, add); break;
        case TypeExprKind::Template: std::ranges::for_each(as<TemplateTypeExpr>(type).types, add); break;
        case TypeExprKind::List: add(as<ListTypeExpr>(type).element); break;
        case TypeExprKind::Tuple:
            for (const TupleTypeExpr::Element& element : as<TupleTypeExpr>(type).elements) add(element.type);
            break;
        case TypeExprKind::Table: {
            const auto& table = as<TableTypeExpr>(type);
            for (const TableTypeExpr::Field& field : table.fields) add(field.type);
            for (const TableTypeExpr::Indexer& indexer : table.indexers) {
                add(indexer.key);
                add(indexer.value);
            }
            break;
        }
        case TypeExprKind::Arrow: {
            const auto& arrow = as<ArrowTypeExpr>(type);
            for (const TypeParameterNode& parameter : arrow.typeParameters) {
                add(parameter.bound);
                add(parameter.fallback);
            }
            for (const ArrowTypeExpr::Parameter& parameter : arrow.parameters) add(parameter.type);
            add(arrow.result);
            break;
        }
        case TypeExprKind::Union: std::ranges::for_each(as<UnionTypeExpr>(type).members, add); break;
        case TypeExprKind::Intersection: std::ranges::for_each(as<IntersectionTypeExpr>(type).members, add); break;
        case TypeExprKind::KeyOf: add(as<KeyOfTypeExpr>(type).object); break;
        case TypeExprKind::Readonly: add(as<ReadonlyTypeExpr>(type).type); break;
        case TypeExprKind::Predicate: add(as<PredicateTypeExpr>(type).type); break;
        case TypeExprKind::Infer: add(as<InferTypeExpr>(type).parameter.bound); break;
        case TypeExprKind::Access:
            add(as<AccessTypeExpr>(type).object);
            add(as<AccessTypeExpr>(type).key);
            break;
        case TypeExprKind::Mapped: {
            const auto& mapped = as<MappedTypeExpr>(type);
            for (const TypeExprPtr* part : {&mapped.key.bound, &mapped.name, &mapped.value}) add(*part);
            break;
        }
        case TypeExprKind::Conditional: {
            const auto& condition = as<ConditionalTypeExpr>(type);
            for (const TypeExprPtr* part : {&condition.subject, &condition.pattern, &condition.whenTrue, &condition.whenFalse}) {
                add(*part);
            }
            break;
        }
    }
    return parts;
}

struct Mentions {
    std::set<std::string> names;
    bool hasTypeOf = false;
};

void collectMentions(TypeExpr& type, Mentions& found) {
    found.hasTypeOf |= type.kind == TypeExprKind::TypeOf;
    if (const auto* name = tryAs<NameTypeExpr>(&type)) found.names.insert(name->name);
    for (TypeExpr* part : partsOf(type)) collectMentions(*part, found);
}

}

// A type with a `타입오브` needs the type of a variable, which is only known after its line. So does every type that uses it.
void Resolver::findTypesThatNeedValues(const std::vector<TypeAliasStmt*>& aliases, const std::vector<ClassStmt*>& classes) {
    struct Declaration {
        const TypeSymbol* symbol;
        bool& needsValues;
        Mentions mentions;

        void add(const TypeExprPtr& type) {
            if (type) collectMentions(*type, mentions);
        }
        void add(const std::vector<TypeParameterNode>& parameters) {
            for (const TypeParameterNode& parameter : parameters) {
                add(parameter.bound);
                add(parameter.fallback);
            }
        }
    };
    std::vector<Declaration> declarations;
    for (TypeAliasStmt* alias : aliases) {
        Declaration& declaration = declarations.emplace_back(alias->symbol, alias->needsValues);
        declaration.add(alias->typeParameters);
        declaration.add(alias->definition);
    }
    for (ClassStmt* statement : classes) {
        Declaration& declaration = declarations.emplace_back(statement->typeSymbol, statement->needsValues);
        declaration.add(statement->typeParameters);
        declaration.add(statement->base);
        for (const ClassStmt::Field& field : statement->fields) declaration.add(field.annotation);
        for (const ClassStmt::Method& method : statement->methods) {
            declaration.add(method.function->typeParameters);
            for (const FunctionNode::Parameter& parameter : method.function->parameters) declaration.add(parameter.annotation);
            declaration.add(method.function->returnAnnotation);
        }
    }

    std::set<std::string> found;
    for (bool hasChanged = true; hasChanged;) {
        hasChanged = false;
        for (Declaration& declaration : declarations) {
            const Mentions& mentions = declaration.mentions;
            const bool usesFound = std::ranges::any_of(mentions.names, [&](const std::string& name) { return found.contains(name); });
            if (declaration.needsValues || !(mentions.hasTypeOf || usesFound)) continue;
            declaration.needsValues = true;
            unreachedTypes_.insert(declaration.symbol);
            found.insert(declaration.symbol->name);
            hasChanged = true;
        }
    }
}

void Resolver::declareTypeParameter(TypeParameterNode& node) {
    node.symbol = declareType(node.name, node.span, TypeSymbolKind::Parameter);
    node.symbol->parameter = std::make_shared<TypeParameter>();
    node.symbol->parameter->name = node.name;
}

void Resolver::declareTypeParameters(std::vector<TypeParameterNode>& parameters) {
    for (TypeParameterNode& node : parameters) declareTypeParameter(node);
    for (TypeParameterNode& node : parameters) {
        resolveType(node.bound.get());
        resolveType(node.fallback.get());
    }
}

void Resolver::resolveTypes(std::vector<TypeExprPtr>& types) {
    for (const TypeExprPtr& type : types) resolveType(type.get());
}

void Resolver::resolveType(TypeExpr* type) {
    if (!type) return;
    switch (type->kind) {
        case TypeExprKind::Name: resolveTypeName(as<NameTypeExpr>(*type)); return;
        case TypeExprKind::Infer: resolveInferredType(as<InferTypeExpr>(*type)); return;
        case TypeExprKind::TypeOf: resolveTypeOf(*as<TypeOfTypeExpr>(*type).value); return;
        case TypeExprKind::Arrow: {
            auto& arrow = as<ArrowTypeExpr>(*type);
            inNewScope([&] {
                declareTypeParameters(arrow.typeParameters);
                std::vector<std::string> names;
                for (ArrowTypeExpr::Parameter& parameter : arrow.parameters) {
                    names.push_back(parameter.name);
                    resolveType(parameter.type.get());
                }
                resolveReturnType(arrow.result.get(), names);
            });
            return;
        }
        case TypeExprKind::Mapped: {
            auto& mapped = as<MappedTypeExpr>(*type);
            resolveType(mapped.key.bound.get());
            inNewScope([&] {
                declareTypeParameter(mapped.key);
                resolveType(mapped.name.get());
                resolveType(mapped.value.get());
            });
            return;
        }
        case TypeExprKind::Conditional: {
            // The names after 인퍼 are known in the first branch.
            auto& condition = as<ConditionalTypeExpr>(*type);
            condition.inferred.clear();
            resolveType(condition.subject.get());
            inNewScope([&] {
                patterns_.push_back({&condition, scope_});
                resolveType(condition.pattern.get());
                patterns_.pop_back();
                resolveType(condition.whenTrue.get());
            });
            resolveType(condition.whenFalse.get());
            return;
        }
        default:
            for (TypeExpr* part : partsOf(*type)) resolveType(part);
    }
}

namespace {

// type() returns these names, but they are not types.
std::string hintForValueKind(const std::string& name) {
    if (name == "게이블") return "write what the table holds; `{ [아무거나]: 아무거나 }` can hold anything";
    if (name == "게이함수") return "write what it takes and returns, like `(게이숫자) => 게이숫자`, or use `아무거나`";
    if (name == "게익체") return "write the name of one, like `고양이`, or use `모름`";
    return "";
}

}

void Resolver::resolveTypeName(NameTypeExpr& type) {
    type.symbol = scope_->findType(type.name);
    if (!type.symbol) {
        const bool isOfObject = classOfStatic_ && std::ranges::contains(classOfStatic_->typeParameters, type.name,
                                                                       &TypeParameterNode::name);
        report_.error(type.span, "Cannot find type `" + type.name + "`",
                      isOfObject ? "a function without `나` belongs to no object; give it its own `<" + type.name + ">`"
                                 : hintForValueKind(type.name));
    } else if (unreachedTypes_.contains(type.symbol)) {
        reportUnreached(type.span, type.name);
        type.symbol = nullptr;
    }
    resolveTypes(type.arguments);
}

void Resolver::reportUnreached(Span span, const std::string& name) {
    report_.error(span, "`" + name + "` is not known yet", "it depends on a `타입오브`; move its declaration above this");
}

void Resolver::resolveInferredType(InferTypeExpr& type) {
    TypeParameterNode& node = type.parameter;
    resolveType(node.bound.get());
    if (patterns_.empty()) {
        report_.error(type.span, "`인퍼` only works in the pattern of a condition", "write `T in 인퍼 U[] ? U : 절대`");
        node.symbol = nullptr;
        return;
    }
    const auto [condition, scope] = patterns_.back();
    if (const auto known = scope->types.find(node.name); known != scope->types.end()) {
        node.symbol = known->second; // twice the same name stands for one type that fits both places
        if (node.bound) report_.error(node.bound->span, "Only the first `인퍼 " + node.name + "` can have a bound");
        return;
    }
    Scope* inner = std::exchange(scope_, scope);
    declareTypeParameter(node);
    scope_ = inner;
    condition->inferred.push_back(node.symbol);
}

// Only the type of the value is used, so this does not count as a use of the variable.
void Resolver::resolveTypeOf(Expr& value) {
    if (auto* member = tryAs<MemberExpr>(&value)) return resolveTypeOf(*member->object);
    auto& name = as<NameExpr>(value);
    name.symbol = scope_->findValue(name.name);
    if (!name.symbol) {
        const std::string hint = isDeclaredBelow(name.name) ? "it is declared below; move the declaration above this" : "";
        report_.error(name.span, "Cannot find name `" + name.name + "`", hint);
    }
}

void Resolver::resolveReturnType(TypeExpr* type, const std::vector<std::string>& parameterNames) {
    if (auto* predicate = tryAs<PredicateTypeExpr>(type)) {
        const auto found = std::ranges::find(parameterNames, predicate->name);
        predicate->parameter = static_cast<size_t>(found - parameterNames.begin());
        if (found == parameterNames.end()) {
            report_.error(predicate->nameSpan, "`" + predicate->name + "` is not a parameter of this function");
        }
    }
    resolveType(type);
}

}
