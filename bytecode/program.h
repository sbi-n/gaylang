#pragma once

#include "bytecode/class_descriptor.h"
#include "bytecode/constant.h"
#include "bytecode/instruction.h"
#include "bytecode/origin.h"
#include "source/source_file.h"

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace gay {

// If an instruction in [begin, end) fails, the message goes to errorRegister and execution continues at target.
struct ErrorHandler {
    uint32_t begin;
    uint32_t end;
    uint32_t target;
    uint16_t errorRegister;
    bool isCleanup; // this is a `결국`, which throws the same error again at its end
};

// A constant that is put into a register when the function is called, so that uses need not load it.
struct PinnedConstant {
    uint16_t reg;
    uint32_t constant;
};

struct FunctionCode {
    std::string name;
    const SourceFile* source = nullptr;
    uint32_t parameterCount = 0;
    uint32_t registerCount = 0;
    bool hasSelf = false;  // the first parameter is `나`
    bool isNative = false; // is to run as machine code if that is possible

    std::vector<Instruction> instructions;
    std::vector<Origin> origins; // one per instruction, to report where an error happened
    std::vector<InlinedCall> inlinedCalls;
    std::vector<uint32_t> operands;
    std::vector<Constant> constants;
    std::vector<PinnedConstant> pinnedConstants;
    std::vector<TypeGuard> guards;
    std::vector<std::optional<uint32_t>> parameterGuards;
    std::vector<ErrorHandler> handlers;
};

struct Program {
    std::vector<std::unique_ptr<FunctionCode>> functions;
    std::vector<std::unique_ptr<ClassDescriptor>> classes; // first the one that all others extend
};

std::string disassemble(const Program& program, uint32_t functionIndex);

}
