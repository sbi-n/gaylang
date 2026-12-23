#include "compiler/syntax/parser.h"

#include <utility>

namespace gay {

std::unique_ptr<Module> Parser::newModule() const {
    auto module = std::make_unique<Module>();
    module->source = &report_.source();
    module->main.name = "<top level>";
    module->main.span = {0, static_cast<uint32_t>(report_.source().text().size())};
    module->main.body.span = module->main.span;
    return module;
}

std::unique_ptr<Module> Parser::parseModule() {
    std::unique_ptr<Module> module = newModule();
    std::vector<StmtPtr>& statements = module->main.body.statements;
    while (check(TokenKind::Hash)) {
        const size_t begin = position_;
        try {
            parseAttribute(module->main.native);
            expectStatementEnd();
        } catch (const SyntaxError&) {
            skipToNextStatement(begin);
        }
    }
    statements = parseStatements(TokenKind::EndOfFile);
    if (mode_ == ParseMode::Repl && !statements.empty()) {
        if (const auto* last = tryAs<ExpressionStmt>(statements.back().get())) module->echo = last->expression.get();
    }
    return module;
}

std::unique_ptr<Module> Parser::parseTypeAs(std::string name) {
    std::unique_ptr<Module> module = newModule();
    auto statement = std::make_unique<TypeAliasStmt>();
    statement->name = std::move(name);
    try {
        statement->definition = parseType();
        if (!check(TokenKind::EndOfFile)) fail(peek(), "Expected the end of the type");
        module->main.body.statements.push_back(finish(std::move(statement), module->main.span));
    } catch (const SyntaxError&) {} // which is reported
    return module;
}

// ─── Tokens ────────────────────────────────────────────────

const Token& Parser::peek(size_t ahead) const {
    return tokens_[std::min(position_ + ahead, tokens_.size() - 1)];
}

bool Parser::match(TokenKind kind) {
    if (!check(kind)) return false;
    advance();
    return true;
}

Token Parser::advance() {
    const Token token = peek();
    if (position_ + 1 < tokens_.size()) position_++;
    return token;
}

Token Parser::expect(TokenKind kind, std::string_view what) {
    if (!check(kind)) fail(peek(), "Expected " + std::string(what));
    return advance();
}

// After a dot or as a table key, a keyword can be a name.
bool Parser::isPropertyName(const Token& token) const {
    return token.kind == TokenKind::Identifier || (token.kind >= TokenKind::Let && token.kind <= TokenKind::In);
}

Token Parser::expectPropertyName() {
    if (!isPropertyName(peek())) fail(peek(), "Expected a name");
    return advance();
}

void Parser::fail(const Token& at, std::string message, std::string hint) {
    if (at.kind != TokenKind::Error) report_.error(at.span, std::move(message), std::move(hint));
    throw SyntaxError{};
}

void Parser::NestingScope::deepen() {
    constexpr int MaxNesting = 400;
    if (parser_.nesting_ >= MaxNesting) parser_.fail(parser_.peek(), "Nested too deeply", "split it into variables or functions");
    parser_.nesting_++;
    depth_++;
}

bool Parser::speculate(Speculation mode, const std::function<void()>& attempt) {
    const size_t position = position_;
    const int openBrackets = openBrackets_;
    const size_t mark = report_.diagnostics().mark();
    const size_t splitCount = splitTokens_.size();

    bool succeeded = true;
    try {
        attempt();
    } catch (const SyntaxError&) {
        succeeded = false;
    }
    if (succeeded && mode == Speculation::KeepOnSuccess) return true;

    position_ = position;
    openBrackets_ = openBrackets;
    report_.diagnostics().rollback(mark);
    for (; splitTokens_.size() > splitCount; splitTokens_.pop_back()) {
        tokens_[splitTokens_.back().first] = splitTokens_.back().second;
    }
    return succeeded;
}

}
