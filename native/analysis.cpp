#include "native/analysis.h"

#include <algorithm>
#include <map>

namespace gay::native {

bool writesA(Opcode opcode) {
    switch (opcode) {
        case Opcode::SetGlobal:
        case Opcode::SetBox:
        case Opcode::AppendItems:
        case Opcode::SetField:
        case Opcode::AddField:
        case Opcode::SetIndex:
        case Opcode::SetSlot:
        case Opcode::SetMember:
        case Opcode::Guard:
        case Opcode::RequireValue:
        case Opcode::CheckStop: return false;
        default: return opcode < Opcode::Jump;
    }
}

bool isJump(Opcode opcode) {
    return opcode >= Opcode::Jump && opcode <= Opcode::JumpIfNotLessEqual;
}

uint32_t targetOf(const Instruction& jump, uint32_t position) {
    const int32_t distance = comparesRegisters(jump.opcode) ? jump.signedC() : jump.d();
    return static_cast<uint32_t>(static_cast<int64_t>(position) + 1 + distance);
}

Analysis::Analysis(const LoadedFunction& function)
    : function_(function), code_(*function.code), registerCount_(code_.registerCount) {
    findBlocks();
    findLoops();
    constexpr size_t MaxFacts = 1 << 23;
    isTooLarge_ = blocks_.size() * registerCount_ > MaxFacts;
    if (!isTooLarge_) findFacts();
}

void Analysis::findBlocks() {
    const auto size = static_cast<uint32_t>(code_.instructions.size());
    std::vector<bool> isStart(size + 1);
    isStart[0] = true;
    for (uint32_t i = 0; i < size; i++) {
        const Opcode opcode = code_.instructions[i].opcode;
        if (isJump(opcode)) isStart[targetOf(code_.instructions[i], i)] = true;
        if (opcode >= Opcode::Jump) isStart[i + 1] = true;
    }
    for (const ErrorHandler& handler : code_.handlers) isStart[handler.target] = true;

    blockAt_.assign(size, NoBlock);
    for (uint32_t i = 0; i < size; i++) {
        if (!isStart[i]) continue;
        if (!blocks_.empty()) blocks_.back().end = i;
        blockAt_[i] = static_cast<uint32_t>(blocks_.size());
        blocks_.push_back({i, size});
    }
}

// Every jump back makes a loop. Several of them to the same place belong to one.
void Analysis::findLoops() {
    std::map<uint32_t, uint32_t> ends;
    for (uint32_t i = 0; i < code_.instructions.size(); i++) {
        if (!isJump(code_.instructions[i].opcode)) continue;
        const uint32_t target = targetOf(code_.instructions[i], i);
        if (target <= i) ends[target] = i + 1;
    }
    std::vector<int32_t> changes(code_.instructions.size() + 1);
    for (const auto& [begin, end] : ends) {
        loops_.push_back({begin, end});
        changes[begin]++;
        changes[end]--;
    }
    int32_t depth = 0;
    for (size_t i = 0; i < code_.instructions.size(); i++) depths_.push_back(static_cast<uint32_t>(depth += changes[i]));
}

bool Analysis::enter(uint32_t block, std::span<const Fact> facts) {
    bool changed = !std::exchange(blocks_[block].isReachable, true);
    Fact* const known = &facts_[block * registerCount_];
    for (size_t reg = 0; reg < registerCount_; reg++) {
        const Kinds kinds = known[reg].kinds | facts[reg].kinds;
        const bool isChanged = known[reg].isChanged || facts[reg].isChanged;
        changed |= kinds != known[reg].kinds || isChanged != known[reg].isChanged;
        known[reg] = {kinds, isChanged};
    }
    return changed;
}

void Analysis::findFacts() {
    facts_.resize(blocks_.size() * registerCount_);
    std::vector<Fact> facts(registerCount_, Fact{AnyKind, true});
    for (size_t reg = code_.parameterCount; reg < registerCount_; reg++) {
        facts[reg] = {only(function_.initialRegisters[reg].type())};
    }
    enter(0, facts);
    // Any of the instructions can have run before an error.
    for (const Instruction& instruction : code_.instructions) {
        if (writesA(instruction.opcode)) facts[instruction.a] = {AnyKind, true};
    }
    for (const ErrorHandler& handler : code_.handlers) facts[handler.errorRegister] = {AnyKind, true};
    for (const ErrorHandler& handler : code_.handlers) enter(blockAt_[handler.target], facts);

    for (bool changed = true; changed;) {
        changed = false;
        for (uint32_t block = 0; block < blocks_.size(); block++) {
            const auto [begin, end, isReachable] = blocks_[block];
            if (!isReachable) continue;
            std::ranges::copy(factsAt(block), facts.begin());
            for (uint32_t i = begin; i < end; i++) apply(code_.instructions[i], facts);

            const Instruction& last = code_.instructions[end - 1];
            const bool canFallThrough = last.opcode != Opcode::Jump && last.opcode < Opcode::Return;
            if (isJump(last.opcode)) {
                const uint32_t target = blockAt_[targetOf(last, end - 1)];
                changed |= enter(target, facts) && target <= block; // later blocks still come in this round
            }
            if (canFallThrough) enter(block + 1, facts);
        }
    }
}

Kinds Analysis::acceptedKinds(const TypeGuard& guard) {
    Kinds kinds = 0;
    if (guard.allowsNull) kinds |= only(ValueType::Null);
    if (guard.allowsNumber) kinds |= Number;
    if (guard.allowsString) kinds |= only(ValueType::String);
    if (guard.allowsTable) kinds |= only(ValueType::Table);
    if (guard.allowsFunction) kinds |= only(ValueType::Function);
    if (guard.allowsBuffer) kinds |= only(ValueType::Buffer);
    return kinds;
}

void Analysis::apply(const Instruction& instruction, std::span<Fact> facts) const {
    const auto [opcode, a, b, c] = instruction;
    const auto isNumber = [&](uint16_t reg) { return facts[reg].kinds == Number; };
    // What an instruction finds out about an operand. Otherwise there was an error.
    const auto prove = [&](uint16_t reg, Kinds kinds) { facts[reg].kinds = kinds; };
    const auto proveNumbers = [&](uint16_t left, uint16_t right) {
        prove(left, Number);
        prove(right, Number);
    };
    Kinds result = AnyKind;
    switch (opcode) {
        case Opcode::LoadNull: result = only(ValueType::Null); break;
        case Opcode::LoadConstant: result = only(function_.constants[instruction.d()].type()); break;
        case Opcode::Move: result = facts[b].kinds; break;
        case Opcode::NewBox: result = only(ValueType::Box); break;
        case Opcode::NewClosure: result = only(ValueType::Function); break;
        case Opcode::Add: result = isNumber(b) && isNumber(c) ? Number : Number | only(ValueType::String); break;
        case Opcode::Subtract:
        case Opcode::Multiply:
        case Opcode::Divide:
        case Opcode::FloorDivide:
        case Opcode::Modulo:
        case Opcode::Power:
        case Opcode::Minimum:
        case Opcode::Maximum:
            proveNumbers(b, c);
            result = Number;
            break;
        case Opcode::Negate:
        case Opcode::Math:
            prove(b, Number);
            result = Number;
            break;
        case Opcode::Less:
        case Opcode::LessEqual:
            if (isNumber(b) || isNumber(c)) proveNumbers(b, c);
            result = only(ValueType::Boolean);
            break;
        case Opcode::LoadBoolean:
        case Opcode::Not:
        case Opcode::Equal:
        case Opcode::IsInstance: result = only(ValueType::Boolean); break;
        case Opcode::Concat: result = only(ValueType::String); break;
        case Opcode::Length: result = Number; break;
        case Opcode::NewTable: result = only(ValueType::Table); break;
        case Opcode::NewObject: result = only(ValueType::Instance); break;
        case Opcode::NextCursor: result = Number | only(ValueType::Null); break;
        case Opcode::GetSlot:
        case Opcode::GetMethod: prove(b, only(ValueType::Instance)); break;
        case Opcode::SetSlot: prove(a, only(ValueType::Instance)); break;
        case Opcode::Guard: {
            const TypeGuard& guard = code_.guards[instruction.d()];
            const Kinds left = facts[a].kinds & acceptedKinds(guard);
            if (guard.classes.empty() && guard.literals.empty() && left != 0) prove(a, left);
            break;
        }
        case Opcode::RequireValue: prove(a, facts[a].kinds & static_cast<Kinds>(~only(ValueType::Null))); break;
        case Opcode::JumpIfLess:
        case Opcode::JumpIfNotLess:
        case Opcode::JumpIfLessEqual:
        case Opcode::JumpIfNotLessEqual:
            if (isNumber(a) || isNumber(b)) proveNumbers(a, b);
            break;
        default: break;
    }
    if (writesA(opcode)) facts[a] = {result, true};
}

}
