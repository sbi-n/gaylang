#include "compiler/syntax/parser.h"

namespace gay {

namespace {

constexpr std::string_view KeyOfWord = "키오브";
constexpr std::string_view InferWord = "인퍼";
constexpr std::string_view TypeOfWord = "타입오브";

}

TypeExprPtr Parser::parseOptionalAnnotation() {
    return match(TokenKind::Colon) ? parseType() : nullptr;
}

TypeExprPtr Parser::parseReturnAnnotation() {
    return match(TokenKind::Colon) ? parseReturnType() : nullptr;
}

// `x in T` as a return type says that the function finds out whether x is a T. With a `?` after it, it is a condition.
TypeExprPtr Parser::parseReturnType() {
    if (check(TokenKind::Identifier) && peek(1).kind == TokenKind::In) {
        const Token name = peek();
        auto node = std::make_unique<PredicateTypeExpr>();
        node->name = name.text;
        node->nameSpan = name.span;
        const bool isPredicate = speculate(Speculation::KeepOnSuccess, [&] {
            advance();
            advance();
            node->type = parseUnionType();
            if (check(TokenKind::Question)) throw SyntaxError{};
        });
        if (isPredicate) return finish(std::move(node), name.span);
    }
    return parseType();
}

// T in U ? X : Y
TypeExprPtr Parser::parseType() {
    const Span begin = peek().span;
    NestingScope nesting(*this);
    TypeExprPtr subject = parseUnionType();
    if (!match(TokenKind::In)) return subject;

    auto node = std::make_unique<ConditionalTypeExpr>();
    node->subject = std::move(subject);
    node->pattern = parseUnionType();
    if (!match(TokenKind::Question)) {
        fail(peek(), "Expected `?`", "a condition is written `T in U ? X : Y`; only the return type of a function can be `x in T`");
    }
    node->whenTrue = parseType();
    expect(TokenKind::Colon, "`:`");
    node->whenFalse = parseType();
    return finish(std::move(node), begin);
}

TypeExprPtr Parser::parseUnionType() {
    const Span begin = peek().span;
    match(TokenKind::Pipe); // a leading `|`, for types over several lines
    TypeExprPtr first = parseIntersectionType();
    if (!check(TokenKind::Pipe)) return first;

    auto node = std::make_unique<UnionTypeExpr>();
    node->members.push_back(std::move(first));
    while (match(TokenKind::Pipe)) node->members.push_back(parseIntersectionType());
    return finish(std::move(node), begin);
}

TypeExprPtr Parser::parseIntersectionType() {
    const Span begin = peek().span;
    TypeExprPtr first = parsePrefixType();
    if (!check(TokenKind::Amp)) return first;

    auto node = std::make_unique<IntersectionTypeExpr>();
    node->members.push_back(std::move(first));
    while (match(TokenKind::Amp)) node->members.push_back(parsePrefixType());
    return finish(std::move(node), begin);
}

TypeExprPtr Parser::parsePrefixType() {
    const Span begin = peek().span;
    NestingScope nesting(*this);
    if (match(TokenKind::Readonly)) {
        auto node = std::make_unique<ReadonlyTypeExpr>();
        node->type = parsePrefixType();
        return finish(std::move(node), begin);
    }
    if (checkWord(KeyOfWord)) {
        advance();
        auto node = std::make_unique<KeyOfTypeExpr>();
        node->object = parsePrefixType();
        return finish(std::move(node), begin);
    }
    return parsePostfixType();
}

// T[] and T[K]
TypeExprPtr Parser::parsePostfixType() {
    const Span begin = peek().span;
    NestingScope nesting(*this);
    TypeExprPtr type = parsePrimaryType();
    // In a table type, a `[` on a new line begins the next entry.
    while (check(TokenKind::LeftBracket) && !peek().startsLine) {
        nesting.deepen();
        advance();
        BracketScope brackets(*this);
        if (match(TokenKind::RightBracket)) {
            auto list = std::make_unique<ListTypeExpr>();
            list->element = std::move(type);
            type = finish(std::move(list), begin);
            continue;
        }
        auto access = std::make_unique<AccessTypeExpr>();
        access->object = std::move(type);
        access->key = parseType();
        expect(TokenKind::RightBracket, "`]`");
        type = finish(std::move(access), begin);
    }
    return type;
}

TypeExprPtr Parser::parsePrimaryType() {
    const Span begin = peek().span;
    switch (peek().kind) {
        case TokenKind::Null: advance(); return finish(std::make_unique<NullTypeExpr>(), begin);
        case TokenKind::Function:
        case TokenKind::Class: { // not a type; the Resolver explains what to write instead
            auto node = std::make_unique<NameTypeExpr>();
            node->name = advance().text;
            return finish(std::move(node), begin);
        }
        case TokenKind::True:
        case TokenKind::False:
        case TokenKind::Number:
        case TokenKind::String: {
            auto node = std::make_unique<LiteralTypeExpr>();
            node->value = parsePrimary();
            return finish(std::move(node), begin);
        }
        case TokenKind::Minus: {
            advance();
            const Token number = expect(TokenKind::Number, "a number");
            auto value = std::make_unique<NumberExpr>();
            value->value = -number.number;
            auto node = std::make_unique<LiteralTypeExpr>();
            node->value = finish(std::move(value), begin);
            return finish(std::move(node), begin);
        }
        case TokenKind::Identifier: {
            if (checkWord(InferWord)) return parseInferType();
            if (checkWord(TypeOfWord)) return parseTypeOf();
            auto node = std::make_unique<NameTypeExpr>();
            node->name = advance().text;
            if (check(TokenKind::Less)) node->arguments = parseTypeArguments();
            return finish(std::move(node), begin);
        }
        case TokenKind::TemplateHead: return parseTemplateType();
        case TokenKind::LeftBracket: return parseTupleType();
        case TokenKind::LeftBrace: return parseTableType();
        case TokenKind::Less:
        case TokenKind::LeftParen: return parseGroupOrArrowType();
        default: fail(peek(), "Expected a type");
    }
}

// 인퍼 T
TypeExprPtr Parser::parseInferType() {
    const Span begin = advance().span;
    const Token name = expect(TokenKind::Identifier, "a name after `인퍼`");
    auto node = std::make_unique<InferTypeExpr>();
    node->parameter = {name.text, name.span};
    if (match(TokenKind::Colon)) node->parameter.bound = parseUnionType();
    return finish(std::move(node), begin);
}

// 타입오브 name.field
TypeExprPtr Parser::parseTypeOf() {
    const Span begin = advance().span;
    const Token name = expect(TokenKind::Identifier, "the name of a value after `타입오브`");
    auto root = std::make_unique<NameExpr>();
    root->name = name.text;
    ExprPtr value = finish(std::move(root), name.span);
    while (match(TokenKind::Dot)) {
        const Token field = expectPropertyName();
        auto member = std::make_unique<MemberExpr>();
        member->object = std::move(value);
        member->name = field.text;
        member->nameSpan = field.span;
        value = finish(std::move(member), name.span);
    }
    auto node = std::make_unique<TypeOfTypeExpr>();
    node->value = std::move(value);
    return finish(std::move(node), begin);
}

TypeExprPtr Parser::parseTemplateType() {
    const Span begin = peek().span;
    auto node = std::make_unique<TemplateTypeExpr>();
    node->texts.push_back(advance().text);
    BracketScope brackets(*this);
    while (true) {
        node->types.push_back(parseType());
        if (!check(TokenKind::TemplateMiddle) && !check(TokenKind::TemplateTail)) fail(peek(), "Unclosed `${`");
        const Token text = advance();
        node->texts.push_back(text.text);
        if (text.kind == TokenKind::TemplateTail) break;
    }
    return finish(std::move(node), begin);
}

// Whether a name for the next part follows, like in `[이름: A]` and `(이름?: A) => B`
bool Parser::isLabelAhead() const {
    const bool isOptional = peek(1).kind == TokenKind::Question && peek(2).kind == TokenKind::Colon;
    return isPropertyName(peek()) && (peek(1).kind == TokenKind::Colon || isOptional);
}

// [A, B?, name: C, ...D[]]
TypeExprPtr Parser::parseTupleType() {
    const Span begin = advance().span;
    BracketScope brackets(*this);
    auto node = std::make_unique<TupleTypeExpr>();
    while (!check(TokenKind::RightBracket)) {
        TupleTypeExpr::Element element;
        element.isSpread = match(TokenKind::Ellipsis);
        if (isLabelAhead()) {
            advance(); // the name is only for the reader
            element.isOptional = match(TokenKind::Question);
            advance();
        }
        element.type = parseType();
        element.isOptional |= match(TokenKind::Question);
        node->elements.push_back(std::move(element));
        if (!match(TokenKind::Comma)) break;
    }
    expect(TokenKind::RightBracket, "`,` or `]`");
    return finish(std::move(node), begin);
}

TypeExprPtr Parser::parseTableType() {
    const Span begin = advance().span;
    BracketScope brackets(*this);
    if (isMappedTypeAhead()) return parseMappedType(begin);

    auto node = std::make_unique<TableTypeExpr>();
    while (!check(TokenKind::RightBrace)) {
        if (isMappedTypeAhead()) fail(peek(), "`[K in ...]` must be alone in its `{ }`", "combine two types with `&`");
        const Token& next = peek(1);
        const bool isReadonly = check(TokenKind::Readonly) && next.kind != TokenKind::Colon && next.kind != TokenKind::Question;
        const Span entryBegin = peek().span;
        if (isReadonly) advance();
        if (match(TokenKind::LeftBracket)) {
            TableTypeExpr::Indexer indexer;
            indexer.isReadonly = isReadonly;
            indexer.key = parseType();
            expect(TokenKind::RightBracket, "`]`");
            expect(TokenKind::Colon, "`:`");
            indexer.value = parseType();
            indexer.span = entryBegin.to(previous().span);
            node->indexers.push_back(std::move(indexer));
        } else {
            const Token name = check(TokenKind::String) ? advance() : expectPropertyName();
            TableTypeExpr::Field field{name.text, name.span, isReadonly};
            field.isOptional = match(TokenKind::Question);
            expect(TokenKind::Colon, "`:`");
            field.type = parseType();
            node->fields.push_back(std::move(field));
        }
        const bool isSeparated = match(TokenKind::Comma) || match(TokenKind::Semicolon) || peek().startsLine;
        if (!isSeparated) break;
    }
    expect(TokenKind::RightBrace, "`,` or `}`");
    return finish(std::move(node), begin);
}

bool Parser::isMappedTypeAhead() const {
    size_t ahead = 0;
    if (peek(ahead).kind == TokenKind::Minus) ahead++;
    if (peek(ahead).kind == TokenKind::Readonly) ahead++;
    return peek(ahead).kind == TokenKind::LeftBracket && peek(ahead + 1).kind == TokenKind::Identifier &&
           peek(ahead + 2).kind == TokenKind::In;
}

// { 리드온리 [K in Keys => Name]?: Value }
TypeExprPtr Parser::parseMappedType(Span begin) {
    using Change = MappedTypeExpr::Change;
    auto node = std::make_unique<MappedTypeExpr>();
    if (match(TokenKind::Minus)) {
        expect(TokenKind::Readonly, "`리드온리`");
        node->readonly = Change::Remove;
    } else if (match(TokenKind::Readonly)) {
        node->readonly = Change::Add;
    }

    advance(); // [
    {
        BracketScope brackets(*this);
        const Token name = advance();
        advance(); // in
        node->key = {name.text, name.span};
        {
            MappedKeysScope keys(*this);
            node->key.bound = parseType();
        }
        if (match(TokenKind::Arrow)) node->name = parseType();
        expect(TokenKind::RightBracket, "`]`");
    }
    if (match(TokenKind::Minus)) {
        expect(TokenKind::Question, "`?`");
        node->optional = Change::Remove;
    } else if (match(TokenKind::Question)) {
        node->optional = Change::Add;
    }
    expect(TokenKind::Colon, "`:`");
    node->value = parseType();
    if (!match(TokenKind::Comma)) match(TokenKind::Semicolon);
    if (!check(TokenKind::RightBrace)) fail(peek(), "`[K in ...]` must be alone in its `{ }`", "combine two types with `&`");
    advance();
    return finish(std::move(node), begin);
}

// Reads both a grouped type like `(A | B)` and a function type like `<T>(T, ...A) => B`.
TypeExprPtr Parser::parseGroupOrArrowType() {
    const Span begin = peek().span;
    auto node = std::make_unique<ArrowTypeExpr>();
    node->typeParameters = parseTypeParameters();
    expect(TokenKind::LeftParen, "`(`");
    bool isGroup = node->typeParameters.empty();
    {
        BracketScope brackets(*this);
        while (!check(TokenKind::RightParen)) {
            const Span parameterBegin = peek().span;
            ArrowTypeExpr::Parameter parameter;
            parameter.isRest = match(TokenKind::Ellipsis);
            if (isLabelAhead()) {
                parameter.name = advance().text;
                parameter.isOptional = match(TokenKind::Question);
                advance();
            }
            isGroup &= !parameter.isRest && parameter.name.empty();
            parameter.type = parseType();
            const bool isAfterOptional = !node->parameters.empty() && node->parameters.back().isOptional;
            checkParameterOrder(parameterBegin, isAfterOptional, parameter.isOptional || parameter.isRest);
            node->parameters.push_back(std::move(parameter));
            if (!match(TokenKind::Comma)) break;
            if (node->parameters.back().isRest) fail(previous(), "`...` must be the last parameter");
        }
        expect(TokenKind::RightParen, "`)`");
    }

    const bool canBeFunction = openBrackets_ != mappedKeysDepth_;
    isGroup &= node->parameters.size() == 1 && !(check(TokenKind::Arrow) && canBeFunction);
    if (isGroup) return std::move(node->parameters.front().type);

    expect(TokenKind::Arrow, "`=>`");
    node->result = parseReturnType();
    return finish(std::move(node), begin);
}

std::vector<TypeExprPtr> Parser::parseTypeArguments() {
    expect(TokenKind::Less, "`<`");
    BracketScope brackets(*this);
    std::vector<TypeExprPtr> arguments;
    do {
        arguments.push_back(parseType());
    } while (match(TokenKind::Comma));
    expectTypeArgumentsEnd();
    return arguments;
}

// Whether this is `f<T>(x)` or `f < T` is only clear at the end.
std::vector<TypeExprPtr> Parser::tryParseCallTypeArguments() {
    std::vector<TypeExprPtr> arguments;
    if (!check(TokenKind::Less)) return arguments;
    const bool isCall = speculate(Speculation::KeepOnSuccess, [&] {
        arguments = parseTypeArguments();
        if (!check(TokenKind::LeftParen)) throw SyntaxError{};
    });
    if (!isCall) arguments.clear();
    return arguments;
}

void Parser::expectTypeArgumentsEnd() {
    // In `유형 상자<T>= ...` the `>=` is one token, so it is split.
    if (check(TokenKind::GreaterEqual)) {
        Token& token = tokens_[position_];
        splitTokens_.emplace_back(position_, token);
        token.kind = TokenKind::Equal;
        token.text = "=";
        token.span.begin++;
        return;
    }
    expect(TokenKind::Greater, "`>`");
}

}
