#include "native/assembler.h"

#include <bit>
#include <iterator>
#include <optional>
#include <utility>

namespace gay::native {

namespace {

constexpr Gp Rax{0}, Rcx{1}, Rdx{2}, Rbx{3}, Rsp{4}, Rbp{5}, Rsi{6}, Rdi{7}, R8{8}, R9{9}, R10{10}, R12{12}, R13{13}, R14{14};

// These are not in any role. rax and rdx are free during an instruction of the bytecode, too.
constexpr Gp Temporary{11};
constexpr Gp NotAddress{15}; // the bits of a value that are not part of an address
constexpr Fp Compared{15};

// How C++ calls work on everything but Windows
const RegisterRoles Roles = {
    .state = Rbx, .frame = R12, .values = Rbp, .globals = R14, .null = R13,
    .free = {Rcx, Rsi, Rdi, R8, R9, R10},
    .freeDoubles = {{{0}, {1}, {2}}},
    .arguments = {Rdi, Rsi},
    .result = Rax,
    .argumentCount = Rdx,
    .homes = {{4}, {5}, {6}, {7}, {8}, {9}, {10}, {11}, {12}, {13}, {14}},
    .savedHomes = 0,
};

enum class Condition : uint8_t { Below = 2, NotBelow, Equal, NotEqual, NotAbove, Above, Unordered = 10, Ordered };

struct Opcode {
    uint8_t prefix;
    bool isWide; // 64 bits
    uint32_t bytes;
};

constexpr Opcode Load{0, true, 0x8B};
constexpr Opcode Store{0, true, 0x89};
constexpr Opcode LoadAddress{0, true, 0x8D};
constexpr Opcode Test{0, true, 0x85};
constexpr Opcode And{0, true, 0x23};
constexpr Opcode Or{0, true, 0x0B};
constexpr Opcode Xor{0, true, 0x33};
constexpr Opcode Subtract{0, true, 0x2B};
constexpr Opcode Compare{0, true, 0x3B};
constexpr Opcode LoadDouble{0xF2, false, 0x0F10};
constexpr Opcode StoreDouble{0xF2, false, 0x0F11};
constexpr Opcode MoveDouble{0, false, 0x0F28};
constexpr Opcode AddDouble{0xF2, false, 0x0F58};
constexpr Opcode MultiplyDouble{0xF2, false, 0x0F59};
constexpr Opcode SubtractDouble{0xF2, false, 0x0F5C};
constexpr Opcode DivideDouble{0xF2, false, 0x0F5E};
constexpr Opcode MinimumDouble{0xF2, false, 0x0F5D}; // the second operand if they are equal
constexpr Opcode MaximumDouble{0xF2, false, 0x0F5F};
constexpr Opcode SquareRootDouble{0xF2, false, 0x0F51};
constexpr Opcode RoundDouble{0x66, false, 0x0F3A0B};
constexpr Opcode AndDouble{0, false, 0x0F54};
constexpr Opcode XorDouble{0, false, 0x0F57};
constexpr Opcode CompareDouble{0x66, false, 0x0F2E};
constexpr Opcode ToDouble{0xF2, true, 0x0F2A};
constexpr Opcode ToInteger{0xF2, true, 0x0F2C};
constexpr Opcode MoveToDouble{0x66, true, 0x0F6E};

class X64Assembler final : public Assembler {
public:
    const RegisterRoles& roles() const override { return Roles; }

    // ─── Moving values ───

    void move(Gp to, Gp from) override {
        if (to != from) emit(Load, to, from);
    }
    void move(Fp to, Fp from) override {
        if (to != from) emit(MoveDouble, to, from);
    }
    void set(Gp to, uint64_t bits) override {
        if (bits <= UINT32_MAX) {
            emitPrefix(0, false, 0, 0, to.number);
            append(static_cast<uint8_t>(0xB8 | (to.number & 7)));
            append(static_cast<uint32_t>(bits)); // this clears the upper half
        } else {
            emitPrefix(0, true, 0, 0, to.number);
            append(static_cast<uint8_t>(0xB8 | (to.number & 7)));
            append(bits);
        }
    }
    void set(Fp to, uint64_t bits) override {
        if (bits == 0) {
            emit(XorDouble, to, to);
        } else {
            emit(LoadDouble, Gp{to.number}, constant(bits));
        }
    }
    void load(Gp to, Address from) override { emit(Load, to, from); }
    void load(Fp to, Address from) override { emit(LoadDouble, Gp{to.number}, from); }
    void load32(Gp to, Address from) override { emit({0, false, 0x8B}, to, from); }
    void load8(Gp to, Address from) override { emit({0, false, 0x0FB6}, to, from); }
    void store(Gp from, Address to) override { emit(Store, from, to); }
    void store(Fp from, Address to) override { emit(StoreDouble, Gp{from.number}, to); }
    void loadPair(Gp first, Gp second, Address from) override {
        // One of them may replace the address.
        const bool isReversed = first == from.base;
        load(isReversed ? second : first, {from.base, from.offset + (isReversed ? 8 : 0)});
        load(isReversed ? first : second, {from.base, from.offset + (isReversed ? 0 : 8)});
    }
    void storePair(Gp first, Gp second, Address to) override {
        store(first, to);
        store(second, {to.base, to.offset + 8});
    }
    void loadElement(Gp to, Gp base, Gp index) override { emit(Load, to, base, index, 3); }
    void loadElement(Fp to, Gp base, Gp index) override { emit(LoadDouble, Gp{to.number}, base, index, 3); }
    void storeElement(Gp from, Gp base, Gp index) override { emit(Store, from, base, index, 3); }
    void storeElement(Fp from, Gp base, Gp index) override { emit(StoreDouble, Gp{from.number}, base, index, 3); }

    // ─── Integers ───

    void add(Gp to, Gp left, int32_t right) override { emit(LoadAddress, to, Address{left, right}); }
    void add(Gp to, Gp left, Gp right) override { emit(LoadAddress, to, left, right, 0); }
    void subtract(Gp to, Gp left, Gp right) override {
        if (to == right && to != left) {
            move(Temporary, right);
            right = Temporary;
        }
        move(to, left);
        emit(gay::native::Subtract, to, right);
    }
    void combine(Gp to, Gp left, Gp right) override {
        if (to == right) std::swap(left, right);
        move(to, left);
        emit(Or, to, right);
    }
    void shiftLeft(Gp to, Gp from, int count) override { shift(4, to, from, count); }
    void shiftRight(Gp to, Gp from, int count) override { shift(5, to, from, count); }
    void lowBits(Gp to, Gp from, int count) override {
        shiftLeft(to, from, 64 - count);
        shiftRight(to, to, 64 - count);
    }
    void remainder(Gp to, Gp left, Gp right) override {
        // Dividing by 32 bits is several times faster on many processors.
        const Label isLarge = newLabel();
        const Label done = newLabel();
        move(Rax, left);
        combine(Temporary, left, right);
        shiftRight(Temporary, Temporary, 32);
        set(Rdx, 0);
        jumpIfNotEqual(Temporary, 0, isLarge);
        emit({0, false, 0xF7}, Gp{6}, right); // div
        jump(done);
        bind(isLarge);
        emit({0, true, 0xF7}, Gp{6}, right);
        bind(done);
        move(to, Rdx);
    }

    // ─── Doubles ───

    void add(Fp to, Fp left, Fp right) override { compute(AddDouble, to, to == right ? right : left, to == right ? left : right); }
    void multiply(Fp to, Fp left, Fp right) override {
        compute(MultiplyDouble, to, to == right ? right : left, to == right ? left : right);
    }
    void subtract(Fp to, Fp left, Fp right) override { compute(SubtractDouble, to, left, right); }
    void divide(Fp to, Fp left, Fp right) override { compute(DivideDouble, to, left, right); }
    void negate(Fp to, Fp from) override {
        set(Temporary, uint64_t{1} << 63);
        emit(MoveToDouble, Gp{Compared.number}, Temporary);
        compute(XorDouble, to, from, Compared);
    }
    void absolute(Fp to, Fp from) override {
        set(Temporary, ~(uint64_t{1} << 63));
        emit(MoveToDouble, Gp{Compared.number}, Temporary);
        compute(AndDouble, to, from, Compared);
    }
    void squareRoot(Fp to, Fp from) override { emit(SquareRootDouble, to, from); }
    void floor(Fp to, Fp from) override { round(to, from, 9); }
    void ceiling(Fp to, Fp from) override { round(to, from, 10); }
    void truncate(Fp to, Fp from) override { round(to, from, 11); }
    void minimum(Fp to, Fp first, Fp second) override { compute(MinimumDouble, to, second, first); }
    void maximum(Fp to, Fp first, Fp second) override { compute(MaximumDouble, to, second, first); }
    void toDouble(Fp to, Gp from) override {
        emit(XorDouble, to, to); // the conversion keeps the other half, which would make it wait for the old value
        emit(ToDouble, Gp{to.number}, from);
    }
    void toInteger(Gp to, Fp from, Label otherwise) override {
        emit(ToInteger, to, Gp{from.number});
        toDouble(Compared, to);
        compare(Compared, from);
        jumpIf(Comparison::NotEqual, otherwise);
    }
    // In this order, only the conditions with Not are true after comparing with NaN.
    void compare(Fp left, Fp right) override { emit(CompareDouble, right, left); }
    void jumpIf(Comparison comparison, Label target) override {
        switch (comparison) {
            case Comparison::Equal: {
                const Label isUnordered = newLabel();
                jumpIf(Condition::Unordered, isUnordered);
                jumpIf(Condition::Equal, target);
                bind(isUnordered);
                return;
            }
            case Comparison::NotEqual:
                jumpIf(Condition::Unordered, target);
                jumpIf(Condition::NotEqual, target);
                return;
            default: jumpIf(conditionFor(comparison), target);
        }
    }
    void setBooleanIf(Gp to, Comparison comparison) override {
        if (comparison == Comparison::Equal || comparison == Comparison::NotEqual) {
            const bool isEqual = comparison == Comparison::Equal;
            setIf(Temporary, isEqual ? Condition::Equal : Condition::NotEqual);
            setIf(Rax, isEqual ? Condition::Ordered : Condition::Unordered);
            emit(isEqual ? And : Or, Temporary, Rax);
        } else {
            setIf(Temporary, conditionFor(comparison));
        }
        setBoolean(to);
    }

    // ─── Values ───

    void unbox(Gp to, Gp value, ValueType type, Label otherwise) override {
        // If the type is right, only the address is left.
        unbox(to, value, type);
        emit(Test, NotAddress, to);
        jumpIf(Condition::NotEqual, otherwise);
    }
    void unbox(Gp to, Gp value, ValueType type) override {
        move(to, value);
        emit(Xor, to, Roles.null);
        emit({0, true, 0x83}, Gp{6}, to); // xor
        append(static_cast<uint8_t>(type));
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
        setIf(Temporary, Condition::NotAbove);
        setBoolean(to);
    }
    void setBooleanIfEqual(Gp to, Gp left, Gp right) override {
        emit(gay::native::Compare, left, right);
        setIf(Temporary, Condition::Equal);
        setBoolean(to);
    }

    // ─── Jumps and calls ───

    void jump(Label target) override {
        append(uint8_t{0xE9});
        appendDistance(target);
    }
    void jumpTo(Gp address) override { emit({0, false, 0xFF}, Gp{4}, address); }
    void jumpIfEqual(Gp left, Gp right, Label target) override { compareAndJump(left, right, Condition::Equal, target); }
    void jumpIfNotEqual(Gp left, Gp right, Label target) override { compareAndJump(left, right, Condition::NotEqual, target); }
    void jumpIfEqual(Gp left, uint16_t right, Label target) override { compareAndJump(left, right, Condition::Equal, target); }
    void jumpIfNotEqual(Gp left, uint16_t right, Label target) override {
        compareAndJump(left, right, Condition::NotEqual, target);
    }
    void jumpIfBelow(Gp left, Gp right, Label target) override { compareAndJump(left, right, Condition::Below, target); }
    void jumpIfNotBelow(Gp left, Gp right, Label target) override { compareAndJump(left, right, Condition::NotBelow, target); }
    void jumpIfBelow(Gp left, uint16_t right, Label target) override { compareAndJump(left, right, Condition::Below, target); }
    void addressOf(Gp to, Label label) override { emit(LoadAddress, to, label); }
    void callCpp(const void* function) override {
        set(Temporary, reinterpret_cast<uintptr_t>(function));
        emit({0, false, 0xFF}, Gp{2}, Temporary);
    }

    void beginEntry() override {
        for (const Gp reg : Saved) push(0x50, reg);
        add(Rsp, Rsp, -Padding);
        set(Roles.null, std::bit_cast<uint64_t>(Value()));
        set(NotAddress, 0xFFFF'0000'0000'0007);
    }
    void endEntry() override {
        add(Rsp, Rsp, Padding);
        for (size_t i = std::size(Saved); i-- > 0;) push(0x58, Saved[i]); // pop
        append(uint8_t{0xC3});                                            // ret
    }

protected:
    bool resolve(const Reference& reference, int64_t distance) override {
        // The processor counts from the end of the distance, which has 4 bytes.
        const auto bytes = static_cast<uint32_t>(distance - 4);
        for (size_t i = 0; i < sizeof bytes; i++) code_[reference.position + i] = static_cast<uint8_t>(bytes >> 8 * i);
        return true;
    }

private:
    static constexpr Gp Saved[] = {Rbp, Rbx, R12, R13, R14, NotAddress};
    static constexpr int Padding = 8; // so that the stack is aligned to 16 bytes, together with the return address

    // ─── Encoding ───

    // The byte in front of the opcode has the highest bits of the register numbers.
    void emitPrefix(uint8_t prefix, bool isWide, uint8_t reg, uint8_t index, uint8_t base, bool isNeeded = false) {
        if (prefix != 0) append(prefix);
        const int bits = isWide << 3 | reg >> 3 << 2 | index >> 3 << 1 | base >> 3;
        if (bits != 0 || isNeeded) append(static_cast<uint8_t>(0x40 | bits));
    }
    void emitOpcode(Opcode opcode) {
        if (opcode.bytes > 0xFFFF) append(static_cast<uint8_t>(opcode.bytes >> 16));
        if (opcode.bytes > 0xFF) append(static_cast<uint8_t>(opcode.bytes >> 8));
        append(static_cast<uint8_t>(opcode.bytes));
    }
    void appendOperands(int mode, uint8_t reg, uint8_t base) {
        append(static_cast<uint8_t>(mode << 6 | (reg & 7) << 3 | (base & 7)));
    }
    void appendDistance(Label label) {
        refer(label, 0);
        append(uint32_t{0});
    }

    // Both operands are registers.
    void emit(Opcode opcode, Gp reg, Gp other, bool isPrefixNeeded = false) {
        emitPrefix(opcode.prefix, opcode.isWide, reg.number, 0, other.number, isPrefixNeeded);
        emitOpcode(opcode);
        appendOperands(3, reg.number, other.number);
    }
    void emit(Opcode opcode, Fp reg, Fp other) { emit(opcode, Gp{reg.number}, Gp{other.number}); }
    void emit(Opcode opcode, Gp reg, Address address) {
        emitPrefix(opcode.prefix, opcode.isWide, reg.number, 0, address.base.number);
        emitOpcode(opcode);
        appendAddress(reg.number, address.base.number, address.offset, std::nullopt);
    }
    // The other operand is at base + index * 2^scale.
    void emit(Opcode opcode, Gp reg, Gp base, Gp index, int scale) {
        emitPrefix(opcode.prefix, opcode.isWide, reg.number, index.number, base.number);
        emitOpcode(opcode);
        appendAddress(reg.number, base.number, 0, static_cast<uint8_t>(scale << 6 | (index.number & 7) << 3));
    }
    void emit(Opcode opcode, Gp reg, Label label) {
        emitPrefix(opcode.prefix, opcode.isWide, reg.number, 0, 0);
        emitOpcode(opcode);
        appendOperands(0, reg.number, 5); // counted from the next instruction
        appendDistance(label);
    }
    void appendAddress(uint8_t reg, uint8_t base, int32_t offset, std::optional<uint8_t> index) {
        constexpr uint8_t HasIndex = 4;
        constexpr uint8_t NoIndex = 4 << 3;
        const bool isShort = offset >= -128 && offset < 128;
        const int mode = offset == 0 && (base & 7) != Rbp.number ? 0 : isShort ? 1 : 2;
        const bool needsByte = index || (base & 7) == Rsp.number;
        appendOperands(mode, reg, needsByte ? HasIndex : base);
        if (needsByte) append(static_cast<uint8_t>(index.value_or(NoIndex) | (base & 7)));
        if (mode == 1) append(static_cast<uint8_t>(offset));
        if (mode == 2) append(static_cast<uint32_t>(offset));
    }

    void push(uint8_t opcode, Gp reg) {
        emitPrefix(0, false, 0, 0, reg.number);
        append(static_cast<uint8_t>(opcode | (reg.number & 7)));
    }
    void shift(uint8_t direction, Gp to, Gp from, int count) {
        move(to, from);
        emit({0, true, 0xC1}, Gp{direction}, to);
        append(static_cast<uint8_t>(count));
    }
    // The mode 8 does not report that the result is inexact, and the rest of it is the direction.
    void round(Fp to, Fp from, uint8_t mode) {
        emit(RoundDouble, to, from);
        append(mode);
    }
    void compute(Opcode opcode, Fp to, Fp left, Fp right) {
        if (to == right && to != left) {
            move(Compared, right);
            right = Compared;
        }
        move(to, left);
        emit(opcode, to, right);
    }

    // ─── Conditions ───

    static Condition conditionFor(Comparison comparison) {
        switch (comparison) {
            case Comparison::Less: return Condition::Above; // the operands were swapped
            case Comparison::NotLess: return Condition::NotAbove;
            case Comparison::LessEqual: return Condition::NotBelow;
            case Comparison::NotLessEqual: return Condition::Below;
            case Comparison::Unordered: return Condition::Unordered;
            default: std::unreachable();
        }
    }
    void jumpIf(Condition condition, Label target) {
        append(uint8_t{0x0F});
        append(static_cast<uint8_t>(0x80 | std::to_underlying(condition)));
        appendDistance(target);
    }
    // 1 or 0
    void setIf(Gp to, Condition condition) {
        emit({0, false, 0x0F90u | std::to_underlying(condition)}, Gp{0}, to, true);
        emit({0, false, 0x0FB6}, to, to, true); // clears the other bytes
    }
    // From the 1 or 0 in Temporary
    void setBoolean(Gp to) {
        emitPrefix(0, true, to.number, Temporary.number, Roles.null.number);
        emitOpcode(LoadAddress);
        const auto index = static_cast<uint8_t>(3 << 6 | (Temporary.number & 7) << 3);
        appendAddress(to.number, Roles.null.number, static_cast<int32_t>(ValueType::Boolean), index);
    }
    void compare(Gp left, uint16_t right) {
        if (right == 0) {
            emit(Test, left, left);
        } else {
            emit({0, true, 0x81}, Gp{7}, left);
            append(uint32_t{right});
        }
    }
    // After this, 구라 and 보추 are not above, and everything else is above.
    void compareWithFalse(Gp value) {
        subtract(Temporary, value, Roles.null);
        compare(Temporary, 1);
    }
    void compareAndJump(Gp left, Gp right, Condition condition, Label target) {
        emit(gay::native::Compare, left, right);
        jumpIf(condition, target);
    }
    void compareAndJump(Gp left, uint16_t right, Condition condition, Label target) {
        compare(left, right);
        jumpIf(condition, target);
    }
};

}

std::unique_ptr<Assembler> createX64Assembler() {
    return std::make_unique<X64Assembler>();
}

}
