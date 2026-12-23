#include "vm/vm.h"

#include "library/library.h"
#include "support/numeric.h"
#include "support/utf8.h"
#include "vm/arguments.h"
#include "vm/inspect.h"
#include "vm/native_support.h"
#include "vm/perform.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <functional>
#include <new>
#include <optional>
#include <utility>

namespace gay {

namespace {

constexpr size_t StackSize = 1 << 20;
constexpr size_t MaxFrames = 100'000;
constexpr size_t MaxNesting = 200; // callbacks inside callbacks: each level also takes some of the C++ stack
constexpr size_t MaxStringSize = size_t{1} << 29;

// Sets a variable to its old value at the end of the scope, also after an error.
template <typename T>
class Restored {
public:
    Restored(T& variable, T value) : variable_(variable), old_(std::exchange(variable, value)) {}
    ~Restored() { variable_ = old_; }
    Restored(const Restored&) = delete;
    Restored& operator=(const Restored&) = delete;

private:
    T& variable_;
    T old_;
};

}

VirtualMachine::VirtualMachine(Output output, Input input, Sleep sleep)
    : output_(std::move(output)), input_(std::move(input)), sleep_(std::move(sleep)), random_(std::random_device{}()),
      stack_(static_cast<Value*>(std::malloc((StackSize + SpareValues) * sizeof(Value)))),
      frames_(static_cast<Frame*>(std::malloc((1 + MaxFrames + SpareFrames) * sizeof(Frame)))), builtinTop_(stack_.get()) {
    if (!stack_ || !frames_) throw std::bad_alloc();
    state_.vm = this;
    state_.top = frames_.get();
    state_.lastFrame = frames_.get() + MaxFrames;
    allowRunning();
    frames_[0] = {};
    for (const Library& library : libraries()) {
        const std::string prefix = library.name ? std::string(library.name) + "." : "";
        Table* table = heap_.newTable(library.members.size());
        for (const BuiltinDefinition& member : library.members) {
            const Value value = member.function
                                    ? Value(ValueType::Function, heap_.newBuiltin(prefix + member.name, member.function))
                                    : Value(member.constant);
            globals_.push_back(value);
            if (library.name) table->set(heap_.pool(), toValue(std::string(member.name)), value);
        }
        if (library.name) globals_.emplace_back(ValueType::Table, table);
    }
    state_.globals = globals_.data();
}

VirtualMachine::~VirtualMachine() = default;

void VirtualMachine::load(const Program& program) {
    // A constant can be a function that comes later, so all of them get their place first.
    size_t next = functions_.size();
    for (size_t i = next; i < program.functions.size(); i++) functions_.push_back({program.functions[i].get()});
    std::vector<LoadedFunction*> native;
    for (; next < functions_.size(); next++) {
        LoadedFunction& loaded = functions_[next];
        const FunctionCode& code = *loaded.code;
        for (const Constant& constant : code.constants) loaded.constants.push_back(toValue(constant));
        loaded.fieldHints.resize(code.constants.size());
        loaded.initialRegisters.resize((code.registerCount + RegisterBlock - 1) / RegisterBlock * RegisterBlock);
        for (const auto& [reg, constant] : code.pinnedConstants) loaded.initialRegisters[reg] = loaded.constants[constant];

        for (const Instruction& instruction : code.instructions) {
            if (instruction.opcode == Opcode::SetGlobal) growGlobals(static_cast<size_t>(instruction.d()) + 1);
        }
        if (code.isNative) native.push_back(&loaded);
    }
    if (!native.empty()) {
        if (!native_) native_ = native::NativeCode::create(nativeHelpers());
        if (native_) native_->compile(native);
    }

    while (classes_.size() < program.classes.size()) {
        const auto index = static_cast<uint32_t>(classes_.size());
        const ClassDescriptor& descriptor = *program.classes[index];
        std::vector<Value> methods;
        for (const MethodDescriptor& method : descriptor.methods) {
            methods.push_back(method.function ? toValue(FunctionReference{*method.function}) : Value());
        }
        const LoadedClass* parent = descriptor.parent ? classes_[*descriptor.parent].get() : nullptr;
        classes_.push_back(std::make_unique<LoadedClass>(descriptor, index, parent, std::move(methods)));
    }
}

void VirtualMachine::growGlobals(size_t size) {
    if (size <= globals_.size()) return;
    globals_.resize(size);
    state_.globals = globals_.data();
}

void VirtualMachine::setGlobal(uint32_t slot, Value value) {
    growGlobals(size_t{slot} + 1);
    globals_[slot] = value;
}

Value VirtualMachine::nameOf(std::string_view name) {
    const auto known = internedStrings_.find(std::string(name));
    return known == internedStrings_.end() ? heap_.newString(name) : known->second;
}

Value VirtualMachine::toValue(const Constant& constant) {
    if (const auto* number = std::get_if<double>(&constant)) return Value(*number);
    if (const auto* boolean = std::get_if<bool>(&constant)) return Value(*boolean);
    if (const auto* text = std::get_if<std::string>(&constant)) {
        const auto [entry, isNew] = internedStrings_.try_emplace(*text);
        if (isNew) {
            entry->second = heap_.newString(*text);
            entry->second.string()->isInterned = true;
        }
        return entry->second;
    }
    if (const auto* function = std::get_if<FunctionReference>(&constant)) {
        const auto [entry, isNew] = sharedFunctions_.try_emplace(function->index);
        if (isNew) entry->second = {ValueType::Function, heap_.newClosure(&functions_[function->index], 0)};
        return entry->second;
    }
    return {};
}

void VirtualMachine::allowRunning() {
    state_.stackEnd.store(stack_.get() + StackSize, std::memory_order_relaxed);
}

Value VirtualMachine::run(uint32_t functionIndex) {
    state_.top = frames_.get();
    pushFrame(heap_.newClosure(&functions_[functionIndex], 0), stack_.get(), 0);
    return runUntil(frames_.get());
}

Value VirtualMachine::runUntil(Frame* stop) {
    const void* const end = native_ ? native_->endOfRun() : this; // without machine code, only its presence matters
    const Restored native(stop->native, end);
    while (true) {
        std::optional<RuntimeError> error;
        try {
            return execute(stop);
        } catch (RuntimeError& thrown) {
            error = std::move(thrown);
        }
        if (!unwind(*error, stop)) throw std::move(*error);
    }
}

// ─── Calls and errors ────────────────────────────────

Value* VirtualMachine::stackTop() const {
    const Frame& top = *state_.top;
    if (&top == frames_.get()) return builtinTop_;
    return std::max(builtinTop_, top.registers + top.closure->function->code->registerCount);
}

Value* VirtualMachine::claimStack(size_t count) const {
    Value* const top = stackTop();
    if (count > static_cast<size_t>(stack_.get() + StackSize - top)) [[unlikely]] failCall();
    return top;
}

void VirtualMachine::failCall() const {
    if (!isStopping()) throw RuntimeError("Too many nested calls, check for endless recursion");
    RuntimeError error("The script was stopped");
    error.isFinal = true;
    throw error;
}

Value VirtualMachine::callBuiltin(Value callee, Value* arguments, size_t count) {
    const BuiltinFunction* builtin = asBuiltin(callee);
    if (!builtin) throw RuntimeError("This value cannot be called: " + summarize(callee));
    const Restored top(builtinTop_, arguments + count);
    return builtin->code(*this, Arguments(*builtin, {arguments, count}));
}

Value VirtualMachine::call(Value function, std::span<const Value> arguments, bool isChecked) {
    Value* const values = claimStack(arguments.size());
    std::ranges::copy(arguments, values);
    Closure* closure = asClosure(function);
    if (!closure) return callBuiltin(function, values, arguments.size());

    if (nesting_ >= MaxNesting) throw RuntimeError("Too many nested callbacks of builtin functions");
    const Restored top(builtinTop_, values + arguments.size());
    const Restored nesting(nesting_, nesting_ + 1);
    Frame* const stop = state_.top;
    pushFrame(closure, builtinTop_, 0);
    const size_t passed = std::min<size_t>(arguments.size(), closure->function->code->parameterCount);
    std::copy_n(values, passed, state_.top->registers);
    if (isChecked) checkArguments();
    return runUntil(stop);
}

Value& VirtualMachine::keep(Value value) {
    if (builtinTop_ == stack_.get() + StackSize) failCall();
    *builtinTop_ = value;
    return *builtinTop_++;
}

void VirtualMachine::checkArguments() {
    const Frame& frame = *state_.top;
    const FunctionCode& code = *frame.closure->function->code;
    for (size_t i = 0; i < code.parameterGuards.size(); i++) {
        if (!code.parameterGuards[i]) continue;
        const TypeGuard& guard = code.guards[*code.parameterGuards[i]];
        if (matches(guard, frame.registers[i])) continue;
        state_.top--; // the caller made the mistake
        const size_t number = code.hasSelf ? i : i + 1; // like in `:옮기기(1, 2)`
        const std::string argument = number == 0 ? "`나`" : "argument " + std::to_string(number);
        failGuard(guard, frame.registers[i], "Wrong " + argument + " for `" + code.name + "`");
    }
}

const ErrorHandler* VirtualMachine::findHandler(const Frame& frame) {
    const FunctionCode& code = *frame.closure->function->code;
    const auto pc = static_cast<uint32_t>(frame.next - code.instructions.data()) - 1;
    const auto found = std::ranges::find_if(code.handlers, [&](const ErrorHandler& handler) {
        return pc >= handler.begin && pc < handler.end;
    });
    return found == code.handlers.end() ? nullptr : &*found;
}

bool VirtualMachine::unwind(RuntimeError& error, Frame* stop) {
    Frame* catcher = error.isFinal ? frames_.get() : state_.top;
    while (catcher != frames_.get() && !findHandler(*catcher)) catcher--;
    const ErrorHandler* handler = catcher == frames_.get() ? nullptr : findHandler(*catcher);
    // The frames up to stop wait for a builtin function, which gets the error first.
    const bool isHandledHere = catcher > stop;
    if ((!isHandledHere || handler->isCleanup) && error.trace.empty()) error.trace = captureTrace();
    state_.top = std::max(catcher, stop);
    if (!isHandledHere) return false;

    Frame& frame = *catcher;
    Value& received = frame.registers[handler->errorRegister];
    if (handler->isCleanup) {
        received = Value(ValueType::Box, heap_.newPendingError(std::move(error)));
    } else {
        received = error.thrown ? *error.thrown : heap_.newString(error.message);
    }
    const LoadedFunction& function = *frame.closure->function;
    frame.next = function.code->instructions.data() + handler->target;
    frame.native = function.nativeBody ? function.nativeHandlers[handler - function.code->handlers.data()] : nullptr;
    return true;
}

std::vector<TraceEntry> VirtualMachine::captureTrace() const {
    std::vector<TraceEntry> trace;
    for (const Frame* frame = state_.top; frame != frames_.get(); frame--) {
        const FunctionCode& code = *frame->closure->function->code;
        const size_t pc = frame->next == code.instructions.data() ? 0 : frame->next - code.instructions.data() - 1;
        Origin origin = code.origins[pc];
        while (origin.inlinedCall != NotInlined) {
            const InlinedCall& call = code.inlinedCalls[origin.inlinedCall];
            const FunctionCode& inlined = *functions_[call.function].code;
            trace.push_back({inlined.name, inlined.source, origin.span});
            origin = call.origin;
        }
        trace.push_back({code.name, code.source, origin.span});
    }
    return trace;
}

void VirtualMachine::collectGarbage() {
    heap_.collect([this](const auto& mark) {
        for (const Value value : globals_) mark(value);
        for (const auto& [text, value] : internedStrings_) mark(value);
        for (const auto& [index, function] : sharedFunctions_) mark(function);
        handles_.visitValues(mark);
        for (const Frame* frame = state_.top; frame != frames_.get(); frame--) mark({ValueType::Function, frame->closure});
        for (const Value* value = stack_.get(); value < stackTop(); value++) mark(*value);
    });
}

// ─── Operators ─────────────────────────────────────────────

void VirtualMachine::failArithmetic(Value left, Value right, const char* operation) {
    const Value wrong = left.isNumber() ? right : left;
    throw RuntimeError(std::string("`") + operation + "` needs numbers, got " + summarize(wrong));
}

Value VirtualMachine::add(Value left, Value right) {
    const auto isJoinable = [](Value value) {
        return value.isString() || value.isNumber() || value.type() == ValueType::Boolean;
    };
    if ((left.isString() || right.isString()) && isJoinable(left) && isJoinable(right)) {
        const Value values[] = {left, right};
        constexpr uint32_t list[] = {0, 1};
        return join(values, list);
    }
    throw RuntimeError("`+` cannot be used on " + summarize(left) + " and " + summarize(right));
}

Value VirtualMachine::join(const Value* registers, std::span<const uint32_t> list) {
    const Value first = registers[list.front()];
    if (!first.isString()) return heap_.newString(textOf(registers, list));
    const String& start = *first.string();
    const Value second = registers[list.back()];
    const bool isPair = list.size() == 2 && second.isString();
    const std::string_view rest = isPair ? second.string()->text : textOf(registers, list.subspan(1));
    requireStringSize(start.text.size() + rest.size());
    return heap_.join(start, rest);
}

std::string_view VirtualMachine::textOf(const Value* registers, std::span<const uint32_t> list) {
    constexpr size_t MaxKept = 1 << 20;
    if (joined_.capacity() > MaxKept) joined_ = {};
    joined_.clear();
    for (const uint32_t part : list) appendDisplay(joined_, registers[part]);
    requireStringSize(joined_.size());
    return joined_;
}

void VirtualMachine::requireStringSize(size_t size) {
    if (size > MaxStringSize) throw RuntimeError("The string is too long");
}

bool VirtualMachine::isTextLess(Value left, Value right) {
    if (left.isString() && right.isString()) return left.string()->text < right.string()->text;
    throw RuntimeError("Cannot compare " + summarize(left) + " and " + summarize(right));
}

bool VirtualMachine::isTextLessOrEqual(Value left, Value right) {
    if (left.isString() && right.isString()) return left.string()->text <= right.string()->text;
    throw RuntimeError("Cannot compare " + summarize(left) + " and " + summarize(right));
}

Value VirtualMachine::lengthOf(Value value) {
    if (value.isTable()) return Value(static_cast<double>(value.table()->length()));
    if (value.isString()) return Value(static_cast<double>(value.string()->length()));
    if (value.isBuffer()) return Value(static_cast<double>(value.buffer()->size));
    throw RuntimeError("`len` needs a string, a table or a buffer, got " + summarize(value));
}

void VirtualMachine::failAccess(const char* action, Value object, Value key) {
    const std::string name = key.isString() ? std::string(key.string()->text) : summarize(key);
    throw RuntimeError(std::string("Cannot ") + action + " `" + name + "` of " + summarize(object) + ", which is not a table");
}

void VirtualMachine::failInstance(Value value) {
    throw RuntimeError("Expected an object of a `게익체`, got " + summarize(value));
}

Value VirtualMachine::getIndex(Value object, Value key) {
    if (object.isTable()) return object.table()->get(key);
    if (object.isInstance()) return object.instance()->readChecked(key);
    if (object.isString() && key.isNumber()) return characterAt(*object.string(), key.number());
    failAccess("read", object, key);
}

Value VirtualMachine::characterAt(String& string, double index) {
    if (!(index >= 0 && index < static_cast<double>(string.length())) || std::floor(index) != index) return {};
    const size_t offset = string.offsetOf(static_cast<size_t>(index));
    return newCharacter(string.text.substr(offset, utf8::decode(string.text, offset).length));
}

Value VirtualMachine::newCharacter(std::string_view character) {
    const auto first = static_cast<unsigned char>(character.front());
    if (first >= asciiCharacters_.size()) return heap_.newString(character);
    Value& shared = asciiCharacters_[first];
    if (shared.isNull()) shared = toValue(std::string(character));
    return shared;
}

Value VirtualMachine::nextCursor(Value subject, Value cursor) {
    if (subject.isTable()) throw RuntimeError("Keys were added to this table or moved while iterating over it");
    if (!subject.isString()) throw RuntimeError("Only tables and strings can be iterated, got " + summarize(subject));
    const double next = cursor.isNull() ? 0 : cursor.number() + 1;
    return next < lengthOf(subject).number() ? Value(next) : Value();
}

void VirtualMachine::setIndex(Value object, Value key, Value value) {
    if (object.isInstance()) return object.instance()->writeChecked(key, value);
    if (!object.isTable()) failAccess("write", object, key);
    if (key.isNull()) throw RuntimeError("`보추` cannot be a key");
    if (key.isNumber() && std::isnan(key.number())) throw RuntimeError("`난` cannot be a key");
    object.table()->set(heap_.pool(), key, value);
}

// ─── Execution ─────────────────────────────────────────────

Value VirtualMachine::execute(Frame* stop) {
    while (state_.top != stop) {
        if (state_.top->native) {
            runNative(stop);
        } else {
            interpret();
        }
    }
    return state_.returned;
}

void VirtualMachine::runNative(Frame* stop) {
    switch (native_->enter(state_)) {
        case native::Exit::Called: break;
        case native::Exit::Returned:
            // At the end of a run, C++ code gets the result.
            if (!state_.top->native) state_.top->registers[state_.top[1].result] = state_.returned;
            break;
        case native::Exit::Failed: {
            RuntimeError error = std::move(*std::exchange(nativeError_, std::nullopt));
            if (!unwind(error, stop)) throw error;
            break;
        }
    }
}

void VirtualMachine::interpret() {
    Activation here(*state_.top);
    try {
        while (true) {
            const Instruction& i = *here.next++;
            if (i.opcode > Opcode::Rethrow) std::unreachable(); // saves a range check per instruction
            if (!perform(i.opcode, i, here)) return;
        }
    } catch (const RuntimeError&) {
        // The frames know where it happened.
        state_.top->next = here.next;
        throw;
    } catch (const std::bad_alloc&) {
        state_.top->next = here.next;
        throw RuntimeError("Out of memory");
    }
}

}
