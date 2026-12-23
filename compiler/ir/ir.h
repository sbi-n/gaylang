#pragma once

#include "bytecode/constant.h"
#include "bytecode/origin.h"
#include "source/source_file.h"

#include <algorithm>
#include <bit>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

// A function as a graph of basic blocks. The registers are virtual, and there is no limit to their number.
namespace gay::ir {

using Register = uint32_t;
using BlockId = uint32_t;
constexpr Register NoRegister = UINT32_MAX;
constexpr uint32_t UnknownFunction = UINT32_MAX;

enum class Op {
    Constant,      // dest = constants[index]
    Copy,          // dest = args[0]

    GetGlobal,     // dest = globals[index]
    GetFixed,      // GetGlobal for a variable that never changes once it is set
    SetGlobal,     // globals[index] = args[0]
    GetCapture,    // dest = captures[index] of the running function, or of the closure args[0]
    NewBox,        // dest = box(args[0])
    GetBox,        // dest = the content of args[0]
    SetBox,        // the content of args[0] = args[1]
    NewClosure,    // dest = function index, capturing args

    Add, Subtract, Multiply, Divide, FloorDivide, Modulo, Power,
    Minimum, Maximum,
    Negate, Not,
    Math,          // dest = the builtin function globals[index] of the number args[0]
    Equal, Less, LessEqual,
    Concat,        // dest = args converted to strings and joined
    Length,

    NewTable,      // dest = {}. index is what tableSize returns for the fields and elements that follow
    AppendItems,   // args[0][index + i] = args[1 + i]
    GetField,      // dest = args[0].(constants[index])
    SetField,      // args[0].(constants[index]) = args[1]
    AddField,      // SetField for a table that was just created and does not have the field yet
    GetIndex,      // dest = args[0][args[1]]
    SetIndex,      // args[0][args[1]] = args[2]

    NextCursor,    // dest = the position after args[1] in table args[0], or 보추 at the end
    CursorKey,     // dest = the key at position args[1] of args[0]
    CursorValue,

    // GetField, SetField, GetIndex and SetIndex only see an object if it is an `아무거나`.
    NewObject,     // dest = an object of the 게익체 number index in the program. All fields are 보추.
    GetSlot,       // dest = field number index of the object args[0]
    SetSlot,       // field number index of the object args[0] = args[1]
    GetMethod,     // dest = method number index of the object args[0]
    GetMember,     // dest = args[0][args[1]], where args[0] can be an object or a table that is known to have it
    SetMember,     // args[0][args[1]] = args[2], also for such a value
    FindMethod,    // dest = the method constants[index] of the `아무거나` args[0]
    IsInstance,    // dest = whether args[0] is an object of the 게익체 number index

    Call,          // dest = args[0](args[1...]). index is the function in the program, or UnknownFunction
    CallDynamic,   // Call that also checks the arguments against the parameter types
    Guard,         // error if args[0] does not match guards[index]
    RequireValue,  // error if args[0] is 보추
    CheckStop,     // error if the program around the VM wants an end
};

constexpr uint32_t tableSize(size_t fields, size_t elements) {
    constexpr size_t Max = UINT16_MAX;
    return static_cast<uint32_t>(std::min(fields, Max) | std::min(elements, Max) << 16);
}

struct Instruction {
    Op op;
    Register dest = NoRegister;
    std::vector<Register> args;
    uint32_t index = 0;
    Origin origin;
};

enum class TerminatorKind {
    Jump,        // go to target
    Branch,      // go to target if args[0] is true, otherwise to otherwise
    BranchEqual, // args[0] == args[1]
    BranchLess,
    BranchLessEqual,
    Return,      // return args[0]
    Error,       // fail with the error args[0]
    Rethrow,     // throw the error args[0] that was put off for a `결국`
};

struct Terminator {
    TerminatorKind kind = TerminatorKind::Return;
    std::vector<Register> args;
    BlockId target = 0;
    BlockId otherwise = 0;
    Origin origin;

    bool isBranch() const { return kind >= TerminatorKind::Branch && kind <= TerminatorKind::BranchLessEqual; }
};

struct Block {
    std::vector<Instruction> instructions;
    Terminator terminator;
    // Where an error in this block goes. The message is put into the errorRegister of that block.
    std::optional<BlockId> handler;
    Register errorRegister = NoRegister;
};

// A register that has its value from the start of the function
struct PinnedConstant {
    Register reg;
    uint32_t constant;
};

// 0 and -0 are equal with `==`, but dividing by them differs, so they must stay separate.
struct IsSameConstant {
    bool operator()(const Constant& left, const Constant& right) const {
        const auto* number = std::get_if<double>(&left);
        const auto* other = std::get_if<double>(&right);
        if (number && other) return std::bit_cast<uint64_t>(*number) == std::bit_cast<uint64_t>(*other);
        return left == right;
    }
};

struct Function {
    uint32_t index = 0; // in the program
    std::string name;
    const SourceFile* source = nullptr;
    Span span;
    uint32_t parameterCount = 0; // the parameters are the registers from 0
    uint32_t registerCount = 0;
    std::vector<Block> blocks; // starts at blocks[0]
    std::vector<Constant> constants;
    std::unordered_map<Constant, uint32_t, std::hash<Constant>, IsSameConstant> constantIndices;
    std::vector<PinnedConstant> pinnedConstants;
    std::vector<TypeGuard> guards;
    std::vector<Register> pendingErrors; // registers that hold an error while a `결국` runs
    std::vector<std::optional<uint32_t>> parameterGuards;
    std::vector<InlinedCall> inlinedCalls;
    bool hasSelf = false;     // the first parameter is `나`
    bool isTopLevel = false;  // the code of a file outside of functions
    bool isRecursive = false; // uses its own name
    bool isNative = false;    // is to run as machine code

    uint32_t addConstant(const Constant& constant);
    uint32_t addGuard(const TypeGuard& guard);
    std::vector<BlockId> successorsOf(BlockId block) const; // without the ways that errors take
    // Which blocks can run several times in one call. The blocks must be in execution order.
    std::vector<bool> findLoopBlocks() const;
};

// Whether the instruction can be removed if its result is unused
bool isPure(Op op);

std::string print(const Function& function);

}
