#pragma once

#include "bytecode/program.h"
#include "vm/execution_state.h"
#include "vm/handles.h"
#include "vm/heap.h"

#include <array>
#include <deque>
#include <functional>
#include <memory>
#include <optional>
#include <random>
#include <span>
#include <string>
#include <unordered_map>
#include <vector>

namespace gay::native {
class NativeCode;
}

namespace gay {

class VirtualMachine {
public:
    using Output = std::function<void(std::string_view line)>;
    using Input = std::function<std::optional<std::string>(std::string_view prompt)>; // empty if there are no more lines
    using Sleep = std::function<void(double seconds)>;

    VirtualMachine(Output output, Input input, Sleep sleep);
    ~VirtualMachine();

    // Loads the functions that are not loaded yet. The REPL adds some with every line.
    void load(const Program& program);
    // Runs a function without arguments to its end. Throws a RuntimeError if an error is not handled.
    Value run(uint32_t functionIndex);

    // ─── For a program around the VM ───

    // Whether some code waits for a function that it has called
    bool isRunning() const { return state_.top != frames_.get() || builtinTop_ != stack_.get(); }
    // The value of a global name
    Value global(uint32_t slot) const { return slot < globals_.size() ? globals_[slot] : Value(); }
    // Only while nothing runs, because machine code remembers where the globals are
    void setGlobal(uint32_t slot, Value value);
    // Like call, but the compiler has not checked the arguments.
    Value callChecked(Value function, std::span<const Value> arguments) { return call(function, arguments, true); }
    // Makes all code fail at its next call or round of a loop until allowRunning, see Compiler::makeStoppable. Other
    // threads and signal handlers can use this.
    void stop() { state_.stackEnd.store(nullptr, std::memory_order_relaxed); }
    void allowRunning();
    bool isStopping() const { return !state_.stackEnd.load(std::memory_order_relaxed); }
    Handles& handles() { return handles_; }
    // The string for the name of a field. It is found faster if it is the same one as in the source.
    Value nameOf(std::string_view name);
    // Like `표[key]`. Also gets the methods of an object.
    Value getPublic(Value object, Value key) {
        return object.isInstance() ? object.instance()->readPublic(key) : getIndex(object, key);
    }

    // ─── For builtin functions ───

    void writeLine(std::string_view line) { output_(line); }
    std::optional<std::string> readLine(std::string_view prompt) { return input_(prompt); }
    void sleep(double seconds) { sleep_(seconds); }
    Heap& heap() { return heap_; }
    std::mt19937_64& random() { return random_; }

    // Calls a function to its end. This can run any code: it may change tables, collect garbage and throw a RuntimeError.
    // The arguments stay alive during the call. Other new values need keep.
    template <size_t Count>
    Value call(Value function, const Value (&arguments)[Count]) {
        return call(function, std::span<const Value, Count>(arguments), false);
    }
    // Keeps a value alive until the running builtin function returns. It can be replaced through the reference.
    Value& keep(Value value);

    static Value lengthOf(Value value);
    static void requireStringSize(size_t size); // throws if a string cannot be that long
    // One character as a string. The common ones are shared.
    Value newCharacter(std::string_view character);
    // Like `표[key] = value` in the language, including the errors for keys that are not allowed
    void setIndex(Value object, Value key, Value value);
    // Every instruction that allocates ends with this. All live values are in registers at that point.
    void collectIfNeeded() {
        if (heap_.shouldCollect()) [[unlikely]] collectGarbage();
    }

private:
    friend struct NativeSupport;

    static constexpr size_t StackSize = 1 << 20;

    struct FreeDeleter {
        void operator()(void* memory) const { std::free(memory); }
    };

    // What an instruction needs from the call that it belongs to
    struct Activation {
        const Instruction* next;
        Value* registers;
        const FunctionCode* code;
        const Value* constants;
        uint32_t* fieldHints;

        explicit Activation(const Frame& frame);
    };

    template <size_t Count>
    Value call(Value function, std::span<const Value, Count> arguments, bool isChecked);
    // Runs the top frame and everything it calls, until `stop` is the top frame. Returns the result.
    Value runUntil(Frame* stop);
    void handleError(Frame* stop); // throws it if no frame after `stop` does
    void interpret(); // until machine code goes on, the run ends or there is an error
    void runNative(); // until the interpreter goes on, the run ends or there is an error
    // Runs an instruction of the top frame, which `here` belongs to. op is its opcode.
    // Returns false if the interpreter cannot go on: the top frame is one that it does not run, or there is an error.
    bool perform(Opcode op, const Instruction& i, Activation& here);
    // Fails at the instruction before next.
    bool fail(RuntimeError error, const Instruction* next) {
        state_.top->next = next;
        error_ = std::move(error);
        return false;
    }
    // Starts a call. The arguments are copied later. registers must be free.
    void pushFrame(Closure* closure, Value* registers, uint16_t result);
    // Calls anything but a closure. The arguments are already in the free part of the stack.
    Value callBuiltin(Value callee, Value* arguments, size_t count);
    // For a call that has no room, or is not allowed any more
    [[noreturn]] void failCall() const;
    // Fails if the stack has no room for so many values from top on.
    void requireRoom(const Value* top, size_t count) const {
        if (count > static_cast<size_t>(stack_.get() + StackSize - top)) [[unlikely]] failCall();
    }
    // Reserves a part of the stack.
    Value* claimStack(size_t count) const;
    Value* stackTop() const;
    void checkArguments(); // of the call that just started
    // Goes back to the frame that handles the error. Returns false if none of the frames after `stop` does.
    bool unwind(RuntimeError& error, Frame* stop);
    static const ErrorHandler* findHandler(const Frame& frame);
    std::vector<TraceEntry> captureTrace() const;
    void collectGarbage();
    Value toValue(const Constant& constant);

    [[noreturn]] static void failAccess(const char* action, Value object, Value key);
    // An object that the code knows by its type
    static Instance& instanceIn(Value value) {
        if (!value.isInstance()) [[unlikely]] failInstance(value);
        return *value.instance();
    }
    [[noreturn]] static void failInstance(Value value);
    void growGlobals(size_t size);
    Value getIndex(Value object, Value key);
    // The character at an index, or 보추 if there is none
    Value characterAt(String& string, double index);
    // For strings, and for errors. perform handles tables itself.
    static Value nextCursor(Value subject, Value cursor);
    // perform computes with numbers itself. This handles strings and invalid operands.
    Value add(Value left, Value right);
    // The texts of the values, one after another
    Value join(const Value* registers, std::span<const uint32_t> list);
    // The same, but only the text. It is valid until the next call.
    std::string_view textOf(const Value* registers, std::span<const uint32_t> list);
    static bool isLess(Value left, Value right) {
        if (left.isNumber() && right.isNumber()) [[likely]] return left.number() < right.number();
        return isTextLess(left, right);
    }
    static bool isLessOrEqual(Value left, Value right) {
        if (left.isNumber() && right.isNumber()) [[likely]] return left.number() <= right.number();
        return isTextLessOrEqual(left, right);
    }
    static bool isTextLess(Value left, Value right);
    static bool isTextLessOrEqual(Value left, Value right);
    [[noreturn]] static void failArithmetic(Value left, Value right, const char* operation);

    Output output_;
    Input input_;
    Sleep sleep_;
    std::deque<LoadedFunction> functions_;
    std::vector<std::unique_ptr<LoadedClass>> classes_; // before the heap, because deleting an object needs its 게익체
    Heap heap_;
    // The functions that capture nothing and are used as constants
    std::unordered_map<uint32_t, Value> sharedFunctions_;
    // Equal string constants share one object, so that field names can be compared by address.
    std::unordered_map<std::string, Value> internedStrings_;
    std::array<Value, 128> asciiCharacters_; // created on first use, and kept alive by internedStrings_
    Handles handles_;
    std::vector<Value> globals_;
    const std::span<const NumberFunction> numberFunctions_ = numberFunctions();
    std::mt19937_64 random_;
    std::string joined_; // for join, so that it needs no new memory every time

    std::unique_ptr<Value[], FreeDeleter> stack_;
    std::unique_ptr<Frame[], FreeDeleter> frames_; // the first one is not a call, it is the top if nothing runs
    ExecutionState state_;
    std::unique_ptr<native::NativeCode> native_; // created for the first function that wants it
    // What the top frame failed with, until runUntil handles it. C++ exceptions are slow, so only C++ functions use them.
    std::optional<RuntimeError> error_;
    // The end of the arguments and kept values of the builtin function that is running
    Value* builtinTop_;
    size_t nesting_ = 0; // how many builtin functions are waiting for a function they called
};

}
