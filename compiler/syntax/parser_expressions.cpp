#include "compiler/syntax/parser.h"

namespace gay {

namespace {

constexpr int ComparisonPrecedence = 4;

struct InfixOperator {
    int precedence;
    std::optional<LogicalOperator> logical;
    BinaryOperator binary{};
};

std::optional<InfixOperator> infixOperator(TokenKind kind) {
    switch (kind) {
        case TokenKind::PipePipe: return InfixOperator{1, LogicalOperator::Or};
        case TokenKind::QuestionQuestion: return InfixOperator{1, LogicalOperator::Coalesce};
        case TokenKind::AmpAmp: return InfixOperator{2, LogicalOperator::And};
        case TokenKind::EqualEqual: return InfixOperator{3, {}, BinaryOperator::Equal};
        case TokenKind::BangEqual: return InfixOperator{3, {}, BinaryOperator::NotEqual};
        case TokenKind::Less: return InfixOperator{ComparisonPrecedence, {}, BinaryOperator::Less};
        case TokenKind::LessEqual: return InfixOperator{ComparisonPrecedence, {}, BinaryOperator::LessEqual};
        case TokenKind::Greater: return InfixOperator{ComparisonPrecedence, {}, BinaryOperator::Greater};
        case TokenKind::GreaterEqual: return InfixOperator{ComparisonPrecedence, {}, BinaryOperator::GreaterEqual};
        case TokenKind::Plus: return InfixOperator{5, {}, BinaryOperator::Add};
        case TokenKind::Minus: return InfixOperator{5, {}, BinaryOperator::Subtract};
        case TokenKind::Star: return InfixOperator{6, {}, BinaryOperator::Multiply};
        case TokenKind::Slash: return InfixOperator{6, {}, BinaryOperator::Divide};
        case TokenKind::TildeSlash: return InfixOperator{6, {}, BinaryOperator::FloorDivide};
        case TokenKind::Percent: return InfixOperator{6, {}, BinaryOperator::Modulo};
        default: return std::nullopt;
    }
}

}

// A line that starts with an operator continues the line before. `(` and `[` can also start a statement, so they do.
// JS would continue here too, and call the value of the last line if a semicolon is missing.
bool Parser::canContinueWith(const Token& token) const {
    if (openBrackets_ > 0 || !token.startsLine) return true;
    switch (token.kind) {
        case TokenKind::LeftParen:
        case TokenKind::LeftBracket:
        case TokenKind::Bang: return false;
        default: return true;
    }
}

ExprPtr Parser::parseExpression() {
    return parseBinary(1);
}

ExprPtr Parser::parseBinary(int minimumPrecedence) {
    const Span begin = peek().span;
    NestingScope nesting(*this);
    ExprPtr left = parseUnary();
    while (canContinueWith(peek())) {
        if (check(TokenKind::In) && minimumPrecedence <= ComparisonPrecedence) {
            nesting.deepen();
            left = parseInstanceCheck(std::move(left), begin);
            continue;
        }

        const auto infix = infixOperator(peek().kind);
        if (!infix || infix->precedence < minimumPrecedence) break;
        advance();
        nesting.deepen();
        ExprPtr right = parseBinary(infix->precedence + 1);

        if (infix->logical) {
            auto node = std::make_unique<LogicalExpr>();
            node->op = *infix->logical;
            node->left = std::move(left);
            node->right = std::move(right);
            left = finish(std::move(node), begin);
        } else {
            auto node = std::make_unique<BinaryExpr>();
            node->op = infix->binary;
            node->left = std::move(left);
            node->right = std::move(right);
            left = finish(std::move(node), begin);
        }
    }
    return left;
}

// value in 고양이
ExprPtr Parser::parseInstanceCheck(ExprPtr value, Span begin) {
    advance();
    if (check(TokenKind::Class)) fail(peek(), "`게익체` is not the name of one", "write `type(x) == \"게익체\"`");
    if (!check(TokenKind::Identifier)) {
        fail(peek(), "Expected the name of a `게익체` after `in`",
             "for a key write `표[열쇠] != 보추`, for an element `게이블.포함(목록, 값)`");
    }
    const Token name = advance();
    if (check(TokenKind::Less)) fail(peek(), "An object does not know its type arguments", "write `in " + name.text + "`");
    auto node = std::make_unique<InstanceCheckExpr>();
    node->value = std::move(value);
    node->className = name.text;
    node->nameSpan = name.span;
    return finish(std::move(node), begin);
}

ExprPtr Parser::parseUnary() {
    const Span begin = peek().span;
    if (!check(TokenKind::Bang) && !check(TokenKind::Minus) && !check(TokenKind::Readonly)) return parsePower();

    NestingScope nesting(*this);
    if (match(TokenKind::Readonly)) {
        auto node = std::make_unique<ReadonlyExpr>();
        node->operand = parseUnary();
        return finish(std::move(node), begin);
    }
    auto node = std::make_unique<UnaryExpr>();
    node->op = advance().kind == TokenKind::Bang ? UnaryOperator::Not : UnaryOperator::Negate;
    node->operand = parseUnary();
    return finish(std::move(node), begin);
}

ExprPtr Parser::parsePower() {
    const Span begin = peek().span;
    ExprPtr base = parsePostfix();
    if (!check(TokenKind::StarStar)) return base;

    advance();
    auto node = std::make_unique<BinaryExpr>();
    node->op = BinaryOperator::Power;
    node->left = std::move(base);
    node->right = parseUnary(); // groups from the right
    return finish(std::move(node), begin);
}

ExprPtr Parser::parsePostfix() {
    const Span begin = peek().span;
    NestingScope nesting(*this);
    ExprPtr expression = parsePrimary();
    while (canContinueWith(peek())) {
        nesting.deepen();
        switch (peek().kind) {
            case TokenKind::Dot: {
                advance();
                const Token name = expectPropertyName();
                auto node = std::make_unique<MemberExpr>();
                node->object = std::move(expression);
                node->name = name.text;
                node->nameSpan = name.span;
                expression = finish(std::move(node), begin);
                continue;
            }
            case TokenKind::LeftBracket: {
                advance();
                BracketScope brackets(*this);
                auto node = std::make_unique<IndexExpr>();
                node->object = std::move(expression);
                node->key = parseExpression();
                expect(TokenKind::RightBracket, "`]`");
                expression = finish(std::move(node), begin);
                continue;
            }
            case TokenKind::Less:
            case TokenKind::LeftParen: {
                std::vector<TypeExprPtr> typeArguments = tryParseCallTypeArguments();
                if (!check(TokenKind::LeftParen)) return expression; // it was just a comparison
                auto node = std::make_unique<CallExpr>();
                node->callee = std::move(expression);
                node->typeArguments = std::move(typeArguments);
                node->arguments = parseArguments();
                expression = finish(std::move(node), begin);
                continue;
            }
            case TokenKind::Colon: {
                const TokenKind afterName = peek(2).kind;
                const bool isMethodCall = isPropertyName(peek(1)) &&
                                          (afterName == TokenKind::LeftParen || afterName == TokenKind::Less);
                if (!isMethodCall) return expression;
                advance();
                const Token name = advance();
                auto node = std::make_unique<MethodCallExpr>();
                node->object = std::move(expression);
                node->name = name.text;
                node->nameSpan = name.span;
                node->typeArguments = tryParseCallTypeArguments();
                node->arguments = parseArguments();
                expression = finish(std::move(node), begin);
                continue;
            }
            case TokenKind::Bang: {
                advance();
                auto node = std::make_unique<NonNullExpr>();
                node->operand = std::move(expression);
                expression = finish(std::move(node), begin);
                continue;
            }
            default: return expression;
        }
    }
    return expression;
}

std::vector<ExprPtr> Parser::parseArguments() {
    expect(TokenKind::LeftParen, "`(`");
    BracketScope brackets(*this);
    std::vector<ExprPtr> arguments;
    while (!check(TokenKind::RightParen)) {
        arguments.push_back(parseExpression());
        if (!match(TokenKind::Comma)) break;
    }
    expect(TokenKind::RightParen, "`)`");
    return arguments;
}

ExprPtr Parser::parsePrimary() {
    const Token& token = peek();
    switch (token.kind) {
        case TokenKind::Null: {
            advance();
            return finish(std::make_unique<NullExpr>(), previous().span);
        }
        case TokenKind::True:
        case TokenKind::False: {
            auto node = std::make_unique<BooleanExpr>();
            node->value = advance().kind == TokenKind::True;
            return finish(std::move(node), previous().span);
        }
        case TokenKind::Number: {
            auto node = std::make_unique<NumberExpr>();
            node->value = advance().number;
            return finish(std::move(node), previous().span);
        }
        case TokenKind::String: {
            auto node = std::make_unique<StringExpr>();
            node->value = advance().text;
            return finish(std::move(node), previous().span);
        }
        case TokenKind::TemplateHead: return parseTemplate();
        case TokenKind::Identifier: {
            if (peek(1).kind == TokenKind::Arrow) return parseArrowFunction();
            auto node = std::make_unique<NameExpr>();
            node->name = advance().text;
            return finish(std::move(node), previous().span);
        }
        case TokenKind::At: return parseFunctionWithAttributes();
        case TokenKind::Function: return parseFunctionExpression();
        case TokenKind::Less: return parseArrowFunction();
        case TokenKind::LeftBracket: return parseList();
        case TokenKind::LeftBrace: return parseTable();
        case TokenKind::LeftParen: {
            if (isArrowFunctionAhead()) return parseArrowFunction();
            const Span begin = advance().span;
            BracketScope brackets(*this);
            ExprPtr inner = parseExpression();
            expect(TokenKind::RightParen, "`)`");
            inner->span = begin.to(previous().span);
            return inner;
        }
        case TokenKind::Ellipsis:
            fail(token, "`...` only works in types", "copy the entries with `팡팡`");
        case TokenKind::Class:
            fail(token, "A `게익체` is not a value", "declare it on its own: `게익체 name { ... }`");
        default: fail(token, "Expected an expression");
    }
}

ExprPtr Parser::parseTemplate() {
    const Span begin = peek().span;
    auto node = std::make_unique<TemplateExpr>();
    node->texts.push_back(advance().text);
    BracketScope brackets(*this);
    while (true) {
        node->values.push_back(parseExpression());
        if (!check(TokenKind::TemplateMiddle) && !check(TokenKind::TemplateTail)) fail(peek(), "Unclosed `${`");
        const Token text = advance();
        node->texts.push_back(text.text);
        if (text.kind == TokenKind::TemplateTail) break;
    }
    return finish(std::move(node), begin);
}

ExprPtr Parser::parseList() {
    const Span begin = advance().span;
    BracketScope brackets(*this);
    auto node = std::make_unique<TableExpr>();
    while (!check(TokenKind::RightBracket)) {
        TableExpr::Item item{TableExpr::ItemKind::Positional};
        item.keySpan = peek().span;
        item.value = parseExpression();
        node->items.push_back(std::move(item));
        if (!match(TokenKind::Comma)) break;
    }
    expect(TokenKind::RightBracket, "`]`");
    return finish(std::move(node), begin);
}

ExprPtr Parser::parseTable() {
    const Span begin = advance().span;
    BracketScope brackets(*this);
    auto node = std::make_unique<TableExpr>();
    while (!check(TokenKind::RightBrace)) {
        node->items.push_back(parseTableItem());
        if (!match(TokenKind::Comma)) break;
    }
    expect(TokenKind::RightBrace, "`,` or `}`");
    return finish(std::move(node), begin);
}

TableExpr::Item Parser::parseTableItem() {
    if (check(TokenKind::Ellipsis)) parsePrimary(); // reports it
    if (check(TokenKind::LeftBracket)) {
        TableExpr::Item item{TableExpr::ItemKind::Computed};
        const Span begin = advance().span;
        item.key = parseExpression();
        expect(TokenKind::RightBracket, "`]`");
        item.keySpan = begin.to(previous().span);
        expect(TokenKind::Colon, "`:`");
        item.value = parseExpression();
        return item;
    }

    TableExpr::Item item{TableExpr::ItemKind::Named};
    const bool isShorthandAllowed = check(TokenKind::Identifier);
    const Token name = check(TokenKind::String) ? advance() : expectPropertyName();
    item.name = name.text;
    item.keySpan = name.span;
    if (match(TokenKind::Colon)) {
        item.value = parseExpression();
    } else if (isShorthandAllowed) {
        auto value = std::make_unique<NameExpr>(); // { name } means { name: name }
        value->name = name.text;
        value->span = name.span;
        item.value = std::move(value);
    } else {
        fail(peek(), "Expected `:`");
    }
    return item;
}

ExprPtr Parser::parseFunctionExpression() {
    const Span begin = advance().span;
    if (check(TokenKind::Identifier)) {
        fail(peek(), "A `게이함수` expression cannot have a name", "write `쪼이고 name = 게이함수(...) { ... }`");
    }
    auto node = std::make_unique<FunctionExpr>();
    node->function = std::make_unique<FunctionNode>();
    FunctionNode& function = *node->function;
    function.typeParameters = parseTypeParameters();
    function.parameters = parseParameters();
    function.returnAnnotation = parseReturnAnnotation();
    function.body = parseBlock();
    function.span = begin.to(previous().span);
    return finish(std::move(node), begin);
}

// Returns the position after the `)` that matches this `(`.
bool Parser::isArrowFunctionAhead() {
    size_t ahead = 0;
    int depth = 0;
    do {
        switch (peek(ahead).kind) {
            case TokenKind::LeftParen:
            case TokenKind::LeftBracket:
            case TokenKind::LeftBrace: depth++; break;
            case TokenKind::RightParen:
            case TokenKind::RightBracket:
            case TokenKind::RightBrace: depth--; break;
            case TokenKind::EndOfFile: return false;
            default: break;
        }
        ahead++;
    } while (depth > 0);

    if (peek(ahead).kind == TokenKind::Arrow) return true;
    if (peek(ahead).kind != TokenKind::Colon) return false;

    // Tells `(x): type => expression` from `(x):method()`.
    return speculate(Speculation::PeekOnly, [&] {
        position_ += ahead + 1;
        parseReturnType();
        expect(TokenKind::Arrow, "`=>`");
    });
}

ExprPtr Parser::parseArrowFunction() {
    const Span begin = peek().span;
    auto node = std::make_unique<FunctionExpr>();
    node->function = std::make_unique<FunctionNode>();
    FunctionNode& function = *node->function;

    if (check(TokenKind::Identifier)) {
        const Token name = advance();
        function.parameters.push_back({name.text, name.span});
    } else {
        function.typeParameters = parseTypeParameters();
        function.parameters = parseParameters();
        function.returnAnnotation = parseReturnAnnotation();
    }
    expect(TokenKind::Arrow, "`=>`");

    if (check(TokenKind::LeftBrace)) {
        function.body = parseBlock();
    } else {
        function.expressionBody = parseExpression();
        function.body.span = function.expressionBody->span;
    }
    function.span = begin.to(previous().span);
    return finish(std::move(node), begin);
}

std::vector<TypeParameterNode> Parser::parseTypeParameters() {
    std::vector<TypeParameterNode> parameters;
    if (!match(TokenKind::Less)) return parameters;
    BracketScope brackets(*this);
    do {
        const Token name = expect(TokenKind::Identifier, "a type parameter name");
        TypeParameterNode parameter{name.text, name.span};
        if (match(TokenKind::Colon)) parameter.bound = parseType();
        if (match(TokenKind::Equal)) parameter.fallback = parseType();
        const bool isRequired = !parameter.fallback && !parameters.empty() && parameters.back().fallback;
        if (isRequired) report_.error(name.span, "Type parameters without a default must come first");
        parameters.push_back(std::move(parameter));
    } while (match(TokenKind::Comma));
    expectTypeArgumentsEnd();
    return parameters;
}

// Arguments are matched by position, so an optional parameter before a required one could never be left out.
void Parser::checkParameterOrder(Span span, bool isPreviousOptional, bool isOptional) {
    if (isPreviousOptional && !isOptional) report_.error(span, "Required parameters must come before optional ones");
}

std::vector<FunctionNode::Parameter> Parser::parseParameters() {
    expect(TokenKind::LeftParen, "`(`");
    BracketScope brackets(*this);
    std::vector<FunctionNode::Parameter> parameters;
    while (!check(TokenKind::RightParen)) {
        if (check(TokenKind::Ellipsis)) fail(peek(), "`...` only works in types", "take a table as the parameter");
        const Token name = expect(TokenKind::Identifier, "a parameter name");
        FunctionNode::Parameter parameter{name.text, name.span};
        parameter.isOptional = match(TokenKind::Question);
        checkParameterOrder(name.span, !parameters.empty() && parameters.back().isOptional, parameter.isOptional);
        parameter.annotation = parseOptionalAnnotation();
        if (check(TokenKind::Equal)) {
            fail(peek(), "A parameter cannot have a default value",
                 "write `" + name.text + "?`, and use `" + name.text + " ?? default` inside");
        }
        parameters.push_back(std::move(parameter));
        if (!match(TokenKind::Comma)) break;
    }
    expect(TokenKind::RightParen, "`)`");
    return parameters;
}

}
