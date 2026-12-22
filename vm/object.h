#pragma once

#include "bytecode/program.h"
#include "library/library.h"
#include "vm/pool.h"
#include "vm/value.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace gay {

enum class ObjectKind : uint8_t { String, Table, Closure, Builtin, Instance, Box, PendingError };

// The header of everything on the heap. Heap creates and deletes these.
struct Object {
    const ObjectKind kind;
    bool isMarked = false;
    Object* next = nullptr;

    explicit Object(ObjectKind kind) : kind(kind) {}

    static void* operator new(size_t size) { return Pool::allocate(size); }
    static void operator delete(void* memory, size_t size) { Pool::free(memory, size); }
};

struct String : Object {
    static constexpr ObjectKind Kind = ObjectKind::String;
    // From this size on, joined strings share a buffer.
    static constexpr size_t SmallestShared = 1024;

private:
    // The text is in one of these. A shared buffer has room at its end, so that adding to a long string does not copy
    // all of it. It only grows within its capacity, so its text never moves.
    const std::string own_;
    const std::shared_ptr<std::string> shared_;

public:
    const std::string_view text;
    // A string from the source. Equal strings share one object, so different addresses mean different strings.
    bool isInterned = false;
    std::optional<size_t> hash; // computed on first use

    explicit String(std::string text) : Object(Kind), own_(std::move(text)), text(own_) {}
    explicit String(std::shared_ptr<std::string> buffer) : Object(Kind), shared_(std::move(buffer)), text(*shared_) {}

    // The number of characters
    size_t length();
    // Where a character starts in the text, for an index up to the length
    size_t offsetOf(size_t character);
    // The character that starts at an offset
    size_t characterAt(size_t offset);

    // A new string: this one followed by more
    String* append(std::string_view more) const;
    size_t byteSize() const;

private:
    bool isAscii() { return length() == text.size(); }
    const std::vector<uint32_t>& landmarks();

    // Both take a pass over the whole text, so they are computed on first use.
    std::optional<size_t> length_;
    // Where every 32nd character starts. Only text with characters of several bytes needs this.
    std::unique_ptr<std::vector<uint32_t>> landmarks_;
};
static_assert(alignof(String) >= 8, "Value keeps the type in the lowest 3 bits of an address");

// Copying the registers in blocks of a fixed size is much faster than calling memcpy for the few that most functions use.
constexpr size_t RegisterBlock = 4;

// A function that is ready to run
struct LoadedFunction {
    const FunctionCode* code;
    std::vector<Value> constants;
    // The registers start as a copy of this on every call. It already holds the frequently used constants.
    // The size is rounded up to a multiple of RegisterBlock.
    std::vector<Value> initialRegisters;
    // Where a constant was last found as a field name. Tables of the same shape have it at the same place.
    mutable std::vector<uint32_t> fieldHints;

    // The places in its machine code, if it has any
    const void* nativeEntry = nullptr;       // for machine code that calls it, and has only passed the arguments
    const void* nativeBody = nullptr;        // for a frame that is ready
    std::vector<const void*> nativeHandlers; // for every error handler
};

struct Closure : Object {
    static constexpr ObjectKind Kind = ObjectKind::Closure;
    const LoadedFunction* function;
    std::vector<Value, PoolAllocator<Value>> captures;

    explicit Closure(const LoadedFunction* function) : Object(Kind), function(function) {}
};

inline Closure* asClosure(Value value) {
    const bool isClosure = value.type() == ValueType::Function && value.object()->kind == ObjectKind::Closure;
    return isClosure ? static_cast<Closure*>(value.object()) : nullptr;
}

// A function that is written in C++, like print
struct BuiltinFunction : Object {
    static constexpr ObjectKind Kind = ObjectKind::Builtin;
    const std::string name;
    const BuiltinCode code;

    BuiltinFunction(std::string name, BuiltinCode code) : Object(Kind), name(std::move(name)), code(code) {}
};

inline BuiltinFunction* asBuiltin(Value value) {
    const bool isBuiltin = value.type() == ValueType::Function && value.object()->kind == ObjectKind::Builtin;
    return isBuiltin ? static_cast<BuiltinFunction*>(value.object()) : nullptr;
}

// A variable shared by closures
struct Box : Object {
    static constexpr ObjectKind Kind = ObjectKind::Box;
    Value value;

    explicit Box(Value value) : Object(Kind), value(value) {}
};

struct TraceEntry {
    std::string functionName;
    const SourceFile* source;
    Span span;
};

// An error that gay-lang code can receive in `처리`
struct RuntimeError {
    std::string message;
    std::optional<Value> thrown; // what `error` got. Errors of the language itself only have a message.
    // Where the error happened, if those frames are already gone. Otherwise empty.
    std::vector<TraceEntry> trace;

    explicit RuntimeError(std::string message) : message(std::move(message)) {}
    explicit RuntimeError(Value thrown) : thrown(thrown) {}
};

// An error that waits while a `결국` runs and is thrown again after it. Never visible to gay-lang code.
struct PendingError : Object {
    static constexpr ObjectKind Kind = ObjectKind::PendingError;
    RuntimeError error;

    explicit PendingError(RuntimeError error) : Object(Kind), error(std::move(error)) {}
};

}
