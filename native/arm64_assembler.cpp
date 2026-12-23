#include "native/assembler.h"

#include <bit>
#include <optional>
#include <utility>

namespace gay::native {

namespace {

// x16 to x18 are not in any role: the first two are for single functions of this file, and the system uses the third.
constexpr Gp Temporary{16};
constexpr Gp Zero{31};
constexpr Gp StackPointer{31}; // the same number, the instruction decides
constexpr Gp FramePointer{29};
constexpr Gp ReturnAddress{30};
// Values whose address is 0, to remove the type from an address
constexpr Gp TableTag{24};
constexpr Gp InstanceTag{25};
constexpr Gp FunctionTag{26};

const RegisterRoles Roles = {
    .state = {19}, .frame = {20}, .values = {21}, .globals = {22}, .null = {23},
    .free = {{{9}, {10}, {11}, {12}, {13}, {14}}},
    .freeDoubles = {{{0}, {1}, {2}}},
    .arguments = {{{0}, {1}}},
    .result = {0},
    .argumentCount = {15},
    .homes = {{8}, {9}, {10}, {11}, {12}, {13}, {14}, {15}, // C++ keeps these
              {16}, {17}, {18}, {19}, {20}, {21}, {22}, {23}, {24}, {25}, {26}, {27}, {28}, {29}, {30}, {31}},
    .savedHomes = 8,
};
constexpr Fp Compared{7};

enum class Condition : uint32_t { Equal, NotEqual, NotBelow, Below, Negative, NotNegative, Overflow, NoOverflow, Above, NotAbove };

// The other conditions are not true after comparing with NaN.
Condition conditionFor(Comparison comparison) {
    switch (comparison) {
        case Comparison::Equal: return Condition::Equal;
        case Comparison::NotEqual: return Condition::NotEqual;
        case Comparison::Less: return Condition::Negative;
        case Comparison::NotLess: return Condition::NotNegative;
        case Comparison::LessEqual: return Condition::NotAbove;
        case Comparison::NotLessEqual: return Condition::Above;
        case Comparison::Unordered: return Condition::Overflow;
    }
    std::unreachable();
}

uint64_t bitsOf(ValueType type) {
    return std::bit_cast<uint64_t>(Value(type, nullptr));
}

class Arm64Assembler final : public Assembler {
public:
    const RegisterRoles& roles() const override { return Roles; }

    // ─── Moving values ───

    void move(Gp to, Gp from) override {
        if (to != from) emit(0xAA0003E0, to, {}, from); // orr
    }
    void move(Fp to, Fp from) override {
        if (to != from) emit(0x1E604000, to, from);
    }
    void set(Gp to, uint64_t bits) override {
        const auto part = [&](int i) { return static_cast<uint32_t>(bits >> 16 * i & 0xFFFF); };
        int parts = 0;
        for (int i = 0; i < 4; i++) parts += part(i) != 0;
        if (parts > 2) {
            refer(constant(bits), Distance19);
            emit(0x58000000, to); // ldr
            return;
        }
        uint32_t opcode = 0xD2800000; // movz clears the other parts, and movk keeps them
        for (int i = 0; i < 4; i++) {
            if (part(i) == 0 && !(parts == 0 && i == 3)) continue;
            emit(opcode | static_cast<uint32_t>(i) << 21 | part(i) << 5, to);
            opcode = 0xF2800000;
        }
    }
    void set(Fp to, uint64_t bits) override {
        if (bits == 0) {
            emit(0x9E6703E0, to); // fmov from the zero register
        } else if (const auto small = encodeSmall(bits)) {
            emit(0x1E601000 | *small << 13, to);
        } else {
            refer(constant(bits), Distance19);
            emit(0x5C000000, to); // ldr
        }
    }
    void load(Gp to, Address from) override { access(0xF9400000, 3, to.number, from); }
    void load(Fp to, Address from) override { access(0xFD400000, 3, to.number, from); }
    void load32(Gp to, Address from) override { access(0xB9400000, 2, to.number, from); }
    void load8(Gp to, Address from) override { access(0x39400000, 0, to.number, from); }
    void store(Gp from, Address to) override { access(0xF9000000, 3, from.number, to); }
    void store(Fp from, Address to) override { access(0xFD000000, 3, from.number, to); }
    void loadPair(Gp first, Gp second, Address from) override {
        if (accessPair(0xA9400000, first, second, from)) return;
        // One of them may replace the address.
        load(first == from.base ? second : first, {from.base, from.offset + (first == from.base ? 8 : 0)});
        load(first == from.base ? first : second, {from.base, from.offset + (first == from.base ? 0 : 8)});
    }
    void storePair(Gp first, Gp second, Address to) override {
        if (accessPair(0xA9000000, first, second, to)) return;
        store(first, to);
        store(second, {to.base, to.offset + 8});
    }
    void loadElement(Gp to, Gp base, Gp index) override { emit(0xF8607800, to, base, index); }
    void loadElement(Fp to, Gp base, Gp index) override { emit(0xFC607800, Gp{to.number}, base, index); }
    void storeElement(Gp from, Gp base, Gp index) override { emit(0xF8207800, from, base, index); }
    void storeElement(Fp from, Gp base, Gp index) override { emit(0xFC207800, Gp{from.number}, base, index); }

    // ─── Integers ───

    void add(Gp to, Gp left, int32_t right) override {
        const uint32_t size = right < 0 ? 0 - static_cast<uint32_t>(right) : static_cast<uint32_t>(right);
        const uint32_t opcode = right < 0 ? 0xD1000000 : 0x91000000;
        if (size < 1 << 12) {
            emit(opcode | size << 10, to, left);
        } else {
            set(Temporary, static_cast<uint64_t>(int64_t{right}));
            add(to, left, Temporary);
        }
    }
    void add(Gp to, Gp left, Gp right) override { emit(0x8B000000, to, left, right); }
    void subtract(Gp to, Gp left, Gp right) override { emit(0xCB000000, to, left, right); }
    void combine(Gp to, Gp left, Gp right) override { emit(0xAA000000, to, left, right); }
    void shiftLeft(Gp to, Gp from, int count) override { moveBits(to, from, 64 - count, 63 - count); }
    void shiftRight(Gp to, Gp from, int count) override { moveBits(to, from, count, 63); }
    void lowBits(Gp to, Gp from, int count) override { moveBits(to, from, 0, count - 1); }
    void remainder(Gp to, Gp left, Gp right) override {
        emit(0x9AC00800, Temporary, left, right);                                                    // udiv
        emit(0x9B008000 | static_cast<uint32_t>(left.number) << 10, to, Temporary, right); // msub: left - quotient * right
    }

    // ─── Doubles ───

    void add(Fp to, Fp left, Fp right) override { emit(0x1E602800, to, left, right); }
    void subtract(Fp to, Fp left, Fp right) override { emit(0x1E603800, to, left, right); }
    void multiply(Fp to, Fp left, Fp right) override { emit(0x1E600800, to, left, right); }
    void divide(Fp to, Fp left, Fp right) override { emit(0x1E601800, to, left, right); }
    void negate(Fp to, Fp from) override { emit(0x1E614000, to, from); }
    void absolute(Fp to, Fp from) override { emit(0x1E60C000, to, from); }
    void squareRoot(Fp to, Fp from) override { emit(0x1E61C000, to, from); }
    void floor(Fp to, Fp from) override { emit(0x1E654000, to, from); }
    void ceiling(Fp to, Fp from) override { emit(0x1E64C000, to, from); }
    void truncate(Fp to, Fp from) override { emit(0x1E65C000, to, from); }
    void minimum(Fp to, Fp first, Fp second) override { select(to, second, first, Condition::Negative); }
    void maximum(Fp to, Fp first, Fp second) override { select(to, second, first, Condition::Above); }
    void toDouble(Fp to, Gp from) override { emit(0x9E620000, Gp{to.number}, from); }
    void toInteger(Gp to, Fp from, Label otherwise) override {
        emit(0x9E780000, to, Gp{from.number}); // fcvtzs
        toDouble(Compared, to);
        compare(Compared, from);
        jumpIf(Condition::NotEqual, otherwise);
    }
    void compare(Fp left, Fp right) override { emit(0x1E602000, Fp{0}, left, right); }
    void jumpIf(Comparison comparison, Label target) override { jumpIf(conditionFor(comparison), target); }
    void setBooleanIf(Gp to, Comparison comparison) override { setBooleanIf(to, conditionFor(comparison)); }

    // ─── Values ───

    void unbox(Gp to, Gp value, ValueType type, Label otherwise) override {
        // If the type is right, only the address is left.
        const Gp tag = type == ValueType::Table      ? TableTag
                       : type == ValueType::Instance ? InstanceTag
                       : type == ValueType::Function ? FunctionTag
                                                     : Temporary;
        if (tag == Temporary) set(tag, bitsOf(type));
        emit(0xCA000000, to, value, tag);         // eor
        emit(0xF2400000 | 16 << 16 | 18 << 10, Zero, to); // tst with the 16 highest and 3 lowest bits
        jumpIf(Condition::NotEqual, otherwise);
    }
    void unbox(Gp to, Gp value, ValueType) override {
        emit(0x92400000 | 61 << 16 | 44 << 10, to, value); // and with the other 45 bits
    }
    void jumpIfTrue(Gp value, Label target) override {
        compareWithFalse(value);
        jumpIf(Condition::Above, target);
    }
    void jumpIfFalse(Gp value, Label target) override {
        compareWithFalse(value);
        jumpIf(Condition::NotAbove, target);
    }
    void setBooleanIfFalse(Gp to, Gp value) override {
        compareWithFalse(value);
        setBooleanIf(to, Condition::NotAbove);
    }
    void setBooleanIfEqual(Gp to, Gp left, Gp right) override {
        compare(left, right);
        setBooleanIf(to, Condition::Equal);
    }

    // ─── Jumps and calls ───

    void jump(Label target) override {
        refer(target, Distance26);
        append(0x14000000);
    }
    void jumpTo(Gp address) override { emit(0xD61F0000, Gp{0}, address); }
    void jumpIfEqual(Gp left, Gp right, Label target) override {
        compare(left, right);
        jumpIf(Condition::Equal, target);
    }
    void jumpIfNotEqual(Gp left, Gp right, Label target) override {
        compare(left, right);
        jumpIf(Condition::NotEqual, target);
    }
    void jumpIfEqual(Gp left, uint16_t right, Label target) override {
        if (right != 0) {
            compare(left, right);
            jumpIf(Condition::Equal, target);
        } else {
            refer(target, Distance19);
            emit(0xB4000000, left); // cbz
        }
    }
    void jumpIfNotEqual(Gp left, uint16_t right, Label target) override {
        if (right != 0) {
            compare(left, right);
            jumpIf(Condition::NotEqual, target);
        } else {
            refer(target, Distance19);
            emit(0xB5000000, left); // cbnz
        }
    }
    void jumpIfBelow(Gp left, Gp right, Label target) override {
        compare(left, right);
        jumpIf(Condition::Below, target);
    }
    void jumpIfNotBelow(Gp left, Gp right, Label target) override {
        compare(left, right);
        jumpIf(Condition::NotBelow, target);
    }
    void jumpIfBelow(Gp left, uint16_t right, Label target) override {
        compare(left, right);
        jumpIf(Condition::Below, target);
    }
    void addressOf(Gp to, Label label) override {
        refer(label, Distance21);
        emit(0x10000000, to); // adr
    }
    void callCpp(const void* function) override {
        set(Temporary, reinterpret_cast<uintptr_t>(function));
        emit(0xD63F0000, Gp{0}, Temporary); // blr
    }

    void beginEntry() override {
        emit(0xA9800000 | pairOffset(-SavedSize) | uint32_t{ReturnAddress.number} << 10, FramePointer, StackPointer); // stp
        emit(0x91000000, FramePointer, StackPointer);
        saveRegisters(0);
        set(Roles.null, bitsOf(ValueType::Null));
        set(TableTag, bitsOf(ValueType::Table));
        set(InstanceTag, bitsOf(ValueType::Instance));
        set(FunctionTag, bitsOf(ValueType::Function));
    }
    void endEntry() override {
        saveRegisters(0x00400000);
        emit(0xA8C00000 | pairOffset(SavedSize) | uint32_t{ReturnAddress.number} << 10, FramePointer, StackPointer); // ldp
        append(0xD65F03C0);                                                                                          // ret
    }

protected:
    bool resolve(const Reference& reference, int64_t distance) override {
        const auto change = [&](uint32_t bits) {
            for (size_t i = 0; i < sizeof bits; i++) code_[reference.position + i] |= static_cast<uint8_t>(bits >> 8 * i);
        };
        const auto fits = [&](int bits) { return distance >= -(int64_t{1} << (bits - 1)) && distance < int64_t{1} << (bits - 1); };
        const auto words = static_cast<uint32_t>(distance / 4);
        switch (reference.kind) {
            case Distance19:
                change((words & 0x7FFFF) << 5);
                return fits(21);
            case Distance21:
                change((static_cast<uint32_t>(distance) & 3) << 29 | (words & 0x7FFFF) << 5);
                return fits(21);
            default:
                change(words & 0x3FFFFFF);
                return fits(28);
        }
    }

private:
    // How many bits an instruction has for a distance, and where they are
    enum ReferenceKind { Distance19, Distance21, Distance26 };

    static constexpr int SavedSize = 160;

    void emit(uint32_t opcode, Gp to, Gp left = {}, Gp right = {}) {
        append(opcode | uint32_t{right.number} << 16 | uint32_t{left.number} << 5 | to.number);
    }
    void emit(uint32_t opcode, Fp to, Fp left = {}, Fp right = {}) {
        emit(opcode, Gp{to.number}, Gp{left.number}, Gp{right.number});
    }

    // opcode is the variant whose offset has 12 bits and counts in units of the size.
    void access(uint32_t opcode, int sizeBits, uint8_t reg, Address address) {
        const uint32_t unscaled = opcode & ~0x01000000u;
        const auto offset = static_cast<uint32_t>(address.offset);
        if (address.offset >= 0 && offset % (1u << sizeBits) == 0 && offset >> sizeBits < 1 << 12) {
            emit(opcode | offset >> sizeBits << 10, Gp{reg}, address.base);
        } else if (address.offset >= -256 && address.offset < 256) {
            emit(unscaled | (offset & 0x1FF) << 12, Gp{reg}, address.base);
        } else {
            set(Temporary, static_cast<uint64_t>(int64_t{address.offset}));
            emit(unscaled | 0x00206800, Gp{reg}, address.base, Temporary);
        }
    }
    static uint32_t pairOffset(int32_t offset) { return (static_cast<uint32_t>(offset / 8) & 0x7F) << 15; }
    bool accessPair(uint32_t opcode, Gp first, Gp second, Address address) {
        if (address.offset % 8 != 0 || address.offset < -512 || address.offset > 504) return false;
        emit(opcode | pairOffset(address.offset) | uint32_t{second.number} << 10, first, address.base);
        return true;
    }
    // Loads them if the bit for loading is given.
    void saveRegisters(uint32_t load) {
        int32_t offset = 16;
        for (uint8_t reg = 19; reg < 29; reg += 2, offset += 16) {
            accessPair(0xA9000000 | load, Gp{reg}, Gp{static_cast<uint8_t>(reg + 1)}, {StackPointer, offset});
        }
        for (uint8_t reg = 8; reg < 16; reg += 2, offset += 16) {
            accessPair(0x6D000000 | load, Gp{reg}, Gp{static_cast<uint8_t>(reg + 1)}, {StackPointer, offset});
        }
    }

    // The left one if it compares like this to the right one, and otherwise the right one
    void select(Fp to, Fp left, Fp right, Condition condition) {
        compare(left, right);
        emit(0x1E600C00 | static_cast<uint32_t>(condition) << 12, to, left, right); // fcsel
    }

    // ubfm, which most shifts are made of
    void moveBits(Gp to, Gp from, int rotation, int last) {
        emit(0xD3400000 | static_cast<uint32_t>(rotation & 63) << 16 | static_cast<uint32_t>(last) << 10, to, from);
    }
    // Some doubles fit into the instruction: 1 to 1.9375 in steps of 1/16, times a power of 2 from 1/8 to 16.
    static std::optional<uint32_t> encodeSmall(uint64_t bits) {
        const auto exponent = static_cast<uint32_t>(bits >> 54 & 0x1FF);
        const bool isEncodable = bits << 16 == 0 && (exponent == 0x100 || exponent == 0x0FF);
        if (!isEncodable) return std::nullopt;
        return static_cast<uint32_t>(bits >> 63) << 7 | (exponent & 1) << 6 | static_cast<uint32_t>(bits >> 48 & 0x3F);
    }

    void compare(Gp left, Gp right) { emit(0xEB000000, Zero, left, right); }
    void compare(Gp left, uint16_t right) {
        if (right < 1 << 12) {
            emit(0xF1000000 | uint32_t{right} << 10, Zero, left);
        } else {
            set(Temporary, right);
            compare(left, Temporary);
        }
    }
    // After this, 구라 and 보추 are not above, and everything else is above.
    void compareWithFalse(Gp value) {
        subtract(Temporary, value, Roles.null);
        compare(Temporary, uint16_t{1});
    }
    void jumpIf(Condition condition, Label target) {
        refer(target, Distance19);
        append(0x54000000 | static_cast<uint32_t>(condition));
    }
    void setBooleanIf(Gp to, Condition condition) {
        const uint32_t opposite = static_cast<uint32_t>(condition) ^ 1;
        emit(0x9A9F07E0 | opposite << 12, Temporary);   // cset
        emit(0x8B000000 | 3 << 10, to, Roles.null, Temporary); // 보추 + 8 if it is true ...
        add(to, to, static_cast<int32_t>(ValueType::Boolean)); // ... + the type
    }
};

}

std::unique_ptr<Assembler> createArm64Assembler() {
    return std::make_unique<Arm64Assembler>();
}

}
