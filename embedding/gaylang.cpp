// The interface for other programs. gaylang.h describes it.

#include "gaylang.h"

#include "compiler/compiler.h"
#include "support/paths.h"
#include "support/terminal.h"
#include "vm/arguments.h"
#include "vm/inspect.h"
#include "vm/type_guard.h"
#include "vm/vm.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstring>
#include <deque>
#include <exception>
#include <limits>
#include <new>
#include <optional>
#include <string>
#include <utility>
#include <vector>

using namespace gay;

namespace {

Value toOurs(gay_Value value) {
    return Value::fromBits(value.bits);
}

gay_Value toTheirs(Value value) {
    return {value.bits()};
}

// Memory for the arguments of a call. A few of them need no allocation.
template <typename T>
class ArgumentList {
public:
    explicit ArgumentList(size_t size) : size_(size) {
        if (size > few_.size()) many_.resize(size);
    }

    T* data() { return many_.empty() ? few_.data() : many_.data(); }
    T& operator[](size_t i) { return data()[i]; }
    std::span<const T> values() { return {data(), size_}; }

private:
    size_t size_;
    std::array<T, 8> few_{};
    std::vector<T> many_;
};

// A function of the other program
struct HostFunction {
    gay_VM* vm;
    gay_Function code;
    void* context;
    Compiler::Definition definition;
};

// Problems that the compiler has found
struct CompileError {
    std::string text;
};

}

struct gay_VM {
    Compiler compiler;
    VirtualMachine machine;
    std::deque<HostFunction> functions; // the VM keeps their addresses
    gay_Print print = nullptr;
    void* printContext = nullptr;

    std::string message;                 // for gay_error
    std::optional<RuntimeError> failure; // the same, for gay_fail
    std::optional<RuntimeError> thrown;  // what the running function of the other program fails with

    gay_VM()
        : machine([this](std::string_view line) { writeLine(std::string(line)); }, terminal::readLine,
                  [this](double seconds) { sleep(seconds); }) {
        compiler.makeStoppable();
    }

    // Runs the body of a function of the interface. No exception may leave it, since the caller can be written in C.
    // Everything that the other program has is held, so this is a good moment to collect garbage.
    template <typename Body>
    bool attempt(Body body) {
        try {
            machine.collectIfNeeded();
            body();
            return true;
        } catch (RuntimeError& error) {
            std::string text = render(error);
            fail(std::move(text), std::move(error));
        } catch (CompileError& error) {
            fail(error.text, RuntimeError(error.text));
        } catch (const std::bad_alloc&) {
            fail("Out of memory", RuntimeError("Out of memory"));
        }
        return false;
    }

    // Everything that the other program gets goes through this.
    gay_Value give(Value value) { return toTheirs(machine.handles().hold(value)); }

    void requireIdle(const std::string& function) const {
        if (machine.isRunning()) throw RuntimeError("`" + function + "` cannot be used while a script is running");
    }

    void run(const char* path) {
        requireIdle("gay_run");
        machine.allowRunning();
        const auto entryPoints = compiler.compileFile(pathFrom(path));
        std::string problems = render(compiler.diagnostics());
        if (!entryPoints) throw CompileError{std::move(problems)};
        machine.load(compiler.program());
        try {
            for (const uint32_t entryPoint : *entryPoints) machine.run(entryPoint);
        } catch (...) {
            compiler.discardNewModules();
            throw;
        }
        setMessage(std::move(problems));
    }

    void define(const Compiler::Definition& definition, Value value) {
        const auto [slot, library] = compiler.declare(definition);
        machine.setGlobal(slot, value);
        if (!library) return;
        if (machine.global(*library).isNull()) {
            machine.setGlobal(*library, {ValueType::Table, machine.heap().newTable()});
        }
        machine.setIndex(machine.global(*library), machine.nameOf(definition.name), value);
    }

    Compiler::Definition readDefinition(const char* name, const char* type) {
        requireIdle("gay_define");
        std::optional<Compiler::Definition> definition = compiler.readDefinition(name, type);
        if (!definition) throw CompileError{render(compiler.diagnostics())};
        return std::move(*definition);
    }

private:
    void writeLine(const std::string& line) const {
        if (print) return print(printContext, line.c_str(), line.size());
        terminal::writeLine(line);
    }

    // Looks again and again whether the script has to stop.
    void sleep(double seconds) const {
        using Seconds = std::chrono::duration<double>;
        constexpr Seconds Longest(0.01);
        const auto begin = std::chrono::steady_clock::now();
        while (!machine.isStopping()) {
            const Seconds rest = Seconds(seconds) - (std::chrono::steady_clock::now() - begin);
            if (!(rest.count() > 0)) return;
            terminal::sleepFor(std::min(rest, Longest).count());
        }
    }

    void setMessage(std::string text) {
        message = std::move(text);
        if (message.ends_with('\n')) message.pop_back();
    }

    void fail(std::string text, RuntimeError error) {
        Handles& handles = machine.handles();
        if (error.thrown) handles.keep(*error.thrown);
        if (failure && failure->thrown) handles.release(*failure->thrown);
        setMessage(std::move(text));
        failure = std::move(error);
    }
};

namespace {

bool fits(const TypeGuard& rule, Value value) {
    return rule.typeName.empty() || matches(rule, value);
}

// What a function gets stays alive until it returns.
class CallScope {
public:
    explicit CallScope(Handles& handles) : handles_(handles), count_(handles.heldCount()) {}
    ~CallScope() { handles_.reduceTo(count_); }
    CallScope(const CallScope&) = delete;
    CallScope& operator=(const CallScope&) = delete;

private:
    Handles& handles_;
    size_t count_;
};

// Every function of the other program is a builtin function with this code.
Value callHost(VirtualMachine& machine, const Arguments& arguments) {
    const auto& function = *static_cast<const HostFunction*>(arguments.callee().data);
    const Compiler::Definition& definition = function.definition;
    const std::string& name = arguments.callee().name;
    const size_t declared = definition.parameters.size();
    const size_t count = definition.rest ? std::max(arguments.size(), declared) : declared;
    ArgumentList<gay_Value> values(count);
    for (size_t i = 0; i < count; i++) {
        // The compiler checks most calls, but not those of an `아무거나`.
        const TypeGuard& rule = i < declared ? definition.parameters[i] : *definition.rest;
        if (!fits(rule, arguments[i])) {
            failGuard(rule, arguments[i], "Wrong argument " + std::to_string(i + 1) + " for `" + name + "`");
        }
        values[i] = toTheirs(arguments[i]);
    }

    gay_VM& vm = *function.vm;
    const CallScope scope(machine.handles());
    vm.thrown.reset();
    Value returned;
    try {
        returned = toOurs(function.code(&vm, values.data(), count, function.context));
    } catch (const std::exception& exception) { // if the other program is written in C++
        throw RuntimeError(exception.what());
    }
    if (vm.thrown) throw std::move(*std::exchange(vm.thrown, std::nullopt));
    if (!fits(definition.result, returned)) failGuard(definition.result, returned, "Wrong result of `" + name + "`");
    return returned;
}

}

// ─── The VM ────────────────────────────────────────────────

gay_VM* gay_open() {
    try {
        return new gay_VM;
    } catch (const std::bad_alloc&) {
        return nullptr;
    }
}

void gay_close(gay_VM* vm) {
    delete vm;
}

void gay_useNative(gay_VM* vm) {
    vm->compiler.makeNative();
}

void gay_onPrint(gay_VM* vm, gay_Print print, void* context) {
    vm->print = print;
    vm->printContext = context;
}

const char* gay_error(const gay_VM* vm) {
    return vm->message.c_str();
}

// ─── Scripts ───────────────────────────────────────────────

bool gay_run(gay_VM* vm, const char* path) {
    return vm->attempt([&] { vm->run(path); });
}

bool gay_addFile(gay_VM* vm, const char* path, const char* text) {
    return vm->attempt([&] { vm->compiler.addFile(pathFrom(path), text); });
}

bool gay_share(gay_VM* vm, const char* path) {
    return vm->attempt([&] {
        vm->requireIdle("gay_share");
        if (!vm->compiler.isCompiled(pathFrom(path))) vm->run(path);
        vm->compiler.share(pathFrom(path));
    });
}

bool gay_getExport(gay_VM* vm, const char* path, const char* name, const char* type, gay_Value* value) {
    *value = gay_null();
    return vm->attempt([&] {
        const auto found = vm->compiler.findExport(pathFrom(path), name, type ? std::optional<std::string>(type) : std::nullopt);
        if (!found) throw CompileError{render(vm->compiler.diagnostics())};
        const Value current = vm->machine.global(found->slot);
        if (!fits(found->rule, current)) throw RuntimeError("`" + std::string(name) + "` has no value yet"); // its file still runs
        *value = vm->give(current);
    });
}

bool gay_call(gay_VM* vm, gay_Value function, const gay_Value* arguments, size_t count, gay_Value* result) {
    Value returned;
    const bool hasReturned = vm->attempt([&] {
        if (!vm->machine.isRunning()) vm->machine.allowRunning();
        ArgumentList<Value> values(count);
        for (size_t i = 0; i < count; i++) values[i] = toOurs(arguments[i]);
        returned = vm->machine.callChecked(toOurs(function), values.values());
    });
    if (!result) return hasReturned;
    if (!hasReturned) {
        const RuntimeError& error = *vm->failure;
        returned = error.thrown ? *error.thrown : vm->machine.heap().newString(error.message);
    }
    *result = vm->give(returned);
    return hasReturned;
}

void gay_stop(gay_VM* vm) {
    vm->machine.stop();
}

// ─── Names for the scripts ─────────────────────────────────

bool gay_define(gay_VM* vm, const char* name, const char* type, gay_Function function, void* context) {
    return vm->attempt([&] {
        Compiler::Definition definition = vm->readDefinition(name, type);
        if (!definition.isFunction) {
            throw RuntimeError("`" + std::string(name) + "` is a function, but its type is not: `" + type + "`");
        }
        const HostFunction& added = vm->functions.emplace_back(vm, function, context, std::move(definition));
        vm->define(added.definition, {ValueType::Function, vm->machine.heap().newBuiltin(name, callHost, &added)});
    });
}

bool gay_defineValue(gay_VM* vm, const char* name, const char* type, gay_Value value) {
    return vm->attempt([&] {
        const Compiler::Definition definition = vm->readDefinition(name, type);
        if (!fits(definition.rule, toOurs(value))) {
            failGuard(definition.rule, toOurs(value), "Wrong value for `" + std::string(name) + "`");
        }
        vm->define(definition, toOurs(value));
    });
}

gay_Value gay_fail(gay_VM* vm, const char* message) {
    if (message || !vm->failure) {
        vm->thrown.emplace(std::string(message ? message : "Unknown error"));
    } else {
        vm->thrown = vm->failure;
        if (vm->thrown->thrown) vm->give(*vm->thrown->thrown);
    }
    return gay_null();
}

// ─── Values ────────────────────────────────────────────────

gay_Type gay_typeOf(gay_Value value) {
    switch (toOurs(value).type()) {
        case ValueType::Null:
        case ValueType::Box: return GAY_NULL; // no script ever sees a box
        case ValueType::Boolean: return GAY_BOOLEAN;
        case ValueType::Number: return GAY_NUMBER;
        case ValueType::String: return GAY_STRING;
        case ValueType::Buffer: return GAY_BUFFER;
        case ValueType::Table: return GAY_TABLE;
        case ValueType::Function: return GAY_FUNCTION;
        case ValueType::Instance: return GAY_OBJECT;
    }
    std::unreachable();
}

gay_Value gay_null() {
    return toTheirs(Value());
}

gay_Value gay_boolean(bool value) {
    return toTheirs(Value(value));
}

gay_Value gay_number(double value) {
    // Some NaN would look like another value.
    return toTheirs(Value(value == value ? value : std::numeric_limits<double>::quiet_NaN()));
}

gay_Value gay_string(gay_VM* vm, const char* text) {
    return gay_stringOfLength(vm, text, std::char_traits<char>::length(text));
}

gay_Value gay_stringOfLength(gay_VM* vm, const char* text, size_t length) {
    Value created;
    vm->attempt([&] {
        VirtualMachine::requireStringSize(length);
        created = vm->machine.heap().newString({text, length});
    });
    return vm->give(created);
}

gay_Value gay_table(gay_VM* vm) {
    Value created;
    vm->attempt([&] { created = {ValueType::Table, vm->machine.heap().newTable()}; });
    return vm->give(created);
}

gay_Value gay_buffer(gay_VM* vm, const void* bytes, size_t length) {
    Value created;
    vm->attempt([&] {
        if (length > Buffer::MaxSize) throw RuntimeError("The buffer is too large");
        Buffer* const buffer = vm->machine.heap().newBuffer(length);
        if (bytes) std::memcpy(buffer->begin(), bytes, length);
        created = {ValueType::Buffer, buffer};
    });
    return vm->give(created);
}

bool gay_toBoolean(gay_Value value) {
    return toOurs(value).isTruthy();
}

double gay_toNumber(gay_Value value) {
    return toOurs(value).isNumber() ? toOurs(value).number() : 0;
}

const char* gay_toString(gay_VM* vm, gay_Value value, size_t* length) {
    std::string_view text;
    vm->attempt([&] {
        Heap& heap = vm->machine.heap();
        Value source = toOurs(value);
        if (!source.isString()) {
            std::string shown;
            appendDisplay(shown, source);
            source = heap.newString(shown);
        }
        text = source.string()->text;
        if (!source.string()->endsWithZero()) {
            source = heap.newString(text, std::string_view("\0", 1));
            text = source.string()->text;
            text.remove_suffix(1);
        }
        vm->give(source);
    });
    if (length) *length = text.size();
    return text.data() ? text.data() : "";
}

void* gay_toBytes(gay_Value value, size_t* length) {
    Buffer* const buffer = toOurs(value).isBuffer() ? toOurs(value).buffer() : nullptr;
    if (length) *length = buffer ? buffer->size : 0;
    return buffer ? buffer->begin() : nullptr;
}

// ─── Tables and objects ────────────────────────────────────

gay_Value gay_get(gay_VM* vm, gay_Value table, gay_Value key) {
    Value found;
    vm->attempt([&] { found = vm->machine.getPublic(toOurs(table), toOurs(key)); });
    return vm->give(found);
}

gay_Value gay_getField(gay_VM* vm, gay_Value table, const char* name) {
    Value found;
    vm->attempt([&] { found = vm->machine.getPublic(toOurs(table), vm->machine.nameOf(name)); });
    return vm->give(found);
}

bool gay_set(gay_VM* vm, gay_Value table, gay_Value key, gay_Value value) {
    return vm->attempt([&] { vm->machine.setIndex(toOurs(table), toOurs(key), toOurs(value)); });
}

bool gay_setField(gay_VM* vm, gay_Value table, const char* name, gay_Value value) {
    return vm->attempt([&] { vm->machine.setIndex(toOurs(table), vm->machine.nameOf(name), toOurs(value)); });
}

size_t gay_length(gay_Value value) {
    const Value ours = toOurs(value);
    const bool hasLength = ours.isTable() || ours.isString() || ours.isBuffer();
    return hasLength ? static_cast<size_t>(VirtualMachine::lengthOf(ours).number()) : 0;
}

bool gay_next(gay_VM* vm, gay_Value table, gay_Value* position, gay_Value* key, gay_Value* value) {
    Value next;
    vm->attempt([&] {
        if (!toOurs(table).isTable()) throw RuntimeError("Only tables can be iterated, got " + summarize(toOurs(table)));
        const Table& entries = *toOurs(table).table();
        if (!entries.isCursorValid(toOurs(*position))) {
            throw RuntimeError("Keys were added to this table or moved while iterating over it");
        }
        next = entries.nextCursor(toOurs(*position));
        if (next.isNull()) return;
        *position = toTheirs(next);
        *key = vm->give(entries.keyAt(next));
        *value = vm->give(entries.valueAt(next));
    });
    return !next.isNull();
}

// ─── How long values live ──────────────────────────────────

size_t gay_openScope(gay_VM* vm) {
    return vm->machine.handles().heldCount();
}

void gay_closeScope(gay_VM* vm, size_t scope) {
    vm->machine.handles().reduceTo(scope);
}

gay_Value gay_keep(gay_VM* vm, gay_Value value) {
    vm->machine.handles().keep(toOurs(value));
    return value;
}

void gay_release(gay_VM* vm, gay_Value value) {
    vm->machine.handles().release(toOurs(value));
}
