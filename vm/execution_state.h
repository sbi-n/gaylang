#pragma once

#include "bytecode/instruction.h"
#include "vm/object.h"

#include <atomic>
#include <cstddef>
#include <cstdint>

namespace gay {

class VirtualMachine;

// A call that is running
struct Frame {
    Closure* closure;
    Value* registers;
    const Instruction* next; // the next instruction; the top frame only updates it for calls and errors
    // Where the machine code of the function goes on, or nullptr if the interpreter runs it. The frame below a function
    // that C++ code called has the place that ends the run.
    const void* native;
    uint16_t result; // the register of the caller that gets the result
};

// Machine code notices only in the called function that there is no more room for it. Until then it writes up to this
// many arguments and frames behind the end.
constexpr size_t SpareValues = 256;
constexpr size_t SpareFrames = 1;

// Where a program is. Machine code reads and writes this, too.
struct ExecutionState {
    VirtualMachine* vm = nullptr;
    Frame* top = nullptr;       // the call that is running
    Frame* lastFrame = nullptr; // there is no room for another one after this
    // The registers of a function must end before this. If it is empty, the script has to stop: then every call fails, and
    // so does CheckStop. Another thread may want that.
    std::atomic<Value*> stackEnd = nullptr;
    Value* globals = nullptr;
    Value returned; // what the last function returned
};

}
