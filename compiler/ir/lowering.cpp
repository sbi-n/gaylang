#include "compiler/ir/lowering.h"

#include "compiler/ir/type_guards.h"
#include "compiler/semantic/symbol.h"
#include "compiler/types/class_info.h"

#include <algorithm>
#include <utility>

namespace gay::ir {

LoweredModule Lowering::lower(const Module& module, bool canBeContinued) {
    std::vector<const ClassStmt*> declarations;
    for (const StmtPtr& statement : module.main.body.statements) {
        if (const auto* declaration = tryAs<ClassStmt>(statement.get())) declarations.push_back(declaration);
    }
    // Code above a declaration can already contain `x 인 고양이`.
    for (const ClassStmt* declaration : declarations) declaration->typeSymbol->classInfo->index = nextClass_++;
    findReplacements(declarations, canBeContinued);
    echo_ = module.echo;
    lowerFunction(module.main);
    return {std::move(functions_), std::move(classes_)};
}

uint32_t Lowering::lowerFunction(const FunctionNode& node) {
    beginFunction(node, nextIndex_++, node.name.empty() ? "<anonymous>" : node.name, node.parameters.size());
    addParameterGuards(*typeAs<FunctionType>(node.type));
    bindParameters(node);
    lowerBody(node);
    endFunction();
    return functions_.back().index;
}

void Lowering::beginFunction(const FunctionNode& node, uint32_t index, std::string name, size_t parameterCount) {
    const bool isTopLevel = states_.empty();
    const bool isNativeAround = !isTopLevel && state().isNativeInside;
    states_.push_back(std::make_unique<FunctionState>());
    state().node = &node;
    Function& function = state().function;
    function.index = index;
    function.name = std::move(name);
    function.source = &source_;
    function.span = node.span;
    function.parameterCount = static_cast<uint32_t>(parameterCount);
    function.registerCount = function.parameterCount;
    function.hasSelf = node.hasSelf();
    function.isTopLevel = isTopLevel;
    function.isNative = node.native ? node.native->isUsed : isNativeAround;
    state().isNativeInside = node.native && node.native->appliesInside ? function.isNative : isNativeAround;
    function.blocks.emplace_back();
}

void Lowering::endFunction() {
    functions_.push_back(std::move(state().function));
    states_.pop_back();
}

void Lowering::addParameterGuards(const FunctionType& type) {
    Function& function = state().function;
    for (const Type* parameter : type.parameters) {
        const TypeGuard rule = guardFor(store_, store_.constraintOf(parameter));
        function.parameterGuards.push_back(rule.typeName.empty() ? std::nullopt : std::optional(function.addGuard(rule)));
    }
}

void Lowering::bindParameters(const FunctionNode& node) {
    for (uint32_t i = 0; i < node.parameters.size(); i++) {
        const Symbol* symbol = node.parameters[i].symbol;
        if (!symbol) continue;
        if (symbol->isBoxed()) {
            initializeSymbol(*symbol, i, node.parameters[i].span);
        } else {
            state().registers[symbol] = i;
        }
    }
}

void Lowering::lowerBody(const FunctionNode& node) {
    if (node.expressionBody) {
        const Register result = lowerExpression(*node.expressionBody);
        terminate({TerminatorKind::Return, {result}, 0, 0, {node.expressionBody->span}});
        return;
    }
    lowerBlock(node.body);
    const Span end{node.body.span.end, node.body.span.end};
    const bool hasEcho = state().function.isTopLevel && echoRegister_ != NoRegister;
    terminate({TerminatorKind::Return, {hasEcho ? echoRegister_ : emitConstant({}, end)}, 0, 0, {end}});
}

// ─── Instructions ──────────────────────────────────────────

BlockId Lowering::newBlock() {
    std::vector<Block>& blocks = state().function.blocks;
    Block& block = blocks.emplace_back();
    const auto& tries = state().tries;
    const auto region = std::find_if(tries.rbegin(), tries.rend(), [](const TryRegion& item) {
        return item.handler.has_value();
    });
    if (region != tries.rend()) {
        block.handler = region->handler;
        block.errorRegister = region->errorRegister;
    }
    return static_cast<BlockId>(blocks.size() - 1);
}

// Ends the block. Code after it goes to a new block that nothing reaches, which the optimizer removes.
void Lowering::terminate(Terminator terminator) {
    state().function.blocks[state().currentBlock].terminator = std::move(terminator);
    switchTo(newBlock());
}

Register Lowering::emit(Op op, std::vector<Register> args, Span span, uint32_t index) {
    const Register dest = newRegister();
    state().function.blocks[state().currentBlock].instructions.push_back({op, dest, std::move(args), index, {span}});
    return dest;
}

void Lowering::emitEffect(Op op, std::vector<Register> args, Span span, uint32_t index) {
    auto& instructions = state().function.blocks[state().currentBlock].instructions;
    instructions.push_back({op, NoRegister, std::move(args), index, {span}});
}

Register Lowering::emitConstant(const Constant& constant, Span span) {
    return emit(Op::Constant, {}, span, state().function.addConstant(constant));
}

std::optional<Constant> Lowering::constantIn(Register reg) {
    const Function& function = state().function;
    const std::vector<Instruction>& instructions = function.blocks[state().currentBlock].instructions;
    if (instructions.empty() || instructions.back().dest != reg || instructions.back().op != Op::Constant) return std::nullopt;
    return function.constants[instructions.back().index];
}

void Lowering::emitCopy(Register dest, Register source, Span span) {
    state().function.blocks[state().currentBlock].instructions.push_back({Op::Copy, dest, {source}, 0, {span}});
}

void Lowering::guard(Register value, const Type* type, Span span) {
    const TypeGuard rule = guardFor(store_, type);
    if (rule.typeName.empty()) return;
    emitEffect(Op::Guard, {value}, span, state().function.addGuard(rule));
}

// ─── Variables ─────────────────────────────────────────────

Register Lowering::rawSymbol(const Symbol& symbol, Span span) {
    if (symbol.owner == state().node) return state().registers.at(&symbol);
    const auto& captures = state().node->captures;
    const auto index = std::ranges::find(captures, &symbol) - captures.begin();
    return emit(Op::GetCapture, {}, span, static_cast<uint32_t>(index));
}

Register Lowering::readSymbol(const Symbol& symbol, Span span) {
    if (symbol.constant) return emitConstant(*symbol.constant, span);
    const bool isInRegister = symbol.owner == state().node && symbol.isFixed();
    if (symbol.globalSlot && !isInRegister) {
        return emit(symbol.isFixed() ? Op::GetFixed : Op::GetGlobal, {}, span, *symbol.globalSlot);
    }
    const Register raw = rawSymbol(symbol, span);
    return symbol.isBoxed() ? emit(Op::GetBox, {raw}, span) : raw;
}

void Lowering::writeSymbol(const Symbol& symbol, Register value, Span span) {
    if (symbol.globalSlot) {
        emitEffect(Op::SetGlobal, {value}, span, *symbol.globalSlot);
    } else if (symbol.isBoxed()) {
        emitEffect(Op::SetBox, {rawSymbol(symbol, span), value}, span);
    } else {
        emitCopy(state().registers.at(&symbol), value, span);
    }
}

void Lowering::initializeSymbol(const Symbol& symbol, Register value, Span span) {
    if (symbol.needsEarlyBox && !symbol.globalSlot) {
        writeSymbol(symbol, value, span);
        return;
    }
    // A `결국` block is lowered several times, so every declaration of a variable gets a new register.
    const Register home = newRegister();
    state().registers[&symbol] = home;
    emitCopy(home, symbol.isBoxed() ? emit(Op::NewBox, {value}, span) : value, span);
    if (symbol.globalSlot) writeSymbol(symbol, home, span);
}

void Lowering::createEarlyBox(const Symbol& symbol) {
    if (!symbol.needsEarlyBox || symbol.globalSlot) return;
    const Register home = newRegister();
    state().registers[&symbol] = home;
    const Register empty = emitConstant({}, symbol.declaration);
    emitCopy(home, emit(Op::NewBox, {empty}, symbol.declaration), symbol.declaration);
}

// ─── Statements ────────────────────────────────────────────

void Lowering::lowerBlock(const gay::Block& block) {
    for (const StmtPtr& statement : block.statements) lowerStatement(*statement);
}

void Lowering::lowerStatement(const Stmt& statement) {
    switch (statement.kind) {
        case StmtKind::Expression: {
            const Expr* expression = as<ExpressionStmt>(statement).expression.get();
            const Register value = lowerExpression(*expression);
            if (expression == echo_) echoRegister_ = value;
            return;
        }
        case StmtKind::Variable: lowerVariable(as<VariableStmt>(statement)); return;
        case StmtKind::Assign: lowerAssign(as<AssignStmt>(statement)); return;
        case StmtKind::If: lowerIf(as<IfStmt>(statement)); return;
        case StmtKind::While: lowerWhile(as<WhileStmt>(statement)); return;
        case StmtKind::For: lowerFor(as<ForStmt>(statement)); return;
        case StmtKind::ForIn: lowerForIn(as<ForInStmt>(statement)); return;
        case StmtKind::Break: leaveLoop(true, statement.span); return;
        case StmtKind::Continue: leaveLoop(false, statement.span); return;
        case StmtKind::Return: lowerReturn(as<ReturnStmt>(statement)); return;
        case StmtKind::Try: lowerTry(as<TryStmt>(statement)); return;
        case StmtKind::Block: lowerBlock(as<BlockStmt>(statement).block); return;
        case StmtKind::Function: {
            const auto& function = as<FunctionStmt>(statement);
            lowerFunctionVariable(*function.symbol, *function.function, statement.span);
            return;
        }
        case StmtKind::Class: lowerClass(as<ClassStmt>(statement)); return;
        case StmtKind::TypeAlias:
        case StmtKind::Import: return;
    }
}

void Lowering::lowerVariable(const VariableStmt& statement) {
    Symbol& symbol = *statement.symbol;
    if (const auto* function = tryAs<FunctionExpr>(statement.initializer.get())) {
        lowerFunctionVariable(symbol, *function->function, statement.nameSpan);
        return;
    }
    createEarlyBox(symbol);
    const Register value = statement.initializer ? lowerExpression(*statement.initializer)
                                                 : emitConstant({}, statement.span);
    if (symbol.isFixed()) symbol.constant = constantIn(value);
    initializeSymbol(symbol, value, statement.nameSpan);
}

void Lowering::lowerFunctionVariable(Symbol& symbol, const FunctionNode& node, Span span) {
    createEarlyBox(symbol);
    if (symbol.isFixed()) symbol.functionIndex = nextIndex_; // already known to the calls inside the function
    const Register closure = lowerFunctionExpression(node, span);
    functions_.back().isRecursive = symbol.needsEarlyBox;
    initializeSymbol(symbol, closure, span);
}

void Lowering::lowerAssign(const AssignStmt& statement) {
    const Expr& target = *statement.target;
    const auto* name = tryAs<NameExpr>(&target);
    // Evaluates the table and the key once, for both reading and writing.
    const std::optional<Place> place = name ? std::nullopt : std::optional(placeOf(target));

    Register value;
    if (statement.op) {
        const Register current = name ? readSymbol(*name->symbol, target.span) : readPlace(*place);
        const Register operand = lowerExpression(*statement.value);
        const bool isConcat = isText(target) || isText(*statement.value);
        value = emitBinary(*statement.op, current, operand, isConcat, statement.span);
        if (target.guard) guard(value, target.guard, statement.span);
    } else {
        value = lowerExpression(*statement.value);
    }

    if (name) {
        writeSymbol(*name->symbol, value, statement.span);
    } else {
        writePlace(*place, value);
    }
}

void Lowering::lowerIf(const IfStmt& statement) {
    const BlockId thenBlock = newBlock();
    const BlockId otherwise = newBlock();
    const BlockId end = newBlock();
    lowerCondition(*statement.condition, thenBlock, otherwise);

    switchTo(thenBlock);
    lowerBlock(statement.thenBlock);
    jump(end, statement.span);

    switchTo(otherwise);
    if (statement.otherwise) lowerStatement(*statement.otherwise);
    jump(end, statement.span);
    switchTo(end);
}

void Lowering::lowerWhile(const WhileStmt& statement) {
    const BlockId head = newBlock();
    const BlockId body = newBlock();
    const BlockId end = newBlock();
    jump(head, statement.span);

    switchTo(head);
    lowerCondition(*statement.condition, body, end);

    switchTo(body);
    state().loops.push_back({end, head, state().tries.size()});
    lowerBlock(statement.body);
    state().loops.pop_back();
    jump(head, statement.span);
    switchTo(end);
}

void Lowering::lowerFor(const ForStmt& statement) {
    const auto* variable = tryAs<VariableStmt>(statement.initializer.get());
    if (statement.initializer) lowerStatement(*statement.initializer);

    const BlockId head = newBlock();
    const BlockId body = newBlock();
    const BlockId next = newBlock();
    const BlockId end = newBlock();
    jump(head, statement.span);

    switchTo(head);
    if (statement.condition) {
        lowerCondition(*statement.condition, body, end);
    } else {
        jump(body, statement.span);
    }

    switchTo(body);
    state().loops.push_back({end, next, state().tries.size()});
    lowerBlock(statement.body);
    state().loops.pop_back();
    jump(next, statement.span);

    switchTo(next);
    // Every round gets a new variable, so that every closure has its own i.
    if (variable && variable->symbol->isBoxed()) {
        const Register home = state().registers.at(variable->symbol);
        const Register current = emit(Op::GetBox, {home}, variable->nameSpan);
        emitCopy(home, emit(Op::NewBox, {current}, variable->nameSpan), variable->nameSpan);
    }
    if (statement.update) lowerStatement(*statement.update);
    jump(head, statement.span);
    switchTo(end);
}

void Lowering::lowerForIn(const ForInStmt& statement) {
    const Span span = statement.subject->span;
    const Register table = newRegister();
    emitCopy(table, lowerExpression(*statement.subject), span);
    const Register cursor = newRegister();
    emitCopy(cursor, emitConstant({}, span), span);

    const BlockId head = newBlock();
    const BlockId body = newBlock();
    const BlockId end = newBlock();
    jump(head, span);

    switchTo(head);
    emitCopy(cursor, emit(Op::NextCursor, {table, cursor}, span), span);
    terminate({TerminatorKind::Branch, {cursor}, body, end, {span}});

    switchTo(body);
    if (const Symbol* key = statement.key.symbol) {
        initializeSymbol(*key, emit(Op::CursorKey, {table, cursor}, span), statement.key.span);
    }
    if (statement.value && statement.value->symbol) {
        initializeSymbol(*statement.value->symbol, emit(Op::CursorValue, {table, cursor}, span), statement.value->span);
    }
    state().loops.push_back({end, head, state().tries.size()});
    lowerBlock(statement.body);
    state().loops.pop_back();
    jump(head, statement.span);
    switchTo(end);
}

void Lowering::leaveLoop(bool isBreak, Span span) {
    const LoopTarget loop = state().loops.back();
    runFinallyBlocks(loop.tryDepth);
    jump(isBreak ? loop.onBreak : loop.onContinue, span);
}

void Lowering::lowerReturn(const ReturnStmt& statement) {
    Register value = statement.value ? lowerExpression(*statement.value) : emitConstant({}, statement.span);
    if (!state().tries.empty()) {
        // The value to return is already decided, even if the `결국` changes the variable.
        const Register saved = newRegister();
        emitCopy(saved, value, statement.span);
        value = saved;
        runFinallyBlocks(0);
    }
    terminate({TerminatorKind::Return, {value}, 0, 0, {statement.span}});
}

// Runs every `결국` from the inside out. Its code counts as outside of the 시도 it belongs to.
void Lowering::runFinallyBlocks(size_t downTo) {
    std::vector<TryRegion> saved = state().tries;
    while (state().tries.size() > downTo) {
        const gay::Block* finallyBlock = state().tries.back().finallyBlock;
        state().tries.pop_back();
        if (!finallyBlock) continue;
        const BlockId block = newBlock();
        jump(block, finallyBlock->span);
        switchTo(block);
        lowerBlock(*finallyBlock);
    }
    state().tries = std::move(saved);
}

void Lowering::lowerTry(const TryStmt& statement) {
    const gay::Block* finallyBlock = statement.finallyBlock ? &*statement.finallyBlock : nullptr;
    const BlockId end = newBlock();
    const BlockId catchEntry = statement.catchBlock ? newBlock() : 0;
    const BlockId cleanupEntry = finallyBlock ? newBlock() : 0;
    const Register catchError = newRegister();
    const Register cleanupError = newRegister();

    // A `결국` adds one more region around the body and the whole 처리.
    if (finallyBlock) {
        state().function.pendingErrors.push_back(cleanupError);
        state().tries.push_back({cleanupEntry, cleanupError, finallyBlock});
    }

    const auto runRegion = [&](const gay::Block& block) {
        const BlockId entry = newBlock();
        jump(entry, block.span);
        switchTo(entry);
        lowerBlock(block);
    };
    const BlockId afterBody = newBlock();

    if (statement.catchBlock) state().tries.push_back({catchEntry, catchError, nullptr});
    runRegion(statement.body);
    if (statement.catchBlock) state().tries.pop_back();
    jump(afterBody, statement.span);

    if (statement.catchBlock) {
        switchTo(catchEntry);
        // The handler block was created before the 결국 region existed, so continue in a new block inside the region.
        const BlockId catchBody = newBlock();
        jump(catchBody, statement.catchBlock->span);
        switchTo(catchBody);
        if (statement.catchSymbol) initializeSymbol(*statement.catchSymbol, catchError, statement.catchNameSpan);
        lowerBlock(*statement.catchBlock);
        jump(afterBody, statement.span);
    }

    switchTo(afterBody);
    if (finallyBlock) {
        state().tries.pop_back();
        runRegion(*finallyBlock);
        jump(end, statement.span);

        switchTo(cleanupEntry);
        lowerBlock(*finallyBlock);
        terminate({TerminatorKind::Rethrow, {cleanupError}, 0, 0, {statement.span}});
    } else {
        jump(end, statement.span);
    }
    switchTo(end);
}

// ─── Expressions ────────────────────────────────────────────

Register Lowering::lowerExpression(const Expr& expression) {
    const Register value = lowerValue(expression);
    if (expression.guard) guard(value, expression.guard, expression.span);
    return value;
}

Register Lowering::lowerValue(const Expr& expression) {
    const Span span = expression.span;
    switch (expression.kind) {
        case ExprKind::Null: return emitConstant({}, span);
        case ExprKind::Boolean: return emitConstant(as<BooleanExpr>(expression).value, span);
        case ExprKind::Number: return emitConstant(as<NumberExpr>(expression).value, span);
        case ExprKind::String: return emitConstant(as<StringExpr>(expression).value, span);
        case ExprKind::Template: return lowerTemplate(as<TemplateExpr>(expression));
        case ExprKind::Name: return lowerName(as<NameExpr>(expression));
        case ExprKind::Table: return lowerTable(as<TableExpr>(expression));
        case ExprKind::Function: return lowerFunctionExpression(*as<FunctionExpr>(expression).function, span);
        case ExprKind::Unary: {
            const auto& unary = as<UnaryExpr>(expression);
            const Register operand = lowerExpression(*unary.operand);
            return emit(unary.op == UnaryOperator::Not ? Op::Not : Op::Negate, {operand}, span);
        }
        case ExprKind::NonNull: {
            const Register operand = lowerExpression(*as<NonNullExpr>(expression).operand);
            emitEffect(Op::RequireValue, {operand}, span);
            return operand;
        }
        case ExprKind::Readonly: return lowerExpression(*as<ReadonlyExpr>(expression).operand); // only matters to the types
        case ExprKind::Binary: return lowerBinary(as<BinaryExpr>(expression));
        case ExprKind::Logical: return lowerLogical(as<LogicalExpr>(expression));
        case ExprKind::InstanceCheck: {
            const auto& check = as<InstanceCheckExpr>(expression);
            return emit(Op::IsInstance, {lowerExpression(*check.value)}, span, check.symbol->classInfo->index);
        }
        case ExprKind::Member: {
            const auto& member = as<MemberExpr>(expression);
            if (member.symbol) return readSymbol(*member.symbol, span);
            if (member.method) return emitConstant(FunctionReference{*member.method->functionIndex}, span);
            return readPlace(placeOf(expression));
        }
        case ExprKind::Index: return readPlace(placeOf(expression));
        case ExprKind::Call: return lowerCall(as<CallExpr>(expression));
        case ExprKind::MethodCall: return lowerMethodCall(as<MethodCallExpr>(expression));
    }
    std::unreachable();
}

Register Lowering::lowerName(const NameExpr& expression) {
    return readSymbol(*expression.symbol, expression.span);
}

bool Lowering::isText(const Expr& expression) {
    const Type* type = store_.constraintOf(expression.type);
    const auto isTextType = [](const Type* member) {
        return member->kind == TypeKind::StringLiteral || member->kind == TypeKind::String || member->kind == TypeKind::Template;
    };
    const auto* unionType = typeAs<UnionType>(type);
    return unionType ? std::ranges::all_of(unionType->members, isTextType) : isTextType(type);
}

namespace {

Op opFor(BinaryOperator op) {
    switch (op) {
        case BinaryOperator::Add: return Op::Add;
        case BinaryOperator::Subtract: return Op::Subtract;
        case BinaryOperator::Multiply: return Op::Multiply;
        case BinaryOperator::Divide: return Op::Divide;
        case BinaryOperator::FloorDivide: return Op::FloorDivide;
        case BinaryOperator::Modulo: return Op::Modulo;
        case BinaryOperator::Power: return Op::Power;
        case BinaryOperator::Equal:
        case BinaryOperator::NotEqual: return Op::Equal;
        case BinaryOperator::Less:
        case BinaryOperator::Greater: return Op::Less;
        case BinaryOperator::LessEqual:
        case BinaryOperator::GreaterEqual: return Op::LessEqual;
    }
    std::unreachable();
}

}

Register Lowering::emitBinary(BinaryOperator op, Register left, Register right, bool isText, Span span) {
    if (op == BinaryOperator::Add && isText) return emit(Op::Concat, {left, right}, span);
    // a > b is the same as b < a.
    if (op == BinaryOperator::Greater || op == BinaryOperator::GreaterEqual) std::swap(left, right);
    const Register result = emit(opFor(op), {left, right}, span);
    return op == BinaryOperator::NotEqual ? emit(Op::Not, {result}, span) : result;
}

// `"a" + b + "c"` is joined at once, without strings in between.
void Lowering::collectConcat(const Expr& expression, std::vector<Register>& parts) {
    const auto* binary = tryAs<BinaryExpr>(&expression);
    const bool isConcat = binary && binary->op == BinaryOperator::Add && !expression.guard &&
                          (isText(*binary->left) || isText(*binary->right));
    if (!isConcat) {
        parts.push_back(lowerExpression(expression));
        return;
    }
    collectConcat(*binary->left, parts);
    collectConcat(*binary->right, parts);
}

Register Lowering::lowerBinary(const BinaryExpr& expression) {
    if (expression.op == BinaryOperator::Add && (isText(*expression.left) || isText(*expression.right))) {
        std::vector<Register> parts;
        collectConcat(*expression.left, parts);
        collectConcat(*expression.right, parts);
        return emit(Op::Concat, std::move(parts), expression.span);
    }
    const Register left = lowerExpression(*expression.left);
    const Register right = lowerExpression(*expression.right);
    return emitBinary(expression.op, left, right, false, expression.span);
}

Register Lowering::lowerTemplate(const TemplateExpr& expression) {
    std::vector<Register> parts;
    for (size_t i = 0; i < expression.texts.size(); i++) {
        if (!expression.texts[i].empty()) parts.push_back(emitConstant(expression.texts[i], expression.span));
        if (i < expression.values.size()) parts.push_back(lowerExpression(*expression.values[i]));
    }
    return emit(Op::Concat, std::move(parts), expression.span);
}

Register Lowering::lowerLogical(const LogicalExpr& expression) {
    const Span span = expression.span;
    if (expression.op == LogicalOperator::Coalesce) {
        return lowerCoalesce(lowerExpression(*expression.left), *expression.right, span);
    }
    const Register result = newRegister();
    const BlockId evaluateRight = newBlock();
    const BlockId end = newBlock();

    const bool isAnd = expression.op == LogicalOperator::And;
    emitCopy(result, lowerExpression(*expression.left), span);
    terminate({TerminatorKind::Branch, {result}, isAnd ? evaluateRight : end, isAnd ? end : evaluateRight, {span}});

    switchTo(evaluateRight);
    emitCopy(result, lowerExpression(*expression.right), span);
    jump(end, span);
    switchTo(end);
    return result;
}

// value ?? fallback
Register Lowering::lowerCoalesce(Register value, const Expr& fallback, Span span) {
    const Register result = newRegister();
    const BlockId evaluateFallback = newBlock();
    const BlockId end = newBlock();
    emitCopy(result, value, span);
    const Register null = emitConstant({}, span);
    terminate({TerminatorKind::BranchEqual, {result, null}, evaluateFallback, end, {span}});

    switchTo(evaluateFallback);
    emitCopy(result, lowerExpression(fallback), span);
    jump(end, span);
    switchTo(end);
    return result;
}

// A condition branches directly, without producing 찐 or 구라 first.
void Lowering::lowerCondition(const Expr& expression, BlockId whenTrue, BlockId whenFalse) {
    if (const auto* unary = tryAs<UnaryExpr>(&expression); unary && unary->op == UnaryOperator::Not) {
        lowerCondition(*unary->operand, whenFalse, whenTrue);
        return;
    }
    const auto* logical = tryAs<LogicalExpr>(&expression);
    if (logical && logical->op != LogicalOperator::Coalesce) {
        const BlockId right = newBlock();
        if (logical->op == LogicalOperator::And) {
            lowerCondition(*logical->left, right, whenFalse);
        } else {
            lowerCondition(*logical->left, whenTrue, right);
        }
        switchTo(right);
        lowerCondition(*logical->right, whenTrue, whenFalse);
        return;
    }
    const Register value = lowerExpression(expression);
    terminate({TerminatorKind::Branch, {value}, whenTrue, whenFalse, {expression.span}});
}

Register Lowering::lowerTable(const TableExpr& expression) {
    constexpr size_t ChunkSize = 64;
    const auto count = [&](TableExpr::ItemKind kind) {
        return static_cast<size_t>(std::ranges::count(expression.items, kind, &TableExpr::Item::kind));
    };
    const uint32_t size = tableSize(count(TableExpr::ItemKind::Named), count(TableExpr::ItemKind::Positional));
    const Register table = emit(Op::NewTable, {}, expression.span, size);
    std::vector<Register> pending;
    uint32_t nextIndex = 0;
    bool hasComputedKey = false;
    const auto flush = [&] {
        if (pending.empty()) return;
        const auto count = static_cast<uint32_t>(pending.size());
        pending.insert(pending.begin(), table);
        emitEffect(Op::AppendItems, std::exchange(pending, {}), expression.span, nextIndex);
        nextIndex += count;
    };

    for (const TableExpr::Item& item : expression.items) {
        switch (item.kind) {
            case TableExpr::ItemKind::Positional:
                pending.push_back(lowerExpression(*item.value));
                if (pending.size() == ChunkSize) flush();
                break;
            case TableExpr::ItemKind::Named: {
                const Register value = lowerExpression(*item.value);
                // After a computed key, the name may already exist by chance.
                emitEffect(hasComputedKey ? Op::SetField : Op::AddField, {table, value}, item.keySpan,
                           state().function.addConstant(item.name));
                break;
            }
            case TableExpr::ItemKind::Computed: {
                hasComputedKey = true;
                const Register key = lowerExpression(*item.key);
                const Register value = lowerExpression(*item.value);
                emitEffect(Op::SetIndex, {table, key, value}, item.keySpan);
                break;
            }
        }
    }
    flush();
    return table;
}

Register Lowering::lowerFunctionExpression(const FunctionNode& node, Span span) {
    const uint32_t index = lowerFunction(node);
    std::vector<Register> captured;
    for (const Symbol* symbol : node.captures) captured.push_back(rawSymbol(*symbol, span));
    return emit(Op::NewClosure, std::move(captured), span, index);
}

Register Lowering::lowerCall(const CallExpr& expression) {
    const auto* name = tryAs<NameExpr>(expression.callee.get());
    const auto* member = tryAs<MemberExpr>(expression.callee.get());
    const Symbol* symbol = name ? name->symbol : member ? member->symbol : nullptr;
    if (symbol && symbol->builtin != Builtin::Ordinary) return lowerBuiltinCall(expression, *symbol);
    if (expression.facts.parent) return lowerParentConstructor(expression);
    if (name && name->symbol->kind == SymbolKind::Class) return lowerCreation(expression, *name->symbol->classInfo);

    std::vector<Register> args{lowerExpression(*expression.callee)};
    for (const ExprPtr& argument : expression.arguments) args.push_back(lowerExpression(*argument));
    return emitCall(std::move(args), expression.facts, expression.span,
                    name ? name->symbol->functionIndex.value_or(UnknownFunction) : UnknownFunction);
}

// These have an instruction of their own.
Register Lowering::lowerBuiltinCall(const CallExpr& expression, const Symbol& callee) {
    const Span span = expression.span;
    std::vector<Register> args;
    for (const ExprPtr& argument : expression.arguments) args.push_back(lowerExpression(*argument));
    switch (callee.builtin) {
        case Builtin::Len: return emit(Op::Length, {args.front()}, span);
        case Builtin::OfNumber: return emit(Op::Math, {args.front()}, span, *callee.globalSlot);
        case Builtin::Error:
            terminate({TerminatorKind::Error, {args.front()}, 0, 0, {span}});
            return newRegister(); // nothing reaches the code that uses it
        case Builtin::Minimum:
        case Builtin::Maximum: {
            if (args.size() == 1) break;
            Register result = args.front();
            const Op op = callee.builtin == Builtin::Minimum ? Op::Minimum : Op::Maximum;
            for (size_t i = 1; i < args.size(); i++) result = emit(op, {result, args[i]}, span);
            return result;
        }
        default: break;
    }
    args.insert(args.begin(), readSymbol(callee, span));
    return emitCall(std::move(args), expression.facts, span);
}

Register Lowering::lowerMethodCall(const MethodCallExpr& expression) {
    const Register object = lowerExpression(*expression.object);
    std::vector<Register> args{lowerMethod(object, expression), object};
    for (const ExprPtr& argument : expression.arguments) args.push_back(lowerExpression(*argument));
    return emitCall(std::move(args), expression.facts, expression.span);
}

Register Lowering::emitCall(std::vector<Register> args, const CallFacts& facts, Span span, uint32_t function) {
    return emit(facts.isDynamic ? Op::CallDynamic : Op::Call, std::move(args), span, function);
}

}
