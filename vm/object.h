#pragma once

#include "bytecode/program.h"
#include "library/library.h"
#include "vm/pool.h"
#include "vm/value.h"

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace gay {

enum class ObjectKind : uint8_t { String, Table, Closure, Builtin, Instance, Buffer, Box, PendingError };

// The header of everything on the heap. Heap creates and deletes these.
struct Object {
    const ObjectKind kind;
    bool isMarked = false;
    uint16_t followingSize = 0; // of the memory after a table that belongs to it
    Object* next = nullptr;

    explicit Object(ObjectKind kind) : kind(kind) {}
};

// Text that several strings share. It has room at its end, so that adding to a long string does not copy all of it.
struct SharedText {
    size_t users;
    size_t size;
    size_t capacity;

    char* begin() { return reinterpret_cast<char*>(this + 1); }
};

struct String : Object {
    static constexpr ObjectKind Kind = ObjectKind::String;
    // From this size on, joined strings share their text.
    static constexpr size_t SmallestShared = 1024;

    const std::string_view text; // follows the string in memory, if it is not shared
    // A string from the source. Equal strings share one object, so different addresses mean different strings.
    bool isInterned = false;

    // A string with the first text followed by the second one
    static String* create(Pool& pool, std::string_view first, std::string_view second = {});
    static void destroy(Pool& pool, String* string);

    uint64_t hash() {
        if (hash_ == 0) hash_ = computeHash();
        return hash_;
    }
    bool isEqualTo(const String& other) const {
        if (text.size() != other.text.size() || (isInterned && other.isInterned)) return false;
        if (shared_ || other.shared_) return text == other.text;
        for (size_t i = 0; i < text.size(); i += sizeof(uint64_t)) {
            if (wordAt(i) != other.wordAt(i)) return false;
        }
        return true;
    }

    // Whether a zero byte follows the text in memory, as C code expects it
    bool endsWithZero() const { return !shared_ && text.size() % sizeof(uint64_t) != 0; }

    // The number of characters
    size_t length();
    // Where a character starts in the text, for an index up to the length
    size_t offsetOf(size_t character);
    // The character that starts at an offset
    size_t characterAt(size_t offset);

    // A new string: this one followed by more
    String* append(Pool& pool, std::string_view more) const;

private:
    static constexpr uint32_t Unknown = UINT32_MAX;

    String(std::string_view text, SharedText* shared) : Object(Kind), text(text), shared_(shared) {}
    ~String() = default;

    // 8 bytes of a text that is not shared. It has zeros behind its end.
    uint64_t wordAt(size_t offset) const {
        uint64_t word;
        std::memcpy(&word, text.data() + offset, sizeof word);
        return word;
    }
    uint64_t computeHash() const;
    bool isAscii() { return length() == text.size(); }
    const std::vector<uint32_t>& landmarks();

    // These take a pass over the whole text, so they are computed on first use.
    uint32_t length_ = Unknown;
    uint64_t hash_ = 0;
    // Where every 32nd character starts. Only text with characters of several bytes needs this.
    std::unique_ptr<std::vector<uint32_t>> landmarks_;
    SharedText* const shared_;
};
static_assert(alignof(String) >= 8, "Value keeps the type in the lowest 3 bits of an address");

inline bool isEqual(Value left, Value right) {
    if (left.isNumber() && right.isNumber()) return left.number() == right.number();
    if (left.isIdentical(right)) return true;
    return left.isString() && right.isString() && left.string()->isEqualTo(*right.string());
}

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
    const LoadedFunction* const function;
    const size_t captureCount;

    // The captured values follow it in memory. Whoever creates it must fill them in.
    static Closure* create(Pool& pool, const LoadedFunction* function, size_t captureCount);
    static void destroy(Pool& pool, Closure* closure);

    Value* captures() { return reinterpret_cast<Value*>(this + 1); }

private:
    Closure(const LoadedFunction* function, size_t captureCount)
        : Object(Kind), function(function), captureCount(captureCount) {}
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
    const void* const data; // for code that several functions share

    BuiltinFunction(std::string name, BuiltinCode code, const void* data)
        : Object(Kind), name(std::move(name)), code(code), data(data) {}
};

inline BuiltinFunction* asBuiltin(Value value) {
    const bool isBuiltin = value.type() == ValueType::Function && value.object()->kind == ObjectKind::Builtin;
    return isBuiltin ? static_cast<BuiltinFunction*>(value.object()) : nullptr;
}

// Memory of a fixed size for numbers and text in any layout
struct Buffer : Object {
    static constexpr ObjectKind Kind = ObjectKind::Buffer;
    static constexpr size_t MaxSize = size_t{1} << 30;
    const size_t size;

    // All bytes are 0.
    static Buffer* create(Pool& pool, size_t size);
    static void destroy(Pool& pool, Buffer* buffer);

    // They follow it in memory.
    std::byte* begin() { return reinterpret_cast<std::byte*>(this + 1); }
    const std::byte* begin() const { return reinterpret_cast<const std::byte*>(this + 1); }

private:
    explicit Buffer(size_t size) : Object(Kind), size(size) {}
};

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
    // Where the error happened, and then the calls outward. Empty as long as the frames still tell it.
    std::vector<TraceEntry> trace;
    bool isFinal = false; // no script can handle it, and none of its `결국` runs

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
