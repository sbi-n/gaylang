#include "native/function_compiler.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstddef>
#include <functional>
#include <utility>

namespace gay::native {

namespace {

// Calls visit(reg, isWritten) for the registers that machine code uses as numbers, in the order in which it does.
template <typename Visit>
void visitNumbers(const Instruction& instruction, Visit visit) {
    const auto [opcode, a, b, c] = instruction;
    switch (opcode) {
        case Opcode::Add:
        case Opcode::Subtract:
        case Opcode::Multiply:
        case Opcode::Divide:
        case Opcode::FloorDivide:
        case Opcode::Modulo:
        case Opcode::Minimum:
        case Opcode::Maximum:
            visit(b, false);
            visit(c, false);
            visit(a, true);
            break;
        case Opcode::Negate:
        case Opcode::Math:
        case Opcode::Move:
            visit(b, false);
            visit(a, true);
            break;
        case Opcode::Equal:
        case Opcode::Less:
        case Opcode::LessEqual:
            visit(b, false);
            visit(c, false);
            break;
        case Opcode::JumpIfEqual:
        case Opcode::JumpIfNotEqual:
        case Opcode::JumpIfLess:
        case Opcode::JumpIfNotLess:
        case Opcode::JumpIfLessEqual:
        case Opcode::JumpIfNotLessEqual:
            visit(a, false);
            visit(b, false);
            break;
        case Opcode::GetIndex:
        case Opcode::SetIndex:
        case Opcode::CursorKey:
        case Opcode::CursorValue: visit(c, false); break;
        case Opcode::NextCursor:
            visit(c, false);
            visit(a, true);
            break;
        case Opcode::Length:
        case Opcode::LoadConstant: visit(a, true); break;
        default: break;
    }
}

}

FunctionCompiler::FunctionCompiler(const LoadedFunction& function, const Helpers& helpers, const SharedCode& shared,
                                   const Layout& layout)
    : function_(function), code_(*function.code), helpers_(helpers), shared_(shared), layout_(layout), analysis_(function),
      asm_(createAssembler()), roles_(asm_->roles()), savedHomes_((Homes{1} << roles_.savedHomes) - 1) {
    for (size_t i = 0; i < analysis_.blockCount(); i++) blocks_.push_back(asm_->newLabel());
    for (size_t i = 0; i < code_.handlers.size(); i++) handlers_.push_back(asm_->newLabel());
    for (Label* label : {&prepared_, &body_, &missingArguments_, &tooDeep_, &failed_, &returned_}) {
        *label = asm_->newLabel();
    }
}

std::optional<FunctionCompiler::Result> FunctionCompiler::run() {
    if (analysis_.isTooLarge()) return std::nullopt;
    chooseHomes();
    findLoopHomes();
    emitPrologue();
    for (position_ = 0; position_ < code_.instructions.size(); position_++) {
        current_ = &code_.instructions[position_];
        if (const uint32_t block = analysis_.blockAt(position_); block != Analysis::NoBlock) beginBlock(block);
        if (!isReachable_) continue;
        emit();
        analysis_.apply(*current_, facts_);
        if (std::exchange(isSlowPathOpen_, false)) {
            slowPaths_.back().needed = cached_;
            asm_->bind(slowPaths_.back().done);
        }
    }
    emitMissingArguments();
    for (const auto& emitDetour : detours_) emitDetour();
    for (const SlowPath& path : slowPaths_) emitSlowPath(path);
    emitHandlers();
    emitExits();
    if (!asm_->finish()) return std::nullopt;

    Result result{asm_->code(), asm_->offsetOf(body_), {}};
    for (const Label handler : handlers_) result.handlers.push_back(asm_->offsetOf(handler));
    return result;
}

// ─── Homes ─────────────────────────────────────────────────

void FunctionCompiler::chooseHomes() {
    // Code in a loop most likely runs several times as often as the code around it.
    constexpr double LoopFactor = 8;
    constexpr uint32_t MaxDepth = 8;
    std::vector<double> uses(code_.registerCount);
    for (uint32_t i = 0; i < code_.instructions.size(); i++) {
        const double weight = std::pow(LoopFactor, std::min(analysis_.depthAt(i), MaxDepth));
        visitNumbers(code_.instructions[i], [&](uint16_t reg, bool) { uses[reg] += weight; });
    }

    for (uint32_t reg = 0; reg < code_.registerCount; reg++) {
        if (uses[reg] >= 2) residents_.push_back(static_cast<uint16_t>(reg));
    }
    // The first homes also survive calls to C++.
    std::ranges::stable_sort(residents_, std::greater(), [&](uint16_t reg) { return uses[reg]; });
    if (residents_.size() > roles_.homes.size()) residents_.resize(roles_.homes.size());
    homes_.assign(code_.registerCount, -1);
    for (size_t i = 0; i < residents_.size(); i++) homes_[residents_[i]] = static_cast<int8_t>(i);
}

// A loop starts with the numbers in their homes that it reads before it changes them.
void FunctionCompiler::findLoopHomes() {
    homesAt_.assign(analysis_.blockCount(), ~Homes{0});
    startsLoop_.assign(analysis_.blockCount(), false);
    for (const auto& [begin, end] : analysis_.loops()) {
        Homes seen = 0;
        Homes read = 0;
        for (uint32_t i = begin; i < end; i++) {
            const Instruction& instruction = code_.instructions[i];
            visitNumbers(instruction, [&](uint16_t reg, bool isWritten) {
                if (!isWritten) read |= homeBit(reg) & ~seen;
                seen |= homeBit(reg);
            });
            if (writesA(instruction.opcode)) seen |= homeBit(instruction.a);
        }
        const uint32_t block = analysis_.blockAt(begin);
        homesAt_[block] = read;
        startsLoop_[block] = true;
    }
    for (const ErrorHandler& handler : code_.handlers) {
        const uint32_t block = analysis_.blockAt(handler.target);
        if (!startsLoop_[block]) homesAt_[block] = 0;
    }
}

void FunctionCompiler::beginBlock(uint32_t block) {
    if (isReachable_) prepareEdge(block); // from the instruction before
    asm_->bind(blocks_[block]);
    isReachable_ = analysis_.isReachable(block);
    if (!isReachable_) return;
    cached_ = homesAt_[block];
    const auto facts = analysis_.factsAt(block);
    facts_.assign(facts.begin(), facts.end());
    room_.assign(code_.registerCount, 0);
}

void FunctionCompiler::prepareEdge(uint32_t block) {
    if (startsLoop_[block]) {
        loadHomes(homesAt_[block] & ~cached_);
    } else {
        homesAt_[block] &= cached_;
    }
}

// ─── Registers ─────────────────────────────────────────────

void FunctionCompiler::loadHomes(Homes homes) {
    cached_ |= homes;
    for (; homes != 0; homes &= homes - 1) {
        const int home = std::countr_zero(homes);
        asm_->load(roles_.homes[home], at(residents_[home]));
    }
}

Fp FunctionCompiler::read(uint16_t reg, Fp scratch) {
    if (!hasHome(reg)) {
        asm_->load(scratch, at(reg));
        return scratch;
    }
    loadHomes(homeBit(reg) & ~cached_);
    return roles_.homes[homes_[reg]];
}

void FunctionCompiler::write(uint16_t reg, Fp value) {
    asm_->store(value, at(reg));
    if (hasHome(reg)) asm_->move(roles_.homes[homes_[reg]], value);
    cached_ |= homeBit(reg);
}

void FunctionCompiler::write(uint16_t reg, Gp value) {
    asm_->store(value, at(reg));
    cached_ &= ~homeBit(reg);
}

void FunctionCompiler::copy(Address from, uint16_t reg) {
    if (hasHome(reg)) {
        const Fp home = target(reg, {});
        asm_->load(home, from);
        write(reg, home);
    } else {
        asm_->load(roles_.free.back(), from);
        write(reg, roles_.free.back());
    }
}

void FunctionCompiler::copyElement(Gp base, Gp index, uint16_t reg) {
    if (hasHome(reg)) {
        const Fp home = target(reg, {});
        asm_->loadElement(home, base, index);
        write(reg, home);
    } else {
        asm_->loadElement(roles_.free.back(), base, index);
        write(reg, roles_.free.back());
    }
}

void FunctionCompiler::copyTo(uint16_t reg, Address to) {
    if (isCached(reg)) {
        asm_->store(read(reg, {}), to);
    } else {
        asm_->load(roles_.free.back(), at(reg));
        asm_->store(roles_.free.back(), to);
    }
}

// ─── Calls ─────────────────────────────────────────────────

// Expects the arguments in the first registers and their number in argumentCount.
void FunctionCompiler::emitPrologue() {
    const auto& [limit, end, spare, spare2, spare3, spare4] = roles_.free;
    asm_->load(limit, {roles_.state, offsetof(ExecutionState, lastFrame)});
    asm_->jumpIfBelow(limit, roles_.frame, tooDeep_);
    asm_->load(limit, {roles_.state, offsetof(ExecutionState, stackEnd)});
    asm_->add(end, roles_.values, static_cast<int32_t>(function_.initialRegisters.size()) * ValueSize);
    asm_->jumpIfBelow(limit, end, tooDeep_);
    if (code_.parameterCount > 0) {
        asm_->jumpIfBelow(roles_.argumentCount, static_cast<uint16_t>(code_.parameterCount), missingArguments_);
    }
    asm_->bind(prepared_);

    constexpr uint32_t MaxInline = 64;
    uint32_t reg = code_.parameterCount;
    if (code_.registerCount - reg > MaxInline) {
        callHelper(helpers_.prepareRegisters);
        reg = code_.registerCount;
    }
    while (reg < code_.registerCount) {
        const Value initial = function_.initialRegisters[reg];
        if (!initial.isNull()) {
            asm_->set(spare, initial);
            asm_->store(spare, at(reg++));
        } else if (reg + 1 < code_.registerCount && function_.initialRegisters[reg + 1].isNull()) {
            asm_->storePair(roles_.null, roles_.null, at(reg));
            reg += 2;
        } else {
            asm_->store(roles_.null, at(reg++));
        }
    }
    asm_->bind(body_);
}

void FunctionCompiler::emitMissingArguments() {
    asm_->bind(missingArguments_);
    for (uint32_t i = code_.parameterCount; i-- > 0;) {
        asm_->store(roles_.null, at(i));
        asm_->jumpIfEqual(roles_.argumentCount, static_cast<uint16_t>(i), prepared_);
    }
}

void FunctionCompiler::emitCall() {
    const Instruction& call = *current_;
    const uint32_t* const list = &code_.operands[call.d()];
    const uint32_t count = list[1];
    const auto& [callee, code, native, next, spare, spare2] = roles_.free;
    const Label resume = asm_->newLabel();
    const Label other = asm_->newLabel();
    // The frame remembers where to go on.
    const auto leave = [&] {
        asm_->setAddress(next, &call + 1);
        asm_->addressOf(native, resume);
        static_assert(offsetof(Frame, native) == offsetof(Frame, next) + sizeof(void*));
        asm_->storePair(next, native, {roles_.frame, offsetof(Frame, next)});
    };

    if (call.opcode == Opcode::Call && count <= SpareValues) {
        asm_->load(callee, at(list[0]));
        asm_->unbox(callee, callee, ValueType::Function, other);
        asm_->load8(code, {callee, offsetof(Object, kind)});
        asm_->jumpIfNotEqual(code, std::to_underlying(ObjectKind::Closure), other);
        asm_->load(code, {callee, layout_.function});
        asm_->load(code, {code, offsetof(LoadedFunction, nativeEntry)});
        asm_->jumpIfEqual(code, uint16_t{0}, other);
        for (uint32_t i = 0; i < count; i++) {
            copyTo(static_cast<uint16_t>(list[2 + i]), at(code_.registerCount + i));
        }
        leave();
        asm_->add(roles_.values, roles_.values, static_cast<int32_t>(code_.registerCount) * ValueSize);
        static_assert(offsetof(Frame, registers) == offsetof(Frame, closure) + sizeof(void*));
        asm_->storePair(callee, roles_.values, {roles_.frame, FrameSize + int32_t{offsetof(Frame, closure)}});
        asm_->add(roles_.frame, roles_.frame, FrameSize);
        asm_->set(roles_.argumentCount, count);
        asm_->jumpTo(code);
    }

    // Everything but a function with machine code
    asm_->bind(other);
    leave();
    callHelper(call.opcode == Opcode::Call ? helpers_.call : helpers_.callDynamic, &call);
    asm_->jumpIfEqual(roles_.result, uint16_t{0}, failed_);
    asm_->load(roles_.frame, {roles_.state, offsetof(ExecutionState, top)});
    asm_->load(roles_.values, {roles_.frame, offsetof(Frame, registers)});
    asm_->load(roles_.freeDoubles[0], {roles_.state, offsetof(ExecutionState, returned)});
    asm_->jumpTo(roles_.result);

    asm_->bind(resume);
    asm_->load(roles_.values, {roles_.frame, offsetof(Frame, registers)});
    cached_ = 0;
    write(call.a, roles_.freeDoubles[0]);
}

void FunctionCompiler::emitReturn() {
    const Gp caller = roles_.free[0];
    const Fp result = roles_.freeDoubles[0];
    if (isCached(current_->a)) {
        asm_->move(result, read(current_->a, {}));
    } else {
        asm_->load(result, at(current_->a));
    }
    asm_->load(caller, {roles_.frame, int32_t{offsetof(Frame, native)} - FrameSize});
    asm_->add(roles_.frame, roles_.frame, -FrameSize);
    asm_->jumpIfEqual(caller, uint16_t{0}, returned_);
    asm_->jumpTo(caller);
}

// ─── Rare cases ────────────────────────────────────────────

void FunctionCompiler::perform(const Instruction& instruction) {
    callHelper(helpers_.perform[std::to_underlying(instruction.opcode)], &instruction);
    asm_->jumpIfEqual(roles_.result, static_cast<uint16_t>(Outcome::Failed), failed_);
}

void FunctionCompiler::performCurrent() {
    perform(*current_);
    cached_ &= savedHomes_;
    if (writesA(current_->opcode)) cached_ &= ~homeBit(current_->a);
}

Label FunctionCompiler::slow() {
    if (!std::exchange(isSlowPathOpen_, true)) {
        SlowPath& path = slowPaths_.emplace_back(current_, asm_->newLabel(), asm_->newLabel(), cached_, Homes{0});
        if (writesA(current_->opcode)) path.kept &= ~homeBit(current_->a);
        if (isJump(current_->opcode)) path.target = blocks_[targetBlock()];
    }
    return slowPaths_.back().entry;
}

void FunctionCompiler::failUnlessNumber(Fp value) {
    asm_->compare(value, value);
    asm_->jumpIf(Comparison::Unordered, slow());
}

void FunctionCompiler::emitSlowPath(const SlowPath& path) {
    asm_->bind(path.entry);
    perform(*path.instruction);
    loadHomes(path.needed & ~(path.kept & savedHomes_));
    if (path.target) asm_->jumpIfEqual(roles_.result, static_cast<uint16_t>(Outcome::Jumped), *path.target);
    asm_->jump(path.done);
}

void FunctionCompiler::emitHandlers() {
    for (size_t i = 0; i < handlers_.size(); i++) {
        const uint32_t block = analysis_.blockAt(code_.handlers[i].target);
        asm_->bind(handlers_[i]);
        cached_ = 0;
        prepareEdge(block);
        asm_->jump(blocks_[block]);
    }
}

void FunctionCompiler::emitExits() {
    const Gp address = roles_.free[0];
    asm_->bind(tooDeep_);
    callHelper(helpers_.failCall);
    asm_->bind(failed_);
    asm_->setAddress(address, shared_.failed);
    asm_->jumpTo(address);
    asm_->bind(returned_);
    asm_->setAddress(address, shared_.returned);
    asm_->jumpTo(address);
}

// ─── Instructions ──────────────────────────────────────────

void FunctionCompiler::emit() {
    const auto [opcode, a, b, c] = *current_;
    const Gp first = roles_.free[0];
    switch (opcode) {
        case Opcode::LoadNull: write(a, roles_.null); break;
        case Opcode::LoadBoolean:
        case Opcode::LoadConstant: emitConstant(); break;
        case Opcode::Move:
            if (isCached(b)) {
                write(a, read(b, {}));
            } else {
                copy(at(b), a);
            }
            break;

        case Opcode::GetGlobal: copy({roles_.globals, current_->d() * ValueSize}, a); break;
        case Opcode::SetGlobal: copyTo(a, {roles_.globals, current_->d() * ValueSize}); break;
        case Opcode::GetCapture:
            asm_->load(first, {roles_.frame, offsetof(Frame, closure)});
            copy({first, layout_.captures + current_->d() * ValueSize}, a);
            break;
        case Opcode::GetCaptureOf:
            asm_->load(first, at(b));
            asm_->unbox(first, first, ValueType::Function);
            copy({first, layout_.captures + c * ValueSize}, a);
            break;
        case Opcode::GetBox:
            asm_->load(first, at(b));
            asm_->unbox(first, first, ValueType::Box);
            copy({first, layout_.content}, a);
            break;
        case Opcode::SetBox:
            asm_->load(first, at(a));
            asm_->unbox(first, first, ValueType::Box);
            copyTo(b, {first, layout_.content});
            break;

        case Opcode::Add:
        case Opcode::Subtract:
        case Opcode::Multiply:
        case Opcode::Divide:
        case Opcode::FloorDivide: emitArithmetic(); break;
        case Opcode::Modulo: emitModulo(); break;
        case Opcode::Minimum:
        case Opcode::Maximum: emitChoice(); break;
        case Opcode::Math: emitMath(); break;
        case Opcode::Negate: emitNegate(); break;
        case Opcode::Not:
            asm_->load(first, at(b));
            asm_->setBooleanIfFalse(first, first);
            write(a, first);
            break;
        case Opcode::Equal: emitEqual(); break;
        case Opcode::Less: emitComparison(Comparison::Less); break;
        case Opcode::LessEqual: emitComparison(Comparison::LessEqual); break;
        case Opcode::Length: emitLength(); break;

        case Opcode::GetField:
        case Opcode::FindMethod: emitGetField(); break;
        case Opcode::SetField: emitSetField(); break;
        case Opcode::AddField: emitAddField(); break;
        case Opcode::GetIndex: emitGetIndex(); break;
        case Opcode::SetIndex: emitSetIndex(); break;
        case Opcode::NextCursor: emitNextCursor(); break;
        case Opcode::CursorKey: emitCursorKey(); break;
        case Opcode::CursorValue: emitCursorValue(); break;

        case Opcode::GetSlot: copy({object(b, ValueType::Instance, first), layout_.fields + c * ValueSize}, a); break;
        case Opcode::SetSlot: copyTo(b, {object(a, ValueType::Instance, first), layout_.fields + c * ValueSize}); break;
        case Opcode::GetMethod:
            asm_->load(first, {object(b, ValueType::Instance, first), layout_.type});
            asm_->load(first, {first, layout_.methods});
            copy({first, c * ValueSize}, a);
            break;

        case Opcode::Guard: emitGuard(); break;
        case Opcode::RequireValue:
            if (!canBe(a, ValueType::Null)) break;
            asm_->load(first, at(a));
            asm_->jumpIfEqual(first, roles_.null, slow());
            break;
        case Opcode::CheckStop:
            asm_->load(first, {roles_.state, offsetof(ExecutionState, stackEnd)});
            asm_->jumpIfEqual(first, uint16_t{0}, slow());
            break;

        case Opcode::Call:
        case Opcode::CallDynamic: emitCall(); break;
        case Opcode::Return:
            emitReturn();
            isReachable_ = false;
            break;

        case Opcode::Jump:
        case Opcode::JumpIfTrue:
        case Opcode::JumpIfFalse:
        case Opcode::JumpIfEqual:
        case Opcode::JumpIfNotEqual:
        case Opcode::JumpIfLess:
        case Opcode::JumpIfNotLess:
        case Opcode::JumpIfLessEqual:
        case Opcode::JumpIfNotLessEqual: emitJump(); break;

        // Most of the time goes into other things than running the instruction itself.
        case Opcode::NewBox:
        case Opcode::NewClosure:
        case Opcode::Power:
        case Opcode::Concat:
        case Opcode::NewTable:
        case Opcode::AppendItems:
        case Opcode::NewObject:
        case Opcode::GetMember:
        case Opcode::SetMember:
        case Opcode::IsInstance: performCurrent(); break;
        case Opcode::Error:
        case Opcode::Rethrow:
            performCurrent(); // always fails
            isReachable_ = false;
            break;
    }

    if (writesA(opcode)) room_[a] = 0;
    if (opcode == Opcode::NewTable) room_[a] = std::min<size_t>(b, Table::MaxUnhashedEntries);
}

void FunctionCompiler::emitConstant() {
    const auto d = current_->d();
    const Value constant = current_->opcode == Opcode::LoadBoolean ? Value(d != 0) : function_.constants[d];
    if (constant.isNumber() && hasHome(current_->a)) {
        const Fp home = target(current_->a, {});
        asm_->set(home, constant);
        write(current_->a, home);
    } else {
        asm_->set(roles_.free[0], constant);
        write(current_->a, roles_.free[0]);
    }
}

void FunctionCompiler::emitJump() {
    switch (current_->opcode) {
        case Opcode::JumpIfTrue: emitJumpIfTrue(true); break;
        case Opcode::JumpIfFalse: emitJumpIfTrue(false); break;
        case Opcode::JumpIfEqual: emitJumpIfEqual(true); break;
        case Opcode::JumpIfNotEqual: emitJumpIfEqual(false); break;
        case Opcode::JumpIfLess: emitCompareAndJump(Comparison::Less); break;
        case Opcode::JumpIfNotLess: emitCompareAndJump(Comparison::NotLess); break;
        case Opcode::JumpIfLessEqual: emitCompareAndJump(Comparison::LessEqual); break;
        case Opcode::JumpIfNotLessEqual: emitCompareAndJump(Comparison::NotLessEqual); break;
        default:
            prepareEdge(targetBlock());
            asm_->jump(blocks_[targetBlock()]);
            isReachable_ = false;
    }
}

}
