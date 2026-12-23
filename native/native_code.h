#pragma once

#include "native/code_memory.h"
#include "native/layout.h"
#include "vm/execution_state.h"

#include <array>
#include <cstdint>
#include <memory>
#include <span>
#include <utility>
#include <vector>

namespace gay::native {

// What a helper says about an instruction that it has run. Machine code looks at the whole register, so it is as wide.
enum class Outcome : uint64_t {
    Failed, // the VM keeps the error
    Done,
    Jumped, // the next instruction is the target of the jump
};

// C++ functions for everything that machine code does not do itself. They get the instruction that is running, and need
// `top` in the ExecutionState to be right.
struct Helpers {
    std::array<Outcome (*)(ExecutionState*, const Instruction*), std::to_underlying(Opcode::Rethrow) + 1> perform;
    // Run a call and return where to go on, or nullptr after an error. The result of a builtin is in `returned`.
    const void* (*call)(ExecutionState*, const Instruction*);
    const void* (*callDynamic)(ExecutionState*, const Instruction*);
    // For a function that has just been called: sets all registers but the parameters to their first value.
    void (*prepareRegisters)(ExecutionState*);
    // For a function without room for its registers or its frame, or if the script has to stop: removes it and fails.
    void (*failCall)(ExecutionState*);
};

// How machine code gave the control back
enum class Exit : uint32_t {
    Called,   // the top frame is a function without machine code
    Returned, // the function below the last one gets `returned`. It has no machine code, or it is the end of the run.
    Failed,   // the VM keeps the error
};

// The places in the code that all functions share
struct SharedCode {
    const void* enter; // Exit(ExecutionState*, const void* where)
    // Machine code jumps here to give the control back.
    const void* called;
    const void* returned; // the result is in the first free double
    const void* failed;
};

// All machine code of a VM. Functions run on the frames and registers of the VM, not on the stack of the processor. So
// they can call and return in any combination with interpreted functions, and errors and the collector see everything.
class NativeCode {
public:
    // Returns nullptr if there is no machine code for this computer.
    static std::unique_ptr<NativeCode> create(const Helpers& helpers);

    // Functions that are too large do not get machine code.
    void compile(std::span<LoadedFunction* const> functions);
    // Goes on where the top frame says.
    Exit enter(ExecutionState& state) const;
    const void* endOfRun() const { return shared_.returned; }
    // For helpers.call
    const void* called() const { return shared_.called; }

private:
    NativeCode(const Helpers& helpers, const Layout& layout) : helpers_(helpers), layout_(layout) {}

    const Helpers& helpers_;
    const Layout layout_;
    SharedCode shared_{};
    std::vector<CodeMemory> memory_;
};

}
