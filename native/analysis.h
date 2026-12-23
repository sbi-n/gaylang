#pragma once

#include "vm/object.h"

#include <cstdint>
#include <span>
#include <utility>
#include <vector>

namespace gay::native {

// A set of types that a value can have: bit i is for the ValueType with the number i.
using Kinds = uint16_t;
constexpr Kinds only(ValueType type) {
    return static_cast<Kinds>(1 << std::to_underlying(type));
}
constexpr Kinds Number = only(ValueType::Number);
constexpr Kinds AnyKind = (Number << 1) - 1; // a number comes last

// What is known about the value of a register at some place in the code
struct Fact {
    Kinds kinds = 0;        // the types that it can have
    bool isChanged = false; // whether it can differ from the one that the register starts with
};

// Whether a is a register that the instruction writes
bool writesA(Opcode opcode);
// The target of a jump, for the instruction at a position
uint32_t targetOf(const Instruction& jump, uint32_t position);
bool isJump(Opcode opcode);

// What is known about the bytecode of a function without running it: its blocks, its loops, and which types the registers
// can have. A block is a part of the code that is only entered at its start and only left at its end.
class Analysis {
public:
    explicit Analysis(const LoadedFunction& function);

    bool isTooLarge() const { return isTooLarge_; }

    static constexpr uint32_t NoBlock = UINT32_MAX;
    // The number of the block that starts at a position, or NoBlock
    uint32_t blockAt(uint32_t position) const { return blockAt_[position]; }
    size_t blockCount() const { return blocks_.size(); }
    // Whether the program can get to a block
    bool isReachable(uint32_t block) const { return blocks_[block].isReachable; }
    // All registers at the start of a block
    std::span<const Fact> factsAt(uint32_t block) const { return {&facts_[block * registerCount_], registerCount_}; }
    // Changes the facts to those after an instruction.
    void apply(const Instruction& instruction, std::span<Fact> facts) const;

    struct Loop {
        uint32_t begin; // where it is entered, and where it starts over
        uint32_t end;   // after its last instruction
    };
    const std::vector<Loop>& loops() const { return loops_; }
    // How many loops are around a position
    uint32_t depthAt(uint32_t position) const { return depths_[position]; }

    // The types that a guard accepts without a look at the value
    static Kinds acceptedKinds(const TypeGuard& guard);

private:
    struct Block {
        uint32_t begin;
        uint32_t end;
        bool isReachable = false;
    };

    void findBlocks();
    void findLoops();
    void findFacts();
    // Merges facts into those at the start of a block. Returns whether that changed something.
    bool enter(uint32_t block, std::span<const Fact> facts);

    const LoadedFunction& function_;
    const FunctionCode& code_;
    const size_t registerCount_;
    bool isTooLarge_ = false;
    std::vector<uint32_t> blockAt_;
    std::vector<Block> blocks_;
    std::vector<Loop> loops_;
    std::vector<uint32_t> depths_;
    std::vector<Fact> facts_; // of all registers for the first block, and then for the next one
};

}
