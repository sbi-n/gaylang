#pragma once

#include "compiler/syntax/ast.h"
#include "compiler/syntax/token.h"
#include "source/diagnostic.h"

#include <functional>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace gay {

enum class ParseMode {
    File,
    Repl, // also accepts a bare expression like `1 + 2` as a statement
};

class Parser {
public:
    Parser(std::vector<Token> tokens, Reporter report, ParseMode mode)
        : tokens_(std::move(tokens)), report_(report), mode_(mode) {}

    std::unique_ptr<Module> parseModule();
    // Reads nothing but a type. The module declares it under this name.
    std::unique_ptr<Module> parseTypeAs(std::string name);

private:
    // Thrown on a syntax error. The closest statement list catches it and continues with the next statement.
    struct SyntaxError {};

    std::unique_ptr<Module> newModule() const;

    // Statements
    std::vector<StmtPtr> parseStatements(TokenKind end);
    StmtPtr parseStatement();
    StmtPtr parseExport();
    StmtPtr parseImport();
    StmtPtr parseVariable(bool isExported);
    StmtPtr parseTypeAlias(bool isExported);
    StmtPtr parseFunctionStatement(bool isExported);
    StmtPtr parseClass(bool isExported);
    void parseClassMembers(ClassStmt& statement);
    void parseClassMember(ClassStmt& statement);
    StmtPtr parseIf();
    StmtPtr parseWhile();
    StmtPtr parseFor();
    StmtPtr parseForIn(Token keyword);
    StmtPtr parseReturn();
    StmtPtr parseTry();
    StmtPtr parseAssignmentOrExpression();
    Block parseBlock();
    ExprPtr parseCondition();
    void expectStatementEnd();
    bool isAtStatementEnd() const;
    void skipToNextStatement(size_t begin);

    // Attributes. native is empty if there is none.
    void parseAttribute(std::optional<NativeAttribute>& native);
    std::optional<NativeAttribute> parseAttributes(); // all before a function
    NativeAttribute parseNativeOptions(const std::string& attribute);
    StmtPtr parseStatementWithAttributes();
    ExprPtr parseFunctionWithAttributes();
    void applyAttributes(const std::optional<NativeAttribute>& native, FunctionNode& function);
    void applyAttributes(const std::optional<NativeAttribute>& native, Expr* value, Span span);

    // Expressions, from the lowest precedence
    ExprPtr parseExpression();
    ExprPtr parseBinary(int minimumPrecedence);
    ExprPtr parseInstanceCheck(ExprPtr value, Span begin);
    ExprPtr parseUnary();
    ExprPtr parsePower();
    ExprPtr parsePostfix();
    ExprPtr parsePrimary();
    ExprPtr parseTemplate();
    ExprPtr parseList();
    ExprPtr parseTable();
    TableExpr::Item parseTableItem();
    ExprPtr parseFunctionExpression();
    ExprPtr parseArrowFunction();
    std::vector<ExprPtr> parseArguments();
    bool isArrowFunctionAhead();
    bool canContinueWith(const Token& token) const;

    // The common part of all functions
    std::vector<TypeParameterNode> parseTypeParameters();
    std::vector<FunctionNode::Parameter> parseParameters();
    void checkParameterOrder(Span span, bool isPreviousOptional, bool isOptional);

    // Types, from the lowest precedence
    TypeExprPtr parseType();
    TypeExprPtr parseUnionType();
    TypeExprPtr parseIntersectionType();
    TypeExprPtr parsePrefixType();
    TypeExprPtr parsePostfixType();
    TypeExprPtr parsePrimaryType();
    TypeExprPtr parseTemplateType();
    TypeExprPtr parseTupleType();
    TypeExprPtr parseTableType();
    bool isMappedTypeAhead() const;
    TypeExprPtr parseMappedType(Span begin);
    TypeExprPtr parseGroupOrArrowType();
    TypeExprPtr parseInferType();
    TypeExprPtr parseTypeOf();
    bool isLabelAhead() const;
    TypeExprPtr parseOptionalAnnotation();
    TypeExprPtr parseReturnAnnotation();
    TypeExprPtr parseReturnType();
    std::vector<TypeExprPtr> parseTypeArguments();
    std::vector<TypeExprPtr> tryParseCallTypeArguments();
    void expectTypeArgumentsEnd();

    // Tokens
    const Token& peek(size_t ahead = 0) const;
    const Token& previous() const { return tokens_[position_ - 1]; }
    bool check(TokenKind kind) const { return peek().kind == kind; }
    bool match(TokenKind kind);
    Token advance();
    Token expect(TokenKind kind, std::string_view what);
    // A word that only has a meaning in some places, and can be a name elsewhere
    bool checkWord(std::string_view word) const { return check(TokenKind::Identifier) && peek().text == word; }
    Token expectPropertyName();
    bool isPropertyName(const Token& token) const;
    [[noreturn]] void fail(const Token& at, std::string message, std::string hint = {});

    // Undoes everything if the attempt fails. With PeekOnly, also if it succeeds.
    enum class Speculation { KeepOnSuccess, PeekOnly };
    bool speculate(Speculation mode, const std::function<void()>& attempt);

    template <typename T>
    std::unique_ptr<T> finish(std::unique_ptr<T> node, Span begin) {
        node->span = begin.to(previous().span);
        return node;
    }

    std::vector<Token> tokens_;
    Reporter report_;
    ParseMode mode_;
    size_t position_ = 0;
    // Where a `>=` was split into `>` and `=`, with the original token
    std::vector<std::pair<size_t, Token>> splitTokens_;

    // Counts the nesting depth. The later passes walk the tree recursively, so the depth has to be limited.
    class NestingScope {
    public:
        explicit NestingScope(Parser& parser) : parser_(parser) { deepen(); }
        ~NestingScope() { parser_.nesting_ -= depth_; }
        void deepen();

    private:
        Parser& parser_;
        int depth_ = 0;
    };
    int nesting_ = 0;

    // Newlines do not end a statement inside parentheses, but they do again inside a block within them.
    int openBrackets_ = 0;
    // In `[K 인 (A | B) => N]` the arrow belongs to K. So at this depth of brackets, no function type can begin.
    int mappedKeysDepth_ = -1;

    class MappedKeysScope {
    public:
        explicit MappedKeysScope(Parser& parser)
            : parser_(parser), saved_(std::exchange(parser.mappedKeysDepth_, parser.openBrackets_)) {}
        ~MappedKeysScope() { parser_.mappedKeysDepth_ = saved_; }

    private:
        Parser& parser_;
        int saved_;
    };

    class BracketScope {
    public:
        explicit BracketScope(Parser& parser) : parser_(parser) { parser_.openBrackets_++; }
        ~BracketScope() { parser_.openBrackets_--; }

    private:
        Parser& parser_;
    };

    class BlockScope {
    public:
        explicit BlockScope(Parser& parser) : parser_(parser), saved_(std::exchange(parser.openBrackets_, 0)) {}
        ~BlockScope() { parser_.openBrackets_ = saved_; }

    private:
        Parser& parser_;
        int saved_;
    };
};

}
