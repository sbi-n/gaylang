// 삼십이비트, which does the same as bit32 in Luau

#include "library/helpers.h"

#include <bit>
#include <cmath>
#include <cstdint>
#include <functional>
#include <string>

namespace gay {

namespace {

constexpr int BitCount = 32;
constexpr uint32_t AllBits = ~uint32_t{0};

// The lowest 32 bits of a number without its fraction. -1 has all of them.
uint32_t toBits(double number) {
    constexpr double Limit = 9223372036854775808.0; // 2^63
    if (!(std::fabs(number) < Limit)) return 0;     // also for NaN
    return static_cast<uint32_t>(static_cast<int64_t>(number));
}

uint32_t bits(const Arguments& arguments, size_t i) {
    return toBits(arguments.number(i));
}

// ─── All bits at once ──────────────────────────────────────

template <typename Combine>
uint32_t combineAll(const Arguments& arguments, uint32_t start, Combine combine) {
    for (size_t i = 0; i < arguments.size(); i++) start = combine(start, bits(arguments, i));
    return start;
}

Value bitAnd(VirtualMachine&, const Arguments& arguments) {
    return toValue(combineAll(arguments, AllBits, std::bit_and()));
}

Value bitOr(VirtualMachine&, const Arguments& arguments) {
    return toValue(combineAll(arguments, 0, std::bit_or()));
}

Value bitXor(VirtualMachine&, const Arguments& arguments) {
    return toValue(combineAll(arguments, 0, std::bit_xor()));
}

Value haveCommon(VirtualMachine&, const Arguments& arguments) {
    return Value(combineAll(arguments, AllBits, std::bit_and()) != 0);
}

// ─── The bits of one number ────────────────────────────────

template <uint32_t (*Function)(uint32_t)>
Value ofOne(VirtualMachine&, const Arguments& arguments) {
    return toValue(Function(bits(arguments, 0)));
}

uint32_t invert(uint32_t bits) {
    return ~bits;
}

uint32_t swapBytes(uint32_t bits) {
    return std::byteswap(bits);
}

uint32_t countLeadingZeros(uint32_t bits) {
    return static_cast<uint32_t>(std::countl_zero(bits));
}

uint32_t countTrailingZeros(uint32_t bits) {
    return static_cast<uint32_t>(std::countr_zero(bits));
}

// ─── Moving bits ───────────────────────────────────────────

// A negative distance goes in the other direction.
template <uint32_t (*Function)(uint32_t bits, double distance)>
Value moved(VirtualMachine&, const Arguments& arguments) {
    return toValue(Function(bits(arguments, 0), arguments.number(1)));
}

uint32_t shiftLeft(uint32_t bits, double distance) {
    if (!(std::fabs(distance) < BitCount)) return 0;
    const auto count = static_cast<int>(distance);
    return count < 0 ? bits >> -count : bits << count;
}

uint32_t shiftRight(uint32_t bits, double distance) {
    return shiftLeft(bits, -distance);
}

// To the right. The highest bit fills the places that become free.
uint32_t shiftArithmetic(uint32_t bits, double distance) {
    if (distance < 0) return shiftLeft(bits, -distance);
    const auto count = static_cast<int>(std::fmin(distance, BitCount - 1));
    return static_cast<uint32_t>(static_cast<int32_t>(bits) >> count);
}

uint32_t rotateLeft(uint32_t bits, double distance) {
    return std::rotl(bits, static_cast<int>(toBits(distance) % BitCount));
}

uint32_t rotateRight(uint32_t bits, double distance) {
    return std::rotr(bits, static_cast<int>(toBits(distance) % BitCount));
}

// ─── Some of the bits ──────────────────────────────────────

// Bits next to each other. The position of the lowest one is an argument, and how many there are is the next one.
struct Field {
    int position;
    uint32_t mask; // for a field at position 0

    Field(const Arguments& arguments, size_t i) {
        const double wanted = std::trunc(arguments.number(i));
        if (!(wanted >= 0 && wanted < BitCount)) arguments.fail(i, "a position from 0 to 31");
        position = static_cast<int>(wanted);
        const double size = arguments.has(i + 1) ? std::trunc(arguments.number(i + 1)) : 1;
        const int most = BitCount - position;
        if (!(size >= 1 && size <= most)) arguments.fail(i + 1, "a number from 1 to " + std::to_string(most));
        mask = AllBits >> (BitCount - static_cast<int>(size));
    }
};

Value extract(VirtualMachine&, const Arguments& arguments) {
    const uint32_t from = bits(arguments, 0);
    const Field field(arguments, 1);
    return toValue(from >> field.position & field.mask);
}

Value replace(VirtualMachine&, const Arguments& arguments) {
    const uint32_t old = bits(arguments, 0);
    const uint32_t wanted = bits(arguments, 1);
    const Field field(arguments, 2);
    return toValue((old & ~(field.mask << field.position)) | (wanted & field.mask) << field.position);
}

constexpr const char* OneNumber = "(수: 게이숫자) => 게이숫자";
constexpr const char* AnyNumbers = "(...수들: 게이숫자[]) => 게이숫자";
constexpr const char* Move = "(수: 게이숫자, 칸: 게이숫자) => 게이숫자";

constexpr BuiltinDefinition Members[] = {
    {"논리곱", AnyNumbers, bitAnd},
    {"논리합", AnyNumbers, bitOr},
    {"배타적논리합", AnyNumbers, bitXor},
    {"부정", OneNumber, ofOne<invert>},
    {"겹치는가", "(...수들: 게이숫자[]) => 게이부울", haveCommon},

    {"왼쪽시프트", Move, moved<shiftLeft>},
    {"오른쪽시프트", Move, moved<shiftRight>},
    {"산술시프트", Move, moved<shiftArithmetic>},
    {"왼쪽회전", Move, moved<rotateLeft>},
    {"오른쪽회전", Move, moved<rotateRight>},

    {"꺼내기", "(수: 게이숫자, 자리: 게이숫자, 개수?: 게이숫자) => 게이숫자", extract},
    {"바꾸기", "(수: 게이숫자, 새값: 게이숫자, 자리: 게이숫자, 개수?: 게이숫자) => 게이숫자", replace},
    {"바이트뒤집기", OneNumber, ofOne<swapBytes>},
    {"앞0개수", OneNumber, ofOne<countLeadingZeros>},
    {"뒤0개수", OneNumber, ofOne<countTrailingZeros>},
};

}

extern const std::span<const BuiltinDefinition> BitLibrary = Members;

}
