#include "bytecode/program.h"

#include <cstdio>

namespace gay {

const char* nameOf(Opcode opcode) {
    switch (opcode) {
        case Opcode::LoadNull: return "LoadNull";
        case Opcode::LoadBoolean: return "LoadBoolean";
        case Opcode::LoadConstant: return "LoadConstant";
        case Opcode::Move: return "Move";
        case Opcode::GetGlobal: return "GetGlobal";
        case Opcode::SetGlobal: return "SetGlobal";
        case Opcode::GetCapture: return "GetCapture";
        case Opcode::GetCaptureOf: return "GetCaptureOf";
        case Opcode::NewBox: return "NewBox";
        case Opcode::GetBox: return "GetBox";
        case Opcode::SetBox: return "SetBox";
        case Opcode::NewClosure: return "NewClosure";
        case Opcode::Add: return "Add";
        case Opcode::Subtract: return "Subtract";
        case Opcode::Multiply: return "Multiply";
        case Opcode::Divide: return "Divide";
        case Opcode::FloorDivide: return "FloorDivide";
        case Opcode::Modulo: return "Modulo";
        case Opcode::Power: return "Power";
        case Opcode::Minimum: return "Minimum";
        case Opcode::Maximum: return "Maximum";
        case Opcode::Negate: return "Negate";
        case Opcode::Math: return "Math";
        case Opcode::Not: return "Not";
        case Opcode::Equal: return "Equal";
        case Opcode::Less: return "Less";
        case Opcode::LessEqual: return "LessEqual";
        case Opcode::Concat: return "Concat";
        case Opcode::Length: return "Length";
        case Opcode::NewTable: return "NewTable";
        case Opcode::AppendItems: return "AppendItems";
        case Opcode::GetField: return "GetField";
        case Opcode::SetField: return "SetField";
        case Opcode::AddField: return "AddField";
        case Opcode::GetIndex: return "GetIndex";
        case Opcode::SetIndex: return "SetIndex";
        case Opcode::NextCursor: return "NextCursor";
        case Opcode::CursorKey: return "CursorKey";
        case Opcode::CursorValue: return "CursorValue";
        case Opcode::NewObject: return "NewObject";
        case Opcode::GetSlot: return "GetSlot";
        case Opcode::SetSlot: return "SetSlot";
        case Opcode::GetMethod: return "GetMethod";
        case Opcode::GetMember: return "GetMember";
        case Opcode::SetMember: return "SetMember";
        case Opcode::FindMethod: return "FindMethod";
        case Opcode::IsInstance: return "IsInstance";
        case Opcode::Call: return "Call";
        case Opcode::CallDynamic: return "CallDynamic";
        case Opcode::Guard: return "Guard";
        case Opcode::RequireValue: return "RequireValue";
        case Opcode::CheckStop: return "CheckStop";
        case Opcode::Jump: return "Jump";
        case Opcode::JumpIfTrue: return "JumpIfTrue";
        case Opcode::JumpIfFalse: return "JumpIfFalse";
        case Opcode::JumpIfEqual: return "JumpIfEqual";
        case Opcode::JumpIfNotEqual: return "JumpIfNotEqual";
        case Opcode::JumpIfLess: return "JumpIfLess";
        case Opcode::JumpIfNotLess: return "JumpIfNotLess";
        case Opcode::JumpIfLessEqual: return "JumpIfLessEqual";
        case Opcode::JumpIfNotLessEqual: return "JumpIfNotLessEqual";
        case Opcode::Return: return "Return";
        case Opcode::Error: return "Error";
        case Opcode::Rethrow: return "Rethrow";
    }
    return "?";
}

namespace {

std::string reg(uint32_t index) {
    return "r" + std::to_string(index);
}

std::string registerList(const FunctionCode& function, size_t first, uint32_t count) {
    std::string out = "(";
    for (uint32_t i = 0; i < count; i++) out += (i ? ", " : "") + reg(function.operands[first + i]);
    return out + ")";
}

// Shows a function by its name.
std::string printConstant(const Program& program, const Constant& constant) {
    const auto* function = std::get_if<FunctionReference>(&constant);
    return function ? "<" + program.functions[function->index]->name + ">" : describe(constant);
}

std::string printOperands(const Program& program, const FunctionCode& function, size_t pc) {
    const Instruction& instruction = function.instructions[pc];
    const auto& [opcode, a, b, c] = instruction;
    const int32_t d = instruction.d();
    const auto listItem = [&](size_t offset) { return function.operands[d + offset]; };
    const std::string A = reg(a);
    const std::string B = reg(b);
    const int32_t distance = comparesRegisters(opcode) ? instruction.signedC() : d;
    const std::string jump = "→ " + std::to_string(static_cast<int64_t>(pc) + 1 + distance);

    switch (opcode) {
        case Opcode::CheckStop: return "";
        case Opcode::LoadNull:
        case Opcode::RequireValue:
        case Opcode::Return:
        case Opcode::Error:
        case Opcode::Rethrow: return A;
        case Opcode::LoadBoolean: return A + " " + (d ? "찐" : "구라");
        case Opcode::LoadConstant: return A + " " + printConstant(program, function.constants[d]);
        case Opcode::Move:
        case Opcode::NewBox:
        case Opcode::GetBox:
        case Opcode::SetBox:
        case Opcode::Negate:
        case Opcode::Not:
        case Opcode::Length: return A + " " + B;
        case Opcode::GetGlobal:
        case Opcode::SetGlobal:
        case Opcode::GetCapture: return A + " #" + std::to_string(d);
        case Opcode::NewClosure:
            return A + " " + program.functions[listItem(0)]->name + " " + registerList(function, d + 2, listItem(1));
        case Opcode::Concat: return A + " " + registerList(function, d + 1, listItem(0));
        case Opcode::AppendItems:
            return A + " [" + std::to_string(listItem(0)) + "...] " + registerList(function, d + 2, listItem(1));
        case Opcode::GetCaptureOf:
        case Opcode::Math:
        case Opcode::GetSlot:
        case Opcode::SetSlot:
        case Opcode::GetMethod: return A + " " + B + " #" + std::to_string(c);
        case Opcode::NewObject: return A + " " + program.classes[d]->name;
        case Opcode::IsInstance: return A + " " + B + " " + program.classes[c]->name;
        case Opcode::NewTable: return A;
        case Opcode::GetField:
        case Opcode::SetField:
        case Opcode::AddField:
        case Opcode::FindMethod: return A + " " + B + " ." + std::get<std::string>(function.constants[c]);
        case Opcode::Call:
        case Opcode::CallDynamic: return A + " " + reg(listItem(0)) + registerList(function, d + 2, listItem(1));
        case Opcode::Guard: return A + " `" + function.guards[d].typeName + "`";
        case Opcode::Jump: return jump;
        case Opcode::JumpIfTrue:
        case Opcode::JumpIfFalse: return A + " " + jump;
        case Opcode::JumpIfEqual:
        case Opcode::JumpIfNotEqual:
        case Opcode::JumpIfLess:
        case Opcode::JumpIfNotLess:
        case Opcode::JumpIfLessEqual:
        case Opcode::JumpIfNotLessEqual: return A + " " + B + " " + jump;
        default: return A + " " + B + " " + reg(c);
    }
}

}

std::string disassemble(const Program& program, uint32_t functionIndex) {
    const FunctionCode& function = *program.functions[functionIndex];
    std::string out = "function #" + std::to_string(functionIndex) + " " + function.name + " (parameters: " +
                      std::to_string(function.parameterCount) + ", registers: " + std::to_string(function.registerCount) +
                      (function.isNative ? ", native)\n" : ")\n");
    for (const auto& [index, constant] : function.pinnedConstants) {
        out += "  " + reg(index) + " = " + printConstant(program, function.constants[constant]) + "\n";
    }
    uint32_t previousLine = 0;
    for (size_t pc = 0; pc < function.instructions.size(); pc++) {
        const Origin origin = function.origins[pc];
        const bool isInlined = origin.inlinedCall != NotInlined;
        const FunctionCode& owner = isInlined ? *program.functions[function.inlinedCalls[origin.inlinedCall].function] : function;
        const uint32_t line = owner.source->locate(origin.span.begin).line;
        char prefix[64];
        std::snprintf(prefix, sizeof prefix, "  %4s  %4zu  %-19s ", line == previousLine ? "" : std::to_string(line).c_str(),
                      pc, nameOf(function.instructions[pc].opcode));
        previousLine = line;
        out += prefix + printOperands(program, function, pc) + (isInlined ? "  // " + owner.name : "") + "\n";
    }
    for (const ErrorHandler& handler : function.handlers) {
        out += "  on error [" + std::to_string(handler.begin) + ", " + std::to_string(handler.end) + ") → " +
               std::to_string(handler.target) + (handler.isCleanup ? ", pending error in " : ", message in ") +
               reg(handler.errorRegister) + "\n";
    }
    return out;
}

}
