#pragma once

#include <bit>
#include <cstdint>

namespace gay {

struct Instance;
struct Object;
struct String;
class Table;

enum class ValueType : uint8_t { Null, Boolean, Number, String, Table, Function, Box, Instance };

// A value in a register or a table. The type is packed into the same 64 bits (NaN boxing).
//   number      the bits of the double
//   others      the top 14 bits are all 1, the lowest 3 bits are the type, and an address or boolean is in between
// No arithmetic produces a NaN whose top 14 bits are all 1, so the two never mix.
class Value {
public:
    Value() : Value(ValueType::Null, uint64_t{0}) {}
    explicit Value(bool boolean) : Value(ValueType::Boolean, uint64_t{boolean} << TypeBits) {}
    explicit Value(double number) : bits_(std::bit_cast<uint64_t>(number)) {}
    Value(ValueType type, Object* object) : Value(type, reinterpret_cast<uintptr_t>(object)) {}

    ValueType type() const { return isNumber() ? ValueType::Number : static_cast<ValueType>(bits_ & TypeMask); }
    bool isNull() const { return bits_ == Value().bits_; }
    bool isNumber() const { return bits_ < Boxed; }
    bool isString() const { return isBoxed(ValueType::String); }
    bool isTable() const { return isBoxed(ValueType::Table); }
    bool isInstance() const { return isBoxed(ValueType::Instance); } // an object of a 게익체
    bool isOnHeap() const { return !isNumber() && (bits_ & TypeMask) >= static_cast<uint64_t>(ValueType::String); }

    bool boolean() const { return bits_ == Value(true).bits_; }
    double number() const { return std::bit_cast<double>(bits_); }
    Object* object() const { return reinterpret_cast<Object*>(bits_ & AddressMask); }
    String* string() const { return reinterpret_cast<String*>(bits_ & AddressMask); }
    Table* table() const { return reinterpret_cast<Table*>(bits_ & AddressMask); }
    Instance* instance() const { return reinterpret_cast<Instance*>(bits_ & AddressMask); }

    // Only 구라 and 보추 are false.
    bool isTruthy() const { return !isNull() && bits_ != Value(false).bits_; }

    // Whether all bits are the same. For anything but numbers, this alone proves equality.
    bool isIdentical(Value other) const { return bits_ == other.bits_; }

private:
    static constexpr int TypeBits = 3;
    static constexpr uint64_t TypeMask = (1 << TypeBits) - 1;
    static constexpr uint64_t Boxed = 0xFFFC'0000'0000'0000;
    static constexpr uint64_t AddressMask = 0x0000'FFFF'FFFF'FFFF & ~TypeMask;

    Value(ValueType type, uint64_t payload) : bits_(Boxed | payload | static_cast<uint64_t>(type)) {}
    bool isBoxed(ValueType type) const {
        return (bits_ & ~AddressMask) == (Boxed | static_cast<uint64_t>(type));
    }

    uint64_t bits_;
};

// Whether two strings at different addresses have the same text
bool isEqualText(const String* left, const String* right);

inline bool isEqual(Value left, Value right) {
    if (left.isNumber() && right.isNumber()) return left.number() == right.number();
    if (left.isIdentical(right)) return true;
    return left.isString() && right.isString() && isEqualText(left.string(), right.string());
}

// The name that type() returns
const char* typeName(Value value);

}
