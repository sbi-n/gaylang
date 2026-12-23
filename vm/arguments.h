#pragma once

#include "vm/object.h"
#include "vm/table.h"

#include <span>
#include <string_view>

namespace gay {

// What a builtin function was called with. The compiler checks most calls, but not those of an `아무거나`. So everything
// that a function reads from here is checked once more.
class Arguments {
public:
    Arguments(const BuiltinFunction& callee, std::span<const Value> values) : callee_(callee), values_(values) {}

    const BuiltinFunction& callee() const { return callee_; }
    size_t size() const { return values_.size(); }
    Value operator[](size_t i) const { return i < values_.size() ? values_[i] : Value(); } // a missing argument is 보추
    bool has(size_t i) const { return !(*this)[i].isNull(); }

    double number(size_t i) const {
        if (!(*this)[i].isNumber()) [[unlikely]] fail(i, "`게이숫자`");
        return values_[i].number();
    }
    String& string(size_t i) const {
        if (!(*this)[i].isString()) [[unlikely]] fail(i, "`게이문자열`");
        return *values_[i].string();
    }
    Table& table(size_t i) const {
        if (!(*this)[i].isTable()) [[unlikely]] fail(i, "a table");
        return *values_[i].table();
    }
    Buffer& buffer(size_t i) const {
        if (!(*this)[i].isBuffer()) [[unlikely]] fail(i, "`게이버퍼`");
        return *values_[i].buffer();
    }
    // Functions that call back with the position of an element rely on this.
    Table& list(size_t i) const {
        if (!table(i).isList()) [[unlikely]] fail(i, "a list");
        return table(i);
    }
    Value function(size_t i) const {
        if ((*this)[i].type() != ValueType::Function) [[unlikely]] fail(i, "a function");
        return values_[i];
    }

    double wholeNumber(size_t i) const;
    // A whole number that is not negative
    size_t count(size_t i) const;
    // A place in something of this length. Negative numbers count from the end, and everything outside is cut off.
    size_t place(size_t i, size_t length, size_t fallback) const;

    // expected completes "Wrong argument 1 for `f`: expected ..."
    [[noreturn]] void fail(size_t i, std::string_view expected) const;

private:
    const BuiltinFunction& callee_;
    std::span<const Value> values_;
};

}
