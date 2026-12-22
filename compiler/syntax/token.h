#pragma once

#include "source/source_file.h"

#include <string>

namespace gay {

enum class TokenKind {
    EndOfFile,
    Error,

    Identifier,
    Number,
    String,
    // `text${expression}text${expression}text` is split into Head, expression, Middle, expression, Tail.
    TemplateHead,
    TemplateMiddle,
    TemplateTail,

    // Keywords
    Let,       // 조이고
    Const,     // 쪼이고
    TypeAlias, // 유형
    If,        // 만약
    ElseIf,    // 또는
    Else,      // 그 외
    For,       // 팡팡
    While,     // 앙앙
    Break,     // 중단
    Continue,  // 계속
    Return,    // 반환
    True,      // 찐
    False,     // 구라
    Null,      // 보추
    Try,       // 시도
    Catch,     // 처리
    Finally,   // 결국
    Function,  // 게이함수
    Class,     // 게익체
    Import,    // 가져오기
    Export,    // 내보내기
    Readonly,  // 리드온리
    In,        // in

    LeftParen, RightParen,
    LeftBracket, RightBracket,
    LeftBrace, RightBrace,
    Comma, Dot, Ellipsis, Colon, Semicolon, Question, At, Hash,
    Arrow,

    Plus, Minus, Star, Slash, TildeSlash, Percent, StarStar,
    Equal, PlusEqual, MinusEqual, StarEqual, SlashEqual, TildeSlashEqual, PercentEqual, StarStarEqual,
    EqualEqual, BangEqual, Less, LessEqual, Greater, GreaterEqual,
    AmpAmp, PipePipe, QuestionQuestion, Bang,
    Amp, Pipe,
};

struct Token {
    TokenKind kind = TokenKind::EndOfFile;
    Span span;
    std::string text; // the name, or the string with its escapes resolved
    double number = 0;
    bool startsLine = false;
};

}
