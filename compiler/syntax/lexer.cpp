#include "compiler/syntax/lexer.h"

#include "support/numeric.h"
#include "support/utf8.h"

#include <array>
#include <charconv>
#include <unordered_map>

namespace gay {

namespace {

const std::unordered_map<std::string_view, TokenKind> Keywords = {
    {"조이고", TokenKind::Let},       {"쪼이고", TokenKind::Const},      {"유형", TokenKind::TypeAlias},
    {"만약", TokenKind::If},          {"또는", TokenKind::ElseIf},       {"그외", TokenKind::Else},
    {"팡팡", TokenKind::For},         {"앙앙", TokenKind::While},        {"중단", TokenKind::Break},
    {"계속", TokenKind::Continue},    {"반환", TokenKind::Return},       {"찐", TokenKind::True},
    {"구라", TokenKind::False},       {"보추", TokenKind::Null},         {"시도", TokenKind::Try},
    {"처리", TokenKind::Catch},       {"결국", TokenKind::Finally},      {"게이함수", TokenKind::Function},
    {"가져오기", TokenKind::Import},  {"내보내기", TokenKind::Export},   {"리드온리", TokenKind::Readonly},
    {"게익체", TokenKind::Class},     {"in", TokenKind::In},
};

struct Punctuation {
    std::string_view text;
    TokenKind kind;
};

// The longest come first.
constexpr auto Punctuations = std::to_array<Punctuation>({
    {"**=", TokenKind::StarStarEqual}, {"~/=", TokenKind::TildeSlashEqual},
    {"...", TokenKind::Ellipsis},
    {"**", TokenKind::StarStar},       {"~/", TokenKind::TildeSlash},
    {"=>", TokenKind::Arrow},          {"==", TokenKind::EqualEqual},
    {"!=", TokenKind::BangEqual},      {"<=", TokenKind::LessEqual},
    {">=", TokenKind::GreaterEqual},   {"&&", TokenKind::AmpAmp},
    {"||", TokenKind::PipePipe},       {"??", TokenKind::QuestionQuestion},
    {"+=", TokenKind::PlusEqual},      {"-=", TokenKind::MinusEqual},
    {"*=", TokenKind::StarEqual},      {"/=", TokenKind::SlashEqual},
    {"%=", TokenKind::PercentEqual},
    {"(", TokenKind::LeftParen},       {")", TokenKind::RightParen},
    {"[", TokenKind::LeftBracket},     {"]", TokenKind::RightBracket},
    {"{", TokenKind::LeftBrace},       {"}", TokenKind::RightBrace},
    {",", TokenKind::Comma},           {".", TokenKind::Dot},
    {":", TokenKind::Colon},           {";", TokenKind::Semicolon},
    {"?", TokenKind::Question},        {"+", TokenKind::Plus},
    {"-", TokenKind::Minus},           {"*", TokenKind::Star},
    {"/", TokenKind::Slash},           {"%", TokenKind::Percent},
    {"=", TokenKind::Equal},           {"<", TokenKind::Less},
    {">", TokenKind::Greater},         {"!", TokenKind::Bang},
    {"&", TokenKind::Amp},             {"|", TokenKind::Pipe},
    {"@", TokenKind::At},              {"#", TokenKind::Hash},
});

bool isDigit(char c) {
    return c >= '0' && c <= '9';
}

bool isHexDigit(char c) {
    return isDigit(c) || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
}

}

std::vector<Token> Lexer::tokenize() {
    std::vector<Token> tokens;
    do {
        const bool startsLine = skipBlanks() || tokens.empty();
        tokens.push_back(next());
        tokens.back().startsLine = startsLine;
    } while (tokens.back().kind != TokenKind::EndOfFile);
    return tokens;
}

Token Lexer::next() {
    start_ = position_;
    if (isAtEnd()) return make(TokenKind::EndOfFile);

    const char c = peek();
    if (isDigit(c)) return lexNumber();
    if (c == '"' || c == '\'') return lexString(c);
    if (c == '`') return lexTemplate(true);
    if (utf8::isIdentifierStart(utf8::decode(text_, position_).codepoint)) return lexWord();

    if (!templateBraces_.empty()) {
        if (c == '}' && templateBraces_.back() == 0) return lexTemplate(false);
        if (c == '{') templateBraces_.back()++;
        if (c == '}') templateBraces_.back()--;
    }
    return lexPunctuation();
}

Token Lexer::make(TokenKind kind) {
    Token token;
    token.kind = kind;
    token.span = {start_, position_};
    token.text = std::string(text_.substr(start_, position_ - start_));
    return token;
}

bool Lexer::skipBlanks() {
    bool sawNewline = false;
    while (!isAtEnd()) {
        const char c = peek();
        if (c == '\n') {
            sawNewline = true;
            position_++;
        } else if (c == ' ' || c == '\t' || c == '\r') {
            position_++;
        } else if (match("\xEF\xBB\xBF")) {
            // A BOM at the start of the file
        } else if (match("//")) {
            while (!isAtEnd() && peek() != '\n') position_++;
        } else if (c == '/' && peek(1) == '*') {
            start_ = position_;
            const size_t close = text_.find("*/", position_ + 2);
            if (close == std::string_view::npos) {
                report_.error({start_, start_ + 2}, "Unclosed comment", "close it with `*/`");
                position_ = static_cast<uint32_t>(text_.size());
                break;
            }
            sawNewline |= text_.substr(position_, close - position_).contains('\n');
            position_ = static_cast<uint32_t>(close) + 2;
        } else {
            break;
        }
    }
    return sawNewline;
}

bool Lexer::match(std::string_view expected) {
    if (!text_.substr(position_).starts_with(expected)) return false;
    position_ += static_cast<uint32_t>(expected.size());
    return true;
}

Token Lexer::lexWord() {
    while (!isAtEnd()) {
        const utf8::Decoded decoded = utf8::decode(text_, position_);
        if (!utf8::isIdentifierPart(decoded.codepoint)) break;
        position_ += decoded.length;
    }

    Token word = make(TokenKind::Identifier);
    if (word.text == "그") {
        if (const auto end = findElseTail()) {
            position_ = *end;
            return make(TokenKind::Else);
        }
    }
    if (const auto keyword = Keywords.find(word.text); keyword != Keywords.end()) word.kind = keyword->second;
    return word;
}

// `그 외` is the only keyword with a space inside, so the next word has to be read too.
std::optional<uint32_t> Lexer::findElseTail() const {
    constexpr std::string_view Tail = "외";
    uint32_t begin = position_;
    while (begin < text_.size() && (text_[begin] == ' ' || text_[begin] == '\t')) begin++;
    if (!text_.substr(begin).starts_with(Tail)) return std::nullopt;

    const auto end = static_cast<uint32_t>(begin + Tail.size());
    const bool continues = end < text_.size() && utf8::isIdentifierPart(utf8::decode(text_, end).codepoint);
    if (continues) return std::nullopt;
    return end;
}

Token Lexer::lexNumber() {
    if (peek() == '0') {
        switch (peek(1)) {
            case 'x':
            case 'X': return lexIntegerIn(16);
            case 'o':
            case 'O': return lexIntegerIn(8);
            case 'b':
            case 'B': return lexIntegerIn(2);
            default: break;
        }
    }

    std::string digits;
    const auto takeDigits = [&] {
        while (isDigit(peek()) || (peek() == '_' && isDigit(peek(1)))) {
            if (peek() != '_') digits += peek();
            position_++;
        }
    };

    takeDigits();
    if (peek() == '.' && isDigit(peek(1))) {
        digits += '.';
        position_++;
        takeDigits();
    }
    if (peek() == 'e' || peek() == 'E') {
        const bool isSigned = peek(1) == '+' || peek(1) == '-';
        if (isDigit(peek(isSigned ? 2 : 1))) {
            digits += 'e';
            position_++;
            if (isSigned) {
                if (peek() == '-') digits += '-';
                position_++;
            }
            takeDigits();
        }
    }

    Token token = make(TokenKind::Number);
    if (const auto number = numeric::parseDecimal(digits)) {
        token.number = *number;
    } else {
        report_.error(token.span, "Number is out of range");
    }
    return token;
}

Token Lexer::lexIntegerIn(int base) {
    position_ += 2;
    double value = 0;
    int count = 0;
    for (; isHexDigit(peek()) || (peek() == '_' && isHexDigit(peek(1))); position_++) {
        if (peek() == '_') continue;
        int digit = 0;
        std::from_chars(&text_[position_], &text_[position_] + 1, digit, 16);
        if (digit >= base) break;
        value = value * base + digit;
        count++;
    }
    Token token = make(TokenKind::Number);
    token.number = value;
    if (count == 0) report_.error(token.span, "Expected digits after `" + token.text + "`");
    return token;
}

Token Lexer::lexString(char quote) {
    position_++;
    std::string value;
    while (!isAtEnd() && peek() != quote && peek() != '\n') {
        if (peek() == '\\') {
            lexEscape(value);
        } else {
            value += text_[position_++];
        }
    }

    const bool isClosed = peek() == quote;
    if (isClosed) position_++;
    Token token = make(TokenKind::String);
    token.text = std::move(value);
    if (!isClosed) report_.error(token.span, "Unclosed string", "use `` ` `` for a string with several lines");
    return token;
}

Token Lexer::lexTemplate(bool isHead) {
    position_++; // ` or }
    std::string value;
    while (!isAtEnd()) {
        if (match("`")) {
            if (!isHead) templateBraces_.pop_back();
            Token token = make(isHead ? TokenKind::String : TokenKind::TemplateTail);
            token.text = std::move(value);
            return token;
        }
        if (match("${")) {
            if (isHead) templateBraces_.push_back(0);
            Token token = make(isHead ? TokenKind::TemplateHead : TokenKind::TemplateMiddle);
            token.text = std::move(value);
            return token;
        }
        if (peek() == '\\') {
            lexEscape(value);
        } else if (peek() == '\r' && peek(1) == '\n') {
            position_++; // the line ends of Windows give the same string
        } else {
            value += text_[position_++];
        }
    }

    report_.error({start_, start_ + 1}, "Unclosed string", "close it with `` ` ``");
    if (!isHead) templateBraces_.pop_back();
    Token token = make(isHead ? TokenKind::String : TokenKind::TemplateTail);
    token.text = std::move(value);
    return token;
}

void Lexer::lexEscape(std::string& out) {
    const uint32_t begin = position_;
    position_++; // backslash
    if (isAtEnd()) return;

    const char c = text_[position_++];
    switch (c) {
        case 'n': out += '\n'; return;
        case 't': out += '\t'; return;
        case 'r': out += '\r'; return;
        case '0': out += '\0'; return;
        case '\\': case '"': case '\'': case '`': case '$': out += c; return;
        case 'u': {
            uint32_t codepoint = 0;
            if (match("{")) {
                const char* first = text_.data() + position_;
                const auto result = std::from_chars(first, text_.data() + text_.size(), codepoint, 16);
                position_ += static_cast<uint32_t>(result.ptr - first);
                const bool isScalar = codepoint <= 0x10FFFF && !(codepoint >= 0xD800 && codepoint <= 0xDFFF);
                if (result.ec == std::errc() && isScalar && match("}")) {
                    utf8::append(out, codepoint);
                    return;
                }
            }
            break;
        }
        default: position_ += utf8::decode(text_, position_ - 1).length - 1;
    }
    report_.error({begin, position_}, "Unknown escape sequence", "available: \\n \\t \\r \\0 \\\\ \\\" \\' \\` \\$ \\u{AC8C}");
}

Token Lexer::lexPunctuation() {
    for (const Punctuation& punctuation : Punctuations) {
        if (punctuation.text[0] == peek() && match(punctuation.text)) return make(punctuation.kind);
    }
    position_ += utf8::decode(text_, position_).length;
    Token token = make(TokenKind::Error);
    report_.error(token.span, "Unknown character `" + token.text + "`");
    return token;
}

}
