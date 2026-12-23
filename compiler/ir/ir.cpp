#include "compiler/ir/ir.h"

#include <algorithm>
#include <bit>

namespace gay::ir {

namespace {

template <typename T>
uint32_t addUnique(std::vector<T>& items, const T& item) {
    const auto found = std::ranges::find(items, item);
    if (found != items.end()) return static_cast<uint32_t>(found - items.begin());
    items.push_back(item);
    return static_cast<uint32_t>(items.size() - 1);
}

const char* nameOf(Op op) {
    switch (op) {
        case Op::Constant: return "constant";
        case Op::Copy: return "copy";
        case Op::GetGlobal: return "get_global";
        case Op::GetFixed: return "get_fixed";
        case Op::SetGlobal: return "set_global";
        case Op::GetCapture: return "get_capture";
        case Op::NewBox: return "new_box";
        case Op::GetBox: return "get_box";
        case Op::SetBox: return "set_box";
        case Op::NewClosure: return "new_closure";
        case Op::Add: return "add";
        case Op::Subtract: return "subtract";
        case Op::Multiply: return "multiply";
        case Op::Divide: return "divide";
        case Op::FloorDivide: return "floor_divide";
        case Op::Modulo: return "modulo";
        case Op::Power: return "power";
        case Op::Minimum: return "minimum";
        case Op::Maximum: return "maximum";
        case Op::Negate: return "negate";
        case Op::Math: return "math";
        case Op::Not: return "not";
        case Op::Equal: return "equal";
        case Op::Less: return "less";
        case Op::LessEqual: return "less_equal";
        case Op::Concat: return "concat";
        case Op::Length: return "length";
        case Op::NewTable: return "new_table";
        case Op::AppendItems: return "append_items";
        case Op::GetField: return "get_field";
        case Op::SetField: return "set_field";
        case Op::AddField: return "add_field";
        case Op::GetIndex: return "get_index";
        case Op::SetIndex: return "set_index";
        case Op::NextCursor: return "next_cursor";
        case Op::CursorKey: return "cursor_key";
        case Op::CursorValue: return "cursor_value";
        case Op::NewObject: return "new_object";
        case Op::GetSlot: return "get_slot";
        case Op::SetSlot: return "set_slot";
        case Op::GetMethod: return "get_method";
        case Op::GetMember: return "get_member";
        case Op::SetMember: return "set_member";
        case Op::FindMethod: return "find_method";
        case Op::IsInstance: return "is_instance";
        case Op::Call: return "call";
        case Op::CallDynamic: return "call_dynamic";
        case Op::Guard: return "guard";
        case Op::RequireValue: return "require_value";
        case Op::CheckStop: return "check_stop";
    }
    return "?";
}

std::string registerName(Register reg) {
    return "%" + std::to_string(reg);
}

std::string blockName(BlockId block) {
    return "b" + std::to_string(block);
}

std::string printArguments(const std::vector<Register>& args) {
    std::string out;
    for (const Register arg : args) out += " " + registerName(arg);
    return out;
}

std::string printInstruction(const Function& function, const Instruction& instruction) {
    std::string out = "    ";
    if (instruction.dest != NoRegister) out += registerName(instruction.dest) + " = ";
    out += nameOf(instruction.op) + printArguments(instruction.args);
    switch (instruction.op) {
        case Op::Constant:
        case Op::GetField:
        case Op::SetField:
        case Op::AddField:
        case Op::FindMethod: out += " " + describe(function.constants[instruction.index]); break;
        case Op::GetGlobal:
        case Op::GetFixed:
        case Op::SetGlobal:
        case Op::GetCapture:
        case Op::Math:
        case Op::NewObject:
        case Op::GetSlot:
        case Op::SetSlot:
        case Op::GetMethod:
        case Op::IsInstance: out += " #" + std::to_string(instruction.index); break;
        case Op::Call:
            if (instruction.index == UnknownFunction) break;
            [[fallthrough]];
        case Op::NewClosure: out += " f" + std::to_string(instruction.index); break;
        case Op::AppendItems: out += " from " + std::to_string(instruction.index); break;
        case Op::Guard: out += " `" + function.guards[instruction.index].typeName + "`"; break;
        default: break;
    }
    return out + "\n";
}

std::string printTerminator(const Terminator& terminator) {
    const std::string args = printArguments(terminator.args);
    const std::string targets = " ? " + blockName(terminator.target) + " : " + blockName(terminator.otherwise);
    switch (terminator.kind) {
        case TerminatorKind::Jump: return "    jump " + blockName(terminator.target) + "\n";
        case TerminatorKind::Branch: return "    branch" + args + targets + "\n";
        case TerminatorKind::BranchEqual: return "    branch_equal" + args + targets + "\n";
        case TerminatorKind::BranchLess: return "    branch_less" + args + targets + "\n";
        case TerminatorKind::BranchLessEqual: return "    branch_less_equal" + args + targets + "\n";
        case TerminatorKind::Return: return "    return" + args + "\n";
        case TerminatorKind::Error: return "    error" + args + "\n";
        case TerminatorKind::Rethrow: return "    rethrow" + args + "\n";
    }
    return "";
}

}

uint32_t Function::addConstant(const Constant& constant) {
    const auto [known, isNew] = constantIndices.try_emplace(constant, static_cast<uint32_t>(constants.size()));
    if (isNew) constants.push_back(constant);
    return known->second;
}

uint32_t Function::addGuard(const TypeGuard& guard) {
    return addUnique(guards, guard);
}

std::vector<BlockId> Function::successorsOf(BlockId block) const {
    const Terminator& terminator = blocks[block].terminator;
    if (terminator.kind == TerminatorKind::Jump) return {terminator.target};
    if (terminator.isBranch()) return {terminator.target, terminator.otherwise};
    return {};
}

// The blocks between a backward jump and its target
std::vector<bool> Function::findLoopBlocks() const {
    std::vector<bool> isInLoop(blocks.size());
    for (BlockId id = 0; id < blocks.size(); id++) {
        for (const BlockId next : successorsOf(id)) {
            for (BlockId inside = next; inside <= id; inside++) isInLoop[inside] = true;
        }
    }
    return isInLoop;
}

bool isPure(Op op) {
    switch (op) {
        case Op::Constant:
        case Op::Copy:
        case Op::GetGlobal:
        case Op::GetFixed:
        case Op::GetCapture:
        case Op::NewBox:
        case Op::GetBox:
        case Op::NewClosure:
        case Op::Not:
        case Op::Equal:
        case Op::NewTable:
        case Op::CursorKey:
        case Op::CursorValue:
        case Op::NewObject:
        case Op::GetSlot:
        case Op::GetMethod:
        case Op::IsInstance: return true;
        default: return false; // everything else can fail or change something
    }
}

std::string print(const Function& function) {
    std::string out = "function " + function.name + " (parameters: " + std::to_string(function.parameterCount) +
                      (function.isNative ? ", native)\n" : ")\n");
    for (const PinnedConstant& pinned : function.pinnedConstants) {
        out += "  " + registerName(pinned.reg) + " = " + describe(function.constants[pinned.constant]) + "\n";
    }
    for (BlockId id = 0; id < function.blocks.size(); id++) {
        const Block& block = function.blocks[id];
        out += "  " + blockName(id) + ":";
        if (block.handler) out += "  // on error: " + blockName(*block.handler);
        out += "\n";
        for (const Instruction& instruction : block.instructions) out += printInstruction(function, instruction);
        out += printTerminator(block.terminator);
    }
    return out;
}

}
