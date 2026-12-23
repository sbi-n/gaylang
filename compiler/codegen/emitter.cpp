#include "compiler/codegen/emitter.h"

#include "compiler/codegen/register_allocator.h"

#include <algorithm>
#include <utility>

namespace gay::codegen {

namespace {

Opcode opcodeFor(ir::Op op) {
    switch (op) {
        case ir::Op::Constant: return Opcode::LoadConstant;
        case ir::Op::Copy: return Opcode::Move;
        case ir::Op::GetGlobal:
        case ir::Op::GetFixed: return Opcode::GetGlobal;
        case ir::Op::SetGlobal: return Opcode::SetGlobal;
        case ir::Op::GetCapture: return Opcode::GetCapture;
        case ir::Op::NewBox: return Opcode::NewBox;
        case ir::Op::GetBox: return Opcode::GetBox;
        case ir::Op::SetBox: return Opcode::SetBox;
        case ir::Op::NewClosure: return Opcode::NewClosure;
        case ir::Op::Add: return Opcode::Add;
        case ir::Op::Subtract: return Opcode::Subtract;
        case ir::Op::Multiply: return Opcode::Multiply;
        case ir::Op::Divide: return Opcode::Divide;
        case ir::Op::FloorDivide: return Opcode::FloorDivide;
        case ir::Op::Modulo: return Opcode::Modulo;
        case ir::Op::Power: return Opcode::Power;
        case ir::Op::Minimum: return Opcode::Minimum;
        case ir::Op::Maximum: return Opcode::Maximum;
        case ir::Op::Negate: return Opcode::Negate;
        case ir::Op::Math: return Opcode::Math;
        case ir::Op::Not: return Opcode::Not;
        case ir::Op::Equal: return Opcode::Equal;
        case ir::Op::Less: return Opcode::Less;
        case ir::Op::LessEqual: return Opcode::LessEqual;
        case ir::Op::Concat: return Opcode::Concat;
        case ir::Op::Length: return Opcode::Length;
        case ir::Op::NewTable: return Opcode::NewTable;
        case ir::Op::AppendItems: return Opcode::AppendItems;
        case ir::Op::GetField: return Opcode::GetField;
        case ir::Op::SetField: return Opcode::SetField;
        case ir::Op::AddField: return Opcode::AddField;
        case ir::Op::GetIndex: return Opcode::GetIndex;
        case ir::Op::SetIndex: return Opcode::SetIndex;
        case ir::Op::NextCursor: return Opcode::NextCursor;
        case ir::Op::CursorKey: return Opcode::CursorKey;
        case ir::Op::CursorValue: return Opcode::CursorValue;
        case ir::Op::NewObject: return Opcode::NewObject;
        case ir::Op::GetSlot: return Opcode::GetSlot;
        case ir::Op::SetSlot: return Opcode::SetSlot;
        case ir::Op::GetMethod: return Opcode::GetMethod;
        case ir::Op::GetMember: return Opcode::GetMember;
        case ir::Op::SetMember: return Opcode::SetMember;
        case ir::Op::FindMethod: return Opcode::FindMethod;
        case ir::Op::IsInstance: return Opcode::IsInstance;
        case ir::Op::Call: return Opcode::Call;
        case ir::Op::CallDynamic: return Opcode::CallDynamic;
        case ir::Op::Guard: return Opcode::Guard;
        case ir::Op::RequireValue: return Opcode::RequireValue;
        case ir::Op::CheckStop: return Opcode::CheckStop;
    }
    std::unreachable();
}

struct BranchOpcodes {
    Opcode whenTrue;
    Opcode whenFalse;
};

BranchOpcodes branchOpcodes(ir::TerminatorKind kind) {
    switch (kind) {
        case ir::TerminatorKind::BranchEqual: return {Opcode::JumpIfEqual, Opcode::JumpIfNotEqual};
        case ir::TerminatorKind::BranchLess: return {Opcode::JumpIfLess, Opcode::JumpIfNotLess};
        case ir::TerminatorKind::BranchLessEqual: return {Opcode::JumpIfLessEqual, Opcode::JumpIfNotLessEqual};
        default: return {Opcode::JumpIfTrue, Opcode::JumpIfFalse};
    }
}

bool hasFieldName(ir::Op op) {
    return op == ir::Op::GetField || op == ir::Op::SetField || op == ir::Op::AddField || op == ir::Op::FindMethod;
}

// Whether a jump to any place in this function fits into the 16 bits that an instruction with two registers has left
bool hasShortJumps(const ir::Function& function) {
    constexpr size_t MaxJumps = 2; // at the end of a block
    size_t size = 0;
    for (const ir::Block& block : function.blocks) size += block.instructions.size() + MaxJumps;
    return size <= INT16_MAX;
}

class Emitter {
public:
    Emitter(const ir::Function& function, RegisterAssignment registers)
        : function_(function), registers_(std::move(registers)), hasShortJumps_(codegen::hasShortJumps(function)),
          constantNumbers_(function.constants.size(), Unused), code_(std::make_unique<FunctionCode>()) {}

    // Returns nullptr if a number does not fit into its instruction.
    std::unique_ptr<FunctionCode> run() {
        code_->name = function_.name;
        code_->source = function_.source;
        code_->parameterCount = function_.parameterCount;
        code_->registerCount = registers_.count;
        code_->hasSelf = function_.hasSelf;
        code_->isNative = function_.isNative;
        // Names are first, because the instructions that use them have the least room for the number.
        for (const ir::Block& block : function_.blocks) {
            for (const ir::Instruction& instruction : block.instructions) {
                if (hasFieldName(instruction.op)) constant(instruction.index);
            }
        }
        for (const auto& [reg, index] : function_.pinnedConstants) {
            code_->pinnedConstants.push_back({physical(reg), constant(index)});
        }
        code_->guards = function_.guards;
        code_->parameterGuards = function_.parameterGuards;
        code_->inlinedCalls = function_.inlinedCalls;

        for (ir::BlockId id = 0; id < function_.blocks.size(); id++) {
            const ir::Block& block = function_.blocks[id];
            blockStarts_.push_back(here());
            for (const ir::Instruction& instruction : block.instructions) emitInstruction(instruction);
            emitTerminator(block.terminator, id + 1);
            if (block.handler) addHandler(block, blockStarts_[id]);
        }
        for (const auto& [pc, block] : jumps_) {
            const int32_t distance = static_cast<int32_t>(blockStarts_[block]) - static_cast<int32_t>(pc) - 1;
            Instruction& jump = code_->instructions[pc];
            if (comparesRegisters(jump.opcode)) {
                jump.c = static_cast<uint16_t>(distance);
            } else {
                jump.setD(distance);
            }
        }
        for (ErrorHandler& handler : code_->handlers) handler.target = blockStarts_[handler.target];
        return isTooLarge_ ? nullptr : std::move(code_);
    }

private:
    static constexpr uint32_t Unused = UINT32_MAX;

    uint32_t here() const { return static_cast<uint32_t>(code_->instructions.size()); }
    uint16_t physical(ir::Register reg) const { return registers_.physical[reg]; }

    // The number of a constant in the bytecode. Those that the optimizer made superfluous get none.
    uint32_t constant(uint32_t index) {
        uint32_t& number = constantNumbers_[index];
        if (number == Unused) {
            number = static_cast<uint32_t>(code_->constants.size());
            code_->constants.push_back(function_.constants[index]);
        }
        return number;
    }

    // For numbers in c
    uint16_t narrow(uint32_t number) {
        if (number > UINT16_MAX) isTooLarge_ = true;
        return static_cast<uint16_t>(number);
    }

    void push(Instruction instruction, Origin origin) {
        code_->instructions.push_back(instruction);
        code_->origins.push_back(origin);
    }

    void pushWide(Opcode opcode, uint16_t a, uint32_t d, Origin origin) {
        push({opcode, a}, origin);
        code_->instructions.back().setD(static_cast<int32_t>(d));
    }

    // Argument lists have no fixed length, so they are stored separately and the instruction holds the start.
    uint32_t addList(std::initializer_list<uint32_t> header, const std::vector<ir::Register>& args, size_t firstArg) {
        const auto start = static_cast<uint32_t>(code_->operands.size());
        code_->operands.insert(code_->operands.end(), header);
        code_->operands.push_back(static_cast<uint32_t>(args.size() - firstArg));
        for (size_t i = firstArg; i < args.size(); i++) code_->operands.push_back(physical(args[i]));
        return start;
    }

    void emitInstruction(const ir::Instruction& instruction) {
        const auto& [op, dest, args, index, origin] = instruction;
        const Opcode opcode = opcodeFor(op);
        const uint16_t a = dest == ir::NoRegister ? 0 : physical(dest);
        const auto arg = [&](size_t i) { return physical(args[i]); };

        switch (op) {
            case ir::Op::Constant: emitConstant(a, index, origin); return;
            case ir::Op::GetGlobal:
            case ir::Op::GetFixed: pushWide(opcode, a, index, origin); return;
            case ir::Op::GetCapture:
                if (args.empty()) {
                    pushWide(opcode, a, index, origin);
                } else {
                    push({Opcode::GetCaptureOf, a, arg(0), narrow(index)}, origin);
                }
                return;
            case ir::Op::SetGlobal:
            case ir::Op::Guard: pushWide(opcode, arg(0), index, origin); return;
            case ir::Op::RequireValue: push({opcode, arg(0)}, origin); return;
            case ir::Op::CheckStop: push({opcode}, origin); return;
            case ir::Op::NewTable:
            case ir::Op::NewObject: pushWide(opcode, a, index, origin); return;
            case ir::Op::Copy:
            case ir::Op::NewBox:
            case ir::Op::GetBox:
            case ir::Op::Negate:
            case ir::Op::Not:
            case ir::Op::Length: push({opcode, a, arg(0)}, origin); return;
            case ir::Op::SetBox: push({opcode, arg(0), arg(1)}, origin); return;
            case ir::Op::GetField:
            case ir::Op::FindMethod: push({opcode, a, arg(0), narrow(constant(index))}, origin); return;
            case ir::Op::SetField:
            case ir::Op::AddField: push({opcode, arg(0), arg(1), narrow(constant(index))}, origin); return;
            case ir::Op::Math:
            case ir::Op::GetSlot:
            case ir::Op::GetMethod:
            case ir::Op::IsInstance: push({opcode, a, arg(0), narrow(index)}, origin); return;
            case ir::Op::SetSlot: push({opcode, arg(0), arg(1), narrow(index)}, origin); return;
            case ir::Op::SetIndex:
            case ir::Op::SetMember: push({opcode, arg(0), arg(2), arg(1)}, origin); return;
            case ir::Op::NewClosure: pushWide(opcode, a, addList({index}, args, 0), origin); return;
            case ir::Op::Concat: pushWide(opcode, a, addList({}, args, 0), origin); return;
            case ir::Op::AppendItems: pushWide(opcode, arg(0), addList({index}, args, 1), origin); return;
            case ir::Op::Call:
            case ir::Op::CallDynamic: pushWide(opcode, a, addList({arg(0)}, args, 1), origin); return;
            default: push({opcode, a, arg(0), arg(1)}, origin); return;
        }
    }

    void emitConstant(uint16_t dest, uint32_t index, Origin origin) {
        const Constant& value = function_.constants[index];
        if (std::holds_alternative<std::monostate>(value)) {
            push({Opcode::LoadNull, dest}, origin);
        } else if (const auto* boolean = std::get_if<bool>(&value)) {
            pushWide(Opcode::LoadBoolean, dest, *boolean, origin);
        } else {
            pushWide(Opcode::LoadConstant, dest, constant(index), origin);
        }
    }

    void emitJump(Instruction instruction, ir::BlockId target, Origin origin) {
        jumps_.emplace_back(here(), target);
        push(instruction, origin);
    }

    void emitBranch(Opcode opcode, Opcode opposite, const ir::Terminator& terminator, ir::BlockId target) {
        const uint16_t a = physical(terminator.args[0]);
        const uint16_t b = terminator.args.size() > 1 ? physical(terminator.args[1]) : 0;
        if (hasShortJumps_ || !comparesRegisters(opcode)) {
            emitJump({opcode, a, b}, target, terminator.origin);
        } else {
            push({opposite, a, b, 1}, terminator.origin); // skips the long jump
            emitJump({Opcode::Jump}, target, terminator.origin);
        }
    }

    void emitTerminator(const ir::Terminator& terminator, ir::BlockId next) {
        const Origin origin = terminator.origin;
        switch (terminator.kind) {
            case ir::TerminatorKind::Return: push({Opcode::Return, physical(terminator.args[0])}, origin); return;
            case ir::TerminatorKind::Error: push({Opcode::Error, physical(terminator.args[0])}, origin); return;
            case ir::TerminatorKind::Rethrow: push({Opcode::Rethrow, physical(terminator.args[0])}, origin); return;
            default: break;
        }
        if (terminator.kind == ir::TerminatorKind::Jump) {
            if (terminator.target != next) emitJump({Opcode::Jump}, terminator.target, origin);
            return;
        }

        const auto [whenTrue, whenFalse] = branchOpcodes(terminator.kind);
        if (terminator.target == next) {
            emitBranch(whenFalse, whenTrue, terminator, terminator.otherwise);
            return;
        }
        emitBranch(whenTrue, whenFalse, terminator, terminator.target);
        if (terminator.otherwise != next) emitJump({Opcode::Jump}, terminator.otherwise, origin);
    }

    void addHandler(const ir::Block& block, uint32_t begin) {
        // target holds a block number until the end, when it becomes an instruction offset.
        const ErrorHandler handler{begin, here(), *block.handler, physical(block.errorRegister),
                                   std::ranges::contains(function_.pendingErrors, block.errorRegister)};
        if (!code_->handlers.empty()) {
            ErrorHandler& previous = code_->handlers.back();
            if (previous.end == begin && previous.target == handler.target) {
                previous.end = handler.end;
                return;
            }
        }
        code_->handlers.push_back(handler);
    }

    const ir::Function& function_;
    RegisterAssignment registers_;
    bool hasShortJumps_;
    bool isTooLarge_ = false;
    std::vector<uint32_t> constantNumbers_; // number in the function → number in the bytecode
    std::unique_ptr<FunctionCode> code_;
    std::vector<uint32_t> blockStarts_;
    std::vector<std::pair<uint32_t, ir::BlockId>> jumps_;
};

}

std::unique_ptr<FunctionCode> emit(const ir::Function& function) {
    auto registers = allocateRegisters(function);
    if (!registers) return nullptr;
    return Emitter(function, std::move(*registers)).run();
}

}
