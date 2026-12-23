#include "native/function_compiler.h"

#include <bit>
#include <cmath>

// Computing and comparing
namespace gay::native {

// ─── Numbers ───────────────────────────────────────────────

void FunctionCompiler::emitArithmetic() {
    const auto [opcode, a, b, c] = *current_;
    const Fp left = read(b, roles_.freeDoubles[0]);
    const Fp right = read(c, roles_.freeDoubles[1]);
    const Fp result = target(a, roles_.freeDoubles[2]);
    switch (opcode) {
        case Opcode::Add: asm_->add(result, left, right); break;
        case Opcode::Subtract: asm_->subtract(result, left, right); break;
        case Opcode::Multiply: asm_->multiply(result, left, right); break;
        default: asm_->divide(result, left, right); break;
    }
    if (opcode == Opcode::FloorDivide) asm_->floor(result, result);
    if (!isNumber(b) || !isNumber(c)) failUnlessNumber(result);
    write(a, result);
}

std::optional<uint64_t> FunctionCompiler::wholeConstant(uint16_t reg) const {
    constexpr double Limit = 9007199254740992; // 2^53
    const Value constant = function_.initialRegisters[reg];
    if (facts_[reg].isChanged || !constant.isNumber()) return std::nullopt;
    const double number = constant.number();
    if (!(number >= 0 && number < Limit) || std::floor(number) != number || std::signbit(number)) return std::nullopt;
    return static_cast<uint64_t>(number);
}

// Only for whole numbers from 1 to 2^53. The result for 0 needs its sign.
void FunctionCompiler::emitModulo() {
    const auto [opcode, a, b, c] = *current_;
    const auto& [dividend, divisor, large, spare, spare2, spare3] = roles_.free;
    const std::optional<uint64_t> constant = wholeConstant(c);
    if (constant == 0) return performCurrent();

    constexpr int ExactBits = 53;
    asm_->toInteger(dividend, read(b, roles_.freeDoubles[0]), slow());
    if (constant) {
        asm_->shiftRight(large, dividend, ExactBits);
    } else {
        asm_->toInteger(divisor, read(c, roles_.freeDoubles[1]), slow());
        asm_->jumpIfEqual(divisor, uint16_t{0}, slow());
        asm_->combine(large, dividend, divisor);
        asm_->shiftRight(large, large, ExactBits);
    }
    asm_->jumpIfNotEqual(large, uint16_t{0}, slow()); // also if one is negative
    asm_->jumpIfEqual(dividend, uint16_t{0}, slow());

    if (constant && *constant > 1 && std::has_single_bit(*constant)) {
        asm_->lowBits(dividend, dividend, std::countr_zero(*constant));
    } else {
        if (constant) asm_->set(divisor, *constant);
        asm_->remainder(dividend, dividend, divisor);
    }
    const Fp result = target(a, roles_.freeDoubles[2]);
    asm_->toDouble(result, dividend);
    write(a, result);
}

void FunctionCompiler::emitNegate() {
    const auto [opcode, a, b, c] = *current_;
    const Fp operand = read(b, roles_.freeDoubles[0]);
    const Fp result = target(a, roles_.freeDoubles[2]);
    if (!isNumber(b)) failUnlessNumber(operand);
    asm_->negate(result, operand);
    write(a, result);
}

void FunctionCompiler::emitChoice() {
    const auto [opcode, a, b, c] = *current_;
    const Fp first = read(b, roles_.freeDoubles[0]);
    const Fp second = read(c, roles_.freeDoubles[1]);
    const Fp result = target(a, roles_.freeDoubles[2]);
    asm_->compare(first, second);
    asm_->jumpIf(Comparison::Unordered, slow());
    if (opcode == Opcode::Minimum) {
        asm_->minimum(result, first, second);
    } else {
        asm_->maximum(result, first, second);
    }
    write(a, result);
}

void FunctionCompiler::emitMath() {
    const auto [opcode, a, b, c] = *current_;
    const NumberFunction function = numberFunctions()[c];
    const Fp operand = read(b, roles_.freeDoubles[0]);
    if (!isNumber(b)) failUnlessNumber(operand);

    using Emit = void (Assembler::*)(Fp, Fp);
    constexpr std::pair<NumberFunction, Emit> Known[] = {
        {std::floor, &Assembler::floor},   {std::ceil, &Assembler::ceiling},    {std::trunc, &Assembler::truncate},
        {std::fabs, &Assembler::absolute}, {std::sqrt, &Assembler::squareRoot},
    };
    for (const auto& [known, emit] : Known) {
        if (known != function) continue;
        const Fp result = target(a, roles_.freeDoubles[2]);
        ((*asm_).*emit)(result, operand);
        return write(a, result);
    }
    // The first double is where C++ functions get a number and return one.
    asm_->move(roles_.freeDoubles[0], operand);
    asm_->callCpp(reinterpret_cast<const void*>(function));
    cached_ &= savedHomes_;
    write(a, roles_.freeDoubles[0]);
}

void FunctionCompiler::emitComparison(Comparison comparison) {
    const auto [opcode, a, b, c] = *current_;
    asm_->compare(read(b, roles_.freeDoubles[0]), read(c, roles_.freeDoubles[1]));
    if (!isNumber(b) || !isNumber(c)) asm_->jumpIf(Comparison::Unordered, slow());
    asm_->setBooleanIf(roles_.free[0], comparison);
    write(a, roles_.free[0]);
}

void FunctionCompiler::emitCompareAndJump(Comparison comparison) {
    const auto [opcode, a, b, c] = *current_;
    const Fp left = read(a, roles_.freeDoubles[0]);
    const Fp right = read(b, roles_.freeDoubles[1]);
    prepareEdge(targetBlock());
    asm_->compare(left, right);
    if (!isNumber(a) || !isNumber(b)) asm_->jumpIf(Comparison::Unordered, slow());
    asm_->jumpIf(comparison, blocks_[targetBlock()]);
}

// ─── Any values ────────────────────────────────────────────

void FunctionCompiler::branchOnEqual(uint16_t left, uint16_t right, Label equal, Label different) {
    const auto& [first, second, firstText, secondText, isInterned, spare] = roles_.free;
    asm_->load(first, at(left));
    asm_->load(second, at(right));
    asm_->jumpIfEqual(first, second, equal);
    if (canBe(left, ValueType::String) && canBe(right, ValueType::String)) {
        asm_->unbox(firstText, first, ValueType::String, different);
        asm_->unbox(secondText, second, ValueType::String, different);
        // Different strings from the source never have the same text.
        for (const Gp text : {firstText, secondText}) {
            asm_->load8(isInterned, {text, layout_.interned});
            asm_->jumpIfEqual(isInterned, uint16_t{0}, slow());
        }
    }
    asm_->jump(different);
}

void FunctionCompiler::emitEqual() {
    const auto [opcode, a, b, c] = *current_;
    // Everything but two numbers is unordered.
    if (canBe(b, ValueType::Number) && canBe(c, ValueType::Number)) return emitComparison(Comparison::Equal);

    const auto& [result, other, spare, spare2, spare3, spare4] = roles_.free;
    if (canBe(b, ValueType::String) && canBe(c, ValueType::String)) {
        const Label equal = asm_->newLabel();
        const Label different = asm_->newLabel();
        const Label end = asm_->newLabel();
        branchOnEqual(b, c, equal, different);
        asm_->bind(equal);
        asm_->set(result, Value(true));
        asm_->jump(end);
        asm_->bind(different);
        asm_->set(result, Value(false));
        asm_->bind(end);
    } else {
        asm_->load(result, at(b));
        asm_->load(other, at(c));
        asm_->setBooleanIfEqual(result, result, other);
    }
    write(a, result);
}

void FunctionCompiler::emitJumpIfEqual(bool wanted) {
    const auto [opcode, a, b, c] = *current_;
    if (canBe(a, ValueType::Number) && canBe(b, ValueType::Number)) {
        return emitCompareAndJump(wanted ? Comparison::Equal : Comparison::NotEqual);
    }
    prepareEdge(targetBlock());
    const Label target = blocks_[targetBlock()];
    const Label next = asm_->newLabel();
    branchOnEqual(a, b, wanted ? target : next, wanted ? next : target);
    asm_->bind(next);
}

void FunctionCompiler::emitJumpIfTrue(bool wanted) {
    const Gp value = roles_.free[0];
    prepareEdge(targetBlock());
    asm_->load(value, at(current_->a));
    if (wanted) {
        asm_->jumpIfTrue(value, blocks_[targetBlock()]);
    } else {
        asm_->jumpIfFalse(value, blocks_[targetBlock()]);
    }
}

// Checks for one of the accepted types here, and leaves the others to the slow path.
void FunctionCompiler::emitGuard() {
    const uint16_t reg = current_->a;
    const Kinds accepted = Analysis::acceptedKinds(code_.guards[current_->d()]);
    if ((facts_[reg].kinds & ~accepted) == 0) return;
    if (accepted & Number) return failUnlessNumber(read(reg, roles_.freeDoubles[0]));
    for (const ValueType type : {ValueType::Table, ValueType::String, ValueType::Function, ValueType::Buffer}) {
        if (!(accepted & only(type))) continue;
        object(reg, type, roles_.free[0]);
        return;
    }
    performCurrent();
}

}
