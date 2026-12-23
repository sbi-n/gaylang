#pragma once

#include "native/analysis.h"
#include "native/assembler.h"
#include "native/layout.h"
#include "native/native_code.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <vector>

namespace gay::native {

// Turns the bytecode of a function into machine code.
//
// The registers of a function stay in memory, where the interpreter, the collector and error handlers look for them, and
// every new value is written there at once. The registers that are used the most as numbers also have a home in the
// processor. A home only saves loading a value again, so it can be given up at any place.
//
// Instructions do the common case themselves. Everything else jumps out of the way, lets C++ run the whole instruction,
// and comes back. Wrong types need no checks before computing: a value that is not a number is a NaN for the processor,
// so the result is one, too.
class FunctionCompiler {
public:
    FunctionCompiler(const LoadedFunction& function, const Helpers& helpers, const SharedCode& shared, const Layout& layout);

    struct Result {
        std::vector<uint8_t> code; // starts with the entry
        // Offsets in the code, see LoadedFunction
        size_t body;
        std::vector<size_t> handlers;
    };
    // Returns nullopt if the function is too large.
    std::optional<Result> run();

private:
    using Homes = uint32_t; // a set of homes, by their index

    // What happens when an instruction meets a rare case
    struct SlowPath {
        const Instruction* instruction;
        Label entry;
        Label done;
        Homes kept;   // homes that are right when the path begins, and that the instruction does not change
        Homes needed; // homes that must be right when it ends
        std::optional<Label> target; // for a jump
    };

    void chooseHomes();
    void findLoopHomes();

    // ─── Blocks ───

    void beginBlock(uint32_t block);
    // Must come before every way into a block, also before a conditional jump.
    void prepareEdge(uint32_t block);
    uint32_t targetBlock() const { return analysis_.blockAt(targetOf(*current_, position_)); }

    // ─── Registers ───

    static constexpr int32_t ValueSize = sizeof(Value);
    static constexpr int32_t FrameSize = sizeof(Frame);

    Address at(uint32_t reg) const { return {roles_.values, static_cast<int32_t>(reg) * ValueSize}; }
    bool isNumber(uint16_t reg) const { return facts_[reg].kinds == Number; }
    bool canBe(uint16_t reg, ValueType type) const { return facts_[reg].kinds & only(type); }
    // The value of a register that never changes, if it is a whole number that doubles store exactly
    std::optional<uint64_t> wholeConstant(uint16_t reg) const;

    bool hasHome(uint16_t reg) const { return homes_[reg] >= 0; }
    Homes homeBit(uint16_t reg) const { return hasHome(reg) ? Homes{1} << homes_[reg] : 0; }
    bool isCached(uint16_t reg) const { return homeBit(reg) & cached_; }
    void loadHomes(Homes homes);
    // The value of a register, in its home or else in scratch
    Fp read(uint16_t reg, Fp scratch);
    // Where to compute the next value of a register before write
    Fp target(uint16_t reg, Fp scratch) const { return hasHome(reg) ? roles_.homes[homes_[reg]] : scratch; }
    void write(uint16_t reg, Fp value);
    void write(uint16_t reg, Gp value);
    // Copies between memory and a register. The last free register may get lost.
    void copy(Address from, uint16_t reg);
    void copyElement(Gp base, Gp index, uint16_t reg);
    void copyTo(uint16_t reg, Address to);

    // ─── Calls ───

    void emitPrologue();
    void emitMissingArguments();
    void emitCall();
    void emitReturn();

    // ─── Rare cases ───

    // Calls a C++ function with the ExecutionState, and with the instruction if it wants one.
    void callHelper(auto* helper, const Instruction* instruction = nullptr) {
        asm_->store(roles_.frame, {roles_.state, offsetof(ExecutionState, top)});
        asm_->move(roles_.arguments[0], roles_.state);
        if (instruction) asm_->setAddress(roles_.arguments[1], instruction);
        asm_->callCpp(reinterpret_cast<const void*>(helper));
    }
    // Lets C++ run an instruction. The Outcome is in the result register afterwards.
    void perform(const Instruction& instruction);
    void performCurrent(); // without anything before or after it
    // The way out for the rare cases of the running instruction
    Label slow();
    void failUnlessNumber(Fp value);
    void emitSlowPath(const SlowPath& path);
    void emitHandlers();
    void emitExits();

    // ─── Instructions ───

    void emit();
    void emitConstant();
    void emitJump();

    void emitArithmetic();
    void emitModulo();
    void emitChoice(); // of the smaller or the greater number
    void emitNegate();
    void emitMath();
    void emitComparison(Comparison comparison);
    void emitCompareAndJump(Comparison comparison);

    // Goes to one of the labels, or to the slow path if only the texts of two strings can tell.
    void branchOnEqual(uint16_t left, uint16_t right, Label equal, Label different);
    void emitEqual();
    void emitJumpIfEqual(bool wanted);
    void emitJumpIfTrue(bool wanted);
    void emitGuard();

    // The object in a register. Other types take the slow path.
    Gp object(uint16_t reg, ValueType type, Gp to);
    // Finds a place in the array part of a table: begin[index]. The first free registers then have the table, the index,
    // begin and the size, also if the index is outside of the array.
    struct Element {
        Gp begin;
        Gp index;
    };
    Element elementAt(Gp table, Gp index, Label outside);
    Element elementAt(uint16_t table, uint16_t key, Label outside);
    void emitGetIndex();
    void emitSetIndex();
    void emitNewElement(uint16_t value, Label isHole, Label isAfterEnd, Label other, Label done);
    // The address of a field in the entries of a table: first the name, then the value
    Gp fieldAt(uint16_t table, uint16_t name);
    void emitGetField();
    void emitSetField();
    void emitAddField();
    void emitLength();

    void emitNextCursor();
    Gp placeOf(uint16_t cursor);
    void emitCursorKey();
    void emitCursorValue();

    const LoadedFunction& function_;
    const FunctionCode& code_;
    const Helpers& helpers_;
    const SharedCode& shared_;
    const Layout& layout_;
    const Analysis analysis_;
    const std::unique_ptr<Assembler> asm_;
    const RegisterRoles& roles_;
    const Homes savedHomes_; // the ones that survive calls to C++

    std::vector<int8_t> homes_;       // the index of the home of every register, or -1
    std::vector<uint16_t> residents_; // the register that every home belongs to
    // Homes that are right at the start of every block. For the start of a loop they are chosen in advance, and every way
    // there has to load them. For other blocks they are what all ways have in common.
    std::vector<Homes> homesAt_;
    std::vector<bool> startsLoop_; // for every block

    std::vector<Label> blocks_;
    std::vector<Label> handlers_;
    Label prepared_; // in the prologue, when all parameters have a value
    Label body_;
    Label missingArguments_, tooDeep_, failed_, returned_; // ways out
    std::vector<SlowPath> slowPaths_;
    std::vector<std::function<void()>> detours_; // write code for less common cases that still do not need C++

    // While going through the instructions
    uint32_t position_ = 0;
    const Instruction* current_ = nullptr;
    bool isReachable_ = true;
    bool isSlowPathOpen_ = false; // whether the instruction has a slow path
    Homes cached_ = 0;            // homes that are right at this place
    std::vector<Fact> facts_;
    std::vector<size_t> room_; // for a register with a new table: how many fields surely still fit into it
};

}
