#include "compiler/syntax/parser.h"

#include <algorithm>

namespace gay {

std::vector<StmtPtr> Parser::parseStatements(TokenKind end) {
    std::vector<StmtPtr> statements;
    while (!check(end) && !check(TokenKind::EndOfFile)) {
        if (match(TokenKind::Semicolon)) continue; // empty statement
        const size_t before = position_;
        const int openBrackets = openBrackets_;
        try {
            statements.push_back(parseStatement());
        } catch (const SyntaxError&) {
            openBrackets_ = openBrackets;
            if (position_ == before) advance();
            skipToNextStatement(before);
        }
    }
    return statements;
}

void Parser::skipToNextStatement(size_t begin) {
    int openBraces = 0; // the statement may have failed inside a table
    for (size_t i = begin; i < position_; i++) {
        openBraces += tokens_[i].kind == TokenKind::LeftBrace;
        openBraces -= tokens_[i].kind == TokenKind::RightBrace;
    }
    while (!check(TokenKind::EndOfFile)) {
        if (openBraces <= 0 && (peek().startsLine || check(TokenKind::RightBrace))) return;
        if (check(TokenKind::LeftBrace)) openBraces++;
        if (check(TokenKind::RightBrace)) openBraces--;
        advance();
    }
}

// A statement ends with `;` or a newline. The last one of a block can also end with `}`.
bool Parser::isAtStatementEnd() const {
    return check(TokenKind::Semicolon) || check(TokenKind::RightBrace) || check(TokenKind::EndOfFile) || peek().startsLine;
}

void Parser::expectStatementEnd() {
    if (match(TokenKind::Semicolon) || isAtStatementEnd()) return;
    fail(peek(), "Expected the statement to end here", "put a newline or `;` between statements");
}

StmtPtr Parser::parseStatement() {
    NestingScope nesting(*this);
    switch (peek().kind) {
        case TokenKind::At: return parseStatementWithAttributes();
        case TokenKind::Export: return parseExport();
        case TokenKind::Import: return parseImport();
        case TokenKind::Let:
        case TokenKind::Const: {
            StmtPtr variable = parseVariable(false);
            expectStatementEnd();
            return variable;
        }
        case TokenKind::TypeAlias: return parseTypeAlias(false);
        case TokenKind::Function: return parseFunctionStatement(false);
        case TokenKind::Class: return parseClass(false);
        case TokenKind::If: return parseIf();
        case TokenKind::While: return parseWhile();
        case TokenKind::For: return parseFor();
        case TokenKind::Return: return parseReturn();
        case TokenKind::Try: return parseTry();
        case TokenKind::Break: {
            const Span begin = advance().span;
            expectStatementEnd();
            return finish(std::make_unique<BreakStmt>(), begin);
        }
        case TokenKind::Continue: {
            const Span begin = advance().span;
            expectStatementEnd();
            return finish(std::make_unique<ContinueStmt>(), begin);
        }
        case TokenKind::LeftBrace: {
            const Span begin = peek().span;
            auto statement = std::make_unique<BlockStmt>();
            statement->block = parseBlock();
            return finish(std::move(statement), begin);
        }
        case TokenKind::ElseIf:
        case TokenKind::Else: fail(peek(), "`" + peek().text + "` without a preceding `만약`");
        case TokenKind::RightBrace: fail(peek(), "Unmatched `}`");
        case TokenKind::Hash: fail(peek(), "An attribute with `#` must be at the top of the file");
        case TokenKind::Catch:
        case TokenKind::Finally: fail(peek(), "`" + peek().text + "` without a preceding `시도`");
        default: {
            StmtPtr statement = parseAssignmentOrExpression();
            expectStatementEnd();
            return statement;
        }
    }
}

StmtPtr Parser::parseExport() {
    advance();
    switch (peek().kind) {
        case TokenKind::Let: fail(peek(), "Cannot export a `조이고` variable", "use `쪼이고`, or export a function that changes it");
        case TokenKind::Const: {
            StmtPtr variable = parseVariable(true);
            expectStatementEnd();
            return variable;
        }
        case TokenKind::TypeAlias: return parseTypeAlias(true);
        case TokenKind::Function: return parseFunctionStatement(true);
        case TokenKind::Class: return parseClass(true);
        case TokenKind::At: fail(peek(), "An attribute comes before `내보내기`");
        default: fail(peek(), "Only `쪼이고`, `게이함수`, `게익체` and `유형` can follow `내보내기`");
    }
}

StmtPtr Parser::parseImport() {
    const Span begin = advance().span;
    auto statement = std::make_unique<ImportStmt>();
    expect(TokenKind::LeftBrace, "`{`");
    while (!check(TokenKind::RightBrace)) {
        const Token name = expect(TokenKind::Identifier, "a name to import");
        statement->names.push_back({name.text, name.span});
        if (!match(TokenKind::Comma)) break;
    }
    expect(TokenKind::RightBrace, "`}`");
    const Token path = expect(TokenKind::String, "a file path string");
    statement->path = path.text;
    statement->pathSpan = path.span;
    expectStatementEnd();
    return finish(std::move(statement), begin);
}

StmtPtr Parser::parseVariable(bool isExported) {
    const Token keyword = advance();
    auto statement = std::make_unique<VariableStmt>();
    statement->isConst = keyword.kind == TokenKind::Const;
    statement->isExported = isExported;
    if (check(TokenKind::LeftBrace) || check(TokenKind::LeftBracket)) {
        fail(peek(), "A table cannot be taken apart here", "read the fields one by one");
    }
    const Token name = expect(TokenKind::Identifier, "a variable name");
    statement->name = name.text;
    statement->nameSpan = name.span;
    statement->annotation = parseOptionalAnnotation();
    if (match(TokenKind::Equal)) statement->initializer = parseExpression();
    return finish(std::move(statement), keyword.span);
}

StmtPtr Parser::parseTypeAlias(bool isExported) {
    const Span begin = advance().span;
    auto statement = std::make_unique<TypeAliasStmt>();
    statement->isExported = isExported;
    const Token name = expect(TokenKind::Identifier, "a type name");
    statement->name = name.text;
    statement->nameSpan = name.span;
    statement->typeParameters = parseTypeParameters();
    expect(TokenKind::Equal, "`=`");
    statement->definition = parseType();
    expectStatementEnd();
    return finish(std::move(statement), begin);
}

StmtPtr Parser::parseFunctionStatement(bool isExported) {
    const Span begin = advance().span;
    auto statement = std::make_unique<FunctionStmt>();
    statement->isExported = isExported;
    statement->function = std::make_unique<FunctionNode>();
    FunctionNode& function = *statement->function;

    const Token name = expect(TokenKind::Identifier, "a function name");
    function.name = name.text;
    statement->nameSpan = name.span;
    function.typeParameters = parseTypeParameters();
    function.parameters = parseParameters();
    function.returnAnnotation = parseReturnAnnotation();
    function.body = parseBlock();
    function.span = begin.to(previous().span);
    return finish(std::move(statement), begin);
}

// ─── 게익체 ───────────────────────────────────────────────

// 게익체 고양이<T> 확장 동물 { ... }
StmtPtr Parser::parseClass(bool isExported) {
    const Span begin = advance().span;
    auto statement = std::make_unique<ClassStmt>();
    statement->isExported = isExported;
    const Token name = expect(TokenKind::Identifier, "a name for the `게익체`");
    statement->name = name.text;
    statement->nameSpan = name.span;
    statement->typeParameters = parseTypeParameters();
    if (checkWord("확장")) {
        advance();
        statement->base = parsePrimaryType();
        if (statement->base->kind != TypeExprKind::Name) {
            report_.error(statement->base->span, "Only a `게익체` can follow `확장`");
            throw SyntaxError{};
        }
        if (check(TokenKind::Comma)) fail(peek(), "A `게익체` can only extend one other");
    }
    parseClassMembers(*statement);
    const bool hasConstructor = std::ranges::any_of(statement->methods, &ClassStmt::Method::isConstructor);
    if (!hasConstructor) {
        statement->implicitConstructor = std::make_unique<FunctionNode>();
        statement->implicitConstructor->name = name.text;
        statement->implicitConstructor->span = name.span;
        statement->implicitConstructor->body.span = name.span;
    }
    return finish(std::move(statement), begin);
}

void Parser::parseClassMembers(ClassStmt& statement) {
    BlockScope scope(*this);
    if (!check(TokenKind::LeftBrace)) {
        const bool wantsParent = check(TokenKind::Colon) || check(TokenKind::LeftParen) || check(TokenKind::In);
        fail(peek(), "Expected `{`", wantsParent ? "to extend another one, write `확장 동물` after the name" : "");
    }
    const Token open = advance();
    while (!check(TokenKind::RightBrace) && !check(TokenKind::EndOfFile)) {
        if (match(TokenKind::Semicolon)) continue;
        const size_t before = position_;
        const int openBrackets = openBrackets_;
        try {
            parseClassMember(statement);
        } catch (const SyntaxError&) {
            openBrackets_ = openBrackets;
            if (position_ == before) advance();
            skipToNextStatement(before);
        }
    }
    if (!check(TokenKind::RightBrace)) fail(open, "Unclosed `{`");
    advance();
}

// 내부 리드온리 name?: Type = value    or    내부 name(나, ...): Type { ... }
void Parser::parseClassMember(ClassStmt& statement) {
    NestingScope nesting(*this);
    const bool hasAttributes = check(TokenKind::At);
    const auto native = parseAttributes();
    const Span begin = peek().span;
    bool isPrivate = false;
    bool isReadonly = false;
    while (isPropertyName(peek(1))) { // otherwise the word is the name of a field
        if (!isPrivate && checkWord("내부")) {
            isPrivate = true;
        } else if (!isReadonly && check(TokenKind::Readonly)) {
            isReadonly = true;
        } else {
            break;
        }
        advance();
    }
    if (check(TokenKind::Function) && isPropertyName(peek(1))) {
        fail(peek(), "A method is written without `게이함수`", "write `" + peek(1).text + "(나, ...) { ... }`");
    }
    if (check(TokenKind::Let) || check(TokenKind::Const)) {
        const std::string hint = check(TokenKind::Const) ? "write `리드온리 name: Type`" : "write `name: Type`";
        if (isPropertyName(peek(1))) fail(peek(), "A field is written without `" + peek().text + "`", hint);
    }
    const Token name = expectPropertyName();
    const auto endMember = [&](const std::string& kind) {
        if (match(TokenKind::Comma) || match(TokenKind::Semicolon) || isAtStatementEnd()) return;
        fail(peek(), "Expected the " + kind + " to end here", "put a newline, `,` or `;` between members");
    };

    if (!check(TokenKind::LeftParen) && !check(TokenKind::Less)) {
        ClassStmt::Field field{name.text, name.span, isPrivate, isReadonly};
        field.isOptional = match(TokenKind::Question);
        field.annotation = parseOptionalAnnotation();
        if (match(TokenKind::Equal)) field.initializer = parseExpression();
        if (hasAttributes) applyAttributes(native, field.initializer.get(), name.span);
        if (!field.annotation && !field.initializer) {
            fail(name, "The field `" + name.text + "` needs a type or a value", "write `" + name.text + ": Type`");
        }
        endMember("field");
        statement.fields.push_back(std::move(field));
        return;
    }

    if (isReadonly) report_.error(begin, "A method cannot be `리드온리`", "methods can never be changed");
    ClassStmt::Method method{name.span, isPrivate};
    method.isConstructor = name.text == statement.name;
    method.function = std::make_unique<FunctionNode>();
    FunctionNode& function = *method.function;
    function.name = name.text;
    function.native = native;
    function.typeParameters = parseTypeParameters();
    function.parameters = parseParameters();
    function.returnAnnotation = parseReturnAnnotation();
    if (check(TokenKind::Arrow) || check(TokenKind::Equal)) fail(peek(), "The body of a method is written in `{ ... }`");
    method.isAbstract = !check(TokenKind::LeftBrace);
    if (method.isAbstract) {
        function.body.span = name.span;
        endMember("method");
    } else {
        function.body = parseBlock();
    }
    function.span = begin.to(previous().span);
    if (!method.isAbstract) match(TokenKind::Comma);
    statement.methods.push_back(std::move(method));
}

// ─── Control flow ─────────────────────────────────────────

ExprPtr Parser::parseCondition() {
    expect(TokenKind::LeftParen, "`(`");
    BracketScope brackets(*this);
    ExprPtr condition = parseExpression();
    if (check(TokenKind::Equal)) fail(peek(), "Cannot assign inside a condition", "use `==` to compare");
    expect(TokenKind::RightParen, "`)`");
    return condition;
}

StmtPtr Parser::parseIf() {
    NestingScope nesting(*this);
    const Span begin = advance().span;
    auto statement = std::make_unique<IfStmt>();
    statement->condition = parseCondition();
    statement->thenBlock = parseBlock();
    if (check(TokenKind::ElseIf)) {
        statement->otherwise = parseIf();
    } else if (match(TokenKind::Else)) {
        if (check(TokenKind::If)) fail(peek(), "`만약` cannot follow `그 외`", "write `또는 (condition) { ... }`");
        const Span blockBegin = peek().span;
        auto otherwise = std::make_unique<BlockStmt>();
        otherwise->block = parseBlock();
        statement->otherwise = finish(std::move(otherwise), blockBegin);
    }
    return finish(std::move(statement), begin);
}

StmtPtr Parser::parseWhile() {
    const Span begin = advance().span;
    auto statement = std::make_unique<WhileStmt>();
    statement->condition = parseCondition();
    statement->body = parseBlock();
    return finish(std::move(statement), begin);
}

StmtPtr Parser::parseFor() {
    const Token keyword = advance();
    expect(TokenKind::LeftParen, "`(`");

    const bool isForIn = check(TokenKind::Identifier) &&
                         (peek(1).kind == TokenKind::In || peek(1).kind == TokenKind::Comma);
    if (isForIn) return parseForIn(keyword);

    auto statement = std::make_unique<ForStmt>();
    {
        BracketScope brackets(*this);
        if (check(TokenKind::Let) || check(TokenKind::Const)) {
            statement->initializer = parseVariable(false);
        } else if (!check(TokenKind::Semicolon)) {
            statement->initializer = parseAssignmentOrExpression();
        }
        expect(TokenKind::Semicolon, "`;`");
        if (!check(TokenKind::Semicolon)) statement->condition = parseExpression();
        expect(TokenKind::Semicolon, "`;`");
        if (!check(TokenKind::RightParen)) statement->update = parseAssignmentOrExpression();
        expect(TokenKind::RightParen, "`)`");
    }
    statement->body = parseBlock();
    return finish(std::move(statement), keyword.span);
}

StmtPtr Parser::parseForIn(Token keyword) {
    auto statement = std::make_unique<ForInStmt>();
    {
        BracketScope brackets(*this);
        const Token key = advance();
        statement->key = {key.text, key.span};
        if (match(TokenKind::Comma)) {
            const Token value = expect(TokenKind::Identifier, "a name for the value");
            statement->value = {value.text, value.span};
        }
        expect(TokenKind::In, "`in`");
        statement->subject = parseExpression();
        expect(TokenKind::RightParen, "`)`");
    }
    statement->body = parseBlock();
    return finish(std::move(statement), keyword.span);
}

StmtPtr Parser::parseReturn() {
    const Span begin = advance().span;
    auto statement = std::make_unique<ReturnStmt>();
    const bool hasValue = !peek().startsLine && !check(TokenKind::RightBrace) && !check(TokenKind::EndOfFile) &&
                          !check(TokenKind::Semicolon);
    if (hasValue) statement->value = parseExpression();
    expectStatementEnd();
    return finish(std::move(statement), begin);
}

StmtPtr Parser::parseTry() {
    const Span begin = advance().span;
    auto statement = std::make_unique<TryStmt>();
    statement->body = parseBlock();
    if (match(TokenKind::Catch)) {
        if (match(TokenKind::LeftParen)) {
            const Token name = expect(TokenKind::Identifier, "a name for the error");
            statement->catchName = name.text;
            statement->catchNameSpan = name.span;
            expect(TokenKind::RightParen, "`)`");
        }
        statement->catchBlock = parseBlock();
    }
    if (match(TokenKind::Finally)) statement->finallyBlock = parseBlock();
    if (!statement->catchBlock && !statement->finallyBlock) {
        fail(peek(), "`시도` needs a `처리` or `결국`");
    }
    return finish(std::move(statement), begin);
}

Block Parser::parseBlock() {
    BlockScope scope(*this);
    Block block;
    if (!check(TokenKind::LeftBrace)) fail(peek(), "Expected `{`", "a body always needs `{ ... }`");
    const Token open = advance();
    block.statements = parseStatements(TokenKind::RightBrace);
    if (!check(TokenKind::RightBrace)) fail(open, "Unclosed `{`");
    advance();
    block.span = open.span.to(previous().span);
    return block;
}

namespace {

struct AssignmentOperator {
    std::optional<BinaryOperator> op;
};

std::optional<AssignmentOperator> assignmentOperator(TokenKind kind) {
    switch (kind) {
        case TokenKind::Equal: return AssignmentOperator{};
        case TokenKind::PlusEqual: return AssignmentOperator{BinaryOperator::Add};
        case TokenKind::MinusEqual: return AssignmentOperator{BinaryOperator::Subtract};
        case TokenKind::StarEqual: return AssignmentOperator{BinaryOperator::Multiply};
        case TokenKind::SlashEqual: return AssignmentOperator{BinaryOperator::Divide};
        case TokenKind::TildeSlashEqual: return AssignmentOperator{BinaryOperator::FloorDivide};
        case TokenKind::PercentEqual: return AssignmentOperator{BinaryOperator::Modulo};
        case TokenKind::StarStarEqual: return AssignmentOperator{BinaryOperator::Power};
        default: return std::nullopt;
    }
}

bool isAssignable(const Expr& target) {
    return target.kind == ExprKind::Name || target.kind == ExprKind::Member || target.kind == ExprKind::Index;
}

bool isCall(const Expr& expression) {
    return expression.kind == ExprKind::Call || expression.kind == ExprKind::MethodCall;
}

}

StmtPtr Parser::parseAssignmentOrExpression() {
    const Span begin = peek().span;
    ExprPtr expression = parseExpression();

    if (const auto assignment = assignmentOperator(peek().kind)) {
        if (!isAssignable(*expression)) {
            report_.error(expression->span, "Cannot assign to this expression", "only variables and table fields can be assigned");
        }
        auto statement = std::make_unique<AssignStmt>();
        statement->operatorSpan = advance().span;
        statement->target = std::move(expression);
        statement->op = assignment->op;
        statement->value = parseExpression();
        if (!isAssignable(*statement->target)) throw SyntaxError{};
        return finish(std::move(statement), begin);
    }

    const bool isComplete = isAtStatementEnd() || check(TokenKind::RightParen);
    if (!isCall(*expression) && isComplete && mode_ == ParseMode::File) {
        report_.error(expression->span, "This expression does nothing", "use its value or call a function");
    }
    auto statement = std::make_unique<ExpressionStmt>();
    statement->expression = std::move(expression);
    return finish(std::move(statement), begin);
}

}
