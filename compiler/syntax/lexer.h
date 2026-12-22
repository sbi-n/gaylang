#pragma once

#include "compiler/syntax/token.h"
#include "source/diagnostic.h"

#include <optional>
#include <vector>

namespace gay {

class Lexer {
public:
    explicit Lexer(Reporter report) : report_(report), text_(report.source().text()) {}

    // The last token is always EndOfFile.
    std::vector<Token> tokenize();

private:
    Token next();
    Token make(TokenKind kind);

    // true if a newline was skipped
    bool skipBlanks();

    Token lexWord();
    Token lexNumber();
    Token lexIntegerIn(int base);
    Token lexString(char quote);
    Token lexTemplate(bool isHead);
    Token lexPunctuation();
    void lexEscape(std::string& out);
    std::optional<uint32_t> findElseTail() const;

    bool isAtEnd() const { return position_ >= text_.size(); }
    char peek(size_t ahead = 0) const { return position_ + ahead < text_.size() ? text_[position_ + ahead] : '\0'; }
    bool match(std::string_view expected);

    Reporter report_;
    std::string_view text_;
    uint32_t position_ = 0;
    uint32_t start_ = 0;

    // For every open template, the number of `{` inside `${` that are not closed yet
    std::vector<int> templateBraces_;
};

}
