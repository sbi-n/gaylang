#include "compiler/syntax/parser.h"

#include <algorithm>
#include <iterator>

namespace gay {

namespace {

constexpr std::string_view KnownName = "게이티브";

struct Option {
    std::string_view name;
    bool NativeAttribute::* value;
};
constexpr Option NativeOptions[] = {{"사용", &NativeAttribute::isUsed}, {"안쪽", &NativeAttribute::appliesInside}};

}

// @게이티브 { option: value }, or #게이티브 { option: value } for a file
void Parser::parseAttribute(std::optional<NativeAttribute>& native) {
    const Token sign = advance();
    if (!check(TokenKind::Identifier)) fail(peek(), "Expected the name of an attribute");
    const Token name = advance();
    const Span span = sign.span.to(name.span);
    const bool isKnown = name.text == KnownName;
    if (!isKnown) {
        report_.error(span, "There is no attribute `" + sign.text + name.text + "`");
        if (sign.kind == TokenKind::Hash) throw SyntaxError{}; // most likely it was meant to be a comment
    }
    const std::string known = "`" + sign.text + std::string(KnownName) + "`";
    if (isKnown && native) report_.error(span, known + " is given twice");
    const NativeAttribute given = parseNativeOptions(known);
    if (isKnown) native = given;
}

std::optional<NativeAttribute> Parser::parseAttributes() {
    std::optional<NativeAttribute> native;
    while (check(TokenKind::At)) parseAttribute(native);
    return native;
}

NativeAttribute Parser::parseNativeOptions(const std::string& attribute) {
    NativeAttribute result;
    if (!check(TokenKind::LeftBrace) || peek().startsLine) return result;
    const ExprPtr options = parseTable();
    for (const TableExpr::Item& item : tryAs<TableExpr>(options.get())->items) {
        const auto* option = std::ranges::find(NativeOptions, item.name, &Option::name);
        if (item.kind != TableExpr::ItemKind::Named || option == std::end(NativeOptions)) {
            const std::string name(report_.source().text().substr(item.keySpan.begin, item.keySpan.end - item.keySpan.begin));
            report_.error(item.keySpan, attribute + " has no option `" + name + "`", "available: `사용`, `안쪽`");
        } else if (const auto* value = tryAs<BooleanExpr>(item.value.get())) {
            result.*option->value = value->value;
        } else {
            report_.error(item.value->span, "`" + item.name + "` needs `찐` or `구라`");
        }
    }
    return result;
}

// Attributes stand before a declaration, or before a variable whose value is a function.
StmtPtr Parser::parseStatementWithAttributes() {
    const Span begin = peek().span;
    const auto native = parseAttributes();
    switch (peek(check(TokenKind::Export) ? 1 : 0).kind) {
        case TokenKind::Function:
        case TokenKind::Class:
        case TokenKind::Const:
        case TokenKind::Let: break;
        default: fail(peek(), "An attribute must stand before a function or a `게익체`");
    }
    StmtPtr statement = parseStatement();
    if (auto* function = tryAs<FunctionStmt>(statement.get())) {
        function->function->native = native;
    } else if (auto* variable = tryAs<VariableStmt>(statement.get())) {
        applyAttributes(native, variable->initializer.get(), variable->span);
    } else if (auto* declaration = tryAs<ClassStmt>(statement.get())) {
        for (ClassStmt::Method& method : declaration->methods) applyAttributes(native, *method.function);
        if (declaration->implicitConstructor) applyAttributes(native, *declaration->implicitConstructor);
    }
    statement->span = begin.to(statement->span);
    return statement;
}

// @게이티브 (x) => x + 1
ExprPtr Parser::parseFunctionWithAttributes() {
    const Span begin = peek().span;
    const auto native = parseAttributes();
    ExprPtr function = parsePrimary();
    applyAttributes(native, function.get(), function->span);
    return finish(std::move(function), begin);
}

// The attribute that is closest to a function counts.
void Parser::applyAttributes(const std::optional<NativeAttribute>& native, FunctionNode& function) {
    if (!function.native) function.native = native;
}

void Parser::applyAttributes(const std::optional<NativeAttribute>& native, Expr* value, Span span) {
    if (auto* function = value ? tryAs<FunctionExpr>(value) : nullptr) {
        applyAttributes(native, *function->function);
    } else {
        report_.error(value ? value->span : span, "An attribute needs a function, not another value");
    }
}

}
