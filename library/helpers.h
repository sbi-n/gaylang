#pragma once

#include "vm/arguments.h"
#include "vm/vm.h"

#include <cmath>
#include <cstdint>
#include <iterator>

namespace gay {

// Goes through the entries of a table in the same order as 팡팡: for (const auto [key, value] : Entries(table)).
// The body may call gay-lang code that changes the table.
class Entries {
public:
    struct Entry {
        Value key;
        Value value;
    };

    class Iterator {
    public:
        explicit Iterator(const Table& table) : table_(table), cursor_(table.nextCursor({})) {}

        Entry operator*() const { return {table_.keyAt(cursor_), table_.valueAt(cursor_)}; }
        Iterator& operator++() {
            if (!table_.isCursorValid(cursor_)) {
                throw RuntimeError("Keys were added to this table or moved while iterating over it");
            }
            cursor_ = table_.nextCursor(cursor_);
            return *this;
        }
        bool operator==(std::default_sentinel_t) const { return cursor_.isNull(); }

    private:
        const Table& table_;
        Value cursor_;
    };

    explicit Entries(const Table& table) : table_(table) {}
    Iterator begin() const { return Iterator(table_); }
    static std::default_sentinel_t end() { return {}; }

private:
    const Table& table_;
};

// A table that a function creates and returns. It stays alive while the function runs.
class NewTable {
public:
    explicit NewTable(VirtualMachine& vm) : vm_(vm), table_(*vm.heap().newTable()) { vm.keep(value()); }

    void set(Value key, Value value) { vm_.setIndex(this->value(), key, value); }
    // Adds to the end of a list. A 보추 leaves its place empty.
    void add(Value value) {
        const size_t index = size_++;
        if (!table_.addElement(index, value)) table_.set(vm_.heap().pool(), Value(static_cast<double>(index)), value);
    }
    void addAll(const Table& list) {
        for (const auto [_, value] : Entries(list)) add(value);
    }

    Table& table() { return table_; }
    Value value() const { return {ValueType::Table, &table_}; }

private:
    VirtualMachine& vm_;
    Table& table_;
    size_t size_ = 0;
};

inline Value toValue(size_t number) {
    return Value(static_cast<double>(number));
}

// The lowest 32 bits of a number without its fraction. -1 has all of them.
inline uint32_t toBits(double number) {
    constexpr double Limit = 9223372036854775808.0; // 2^63
    if (!(std::fabs(number) < Limit)) return 0;     // also for NaN
    return static_cast<uint32_t>(static_cast<int64_t>(number));
}

}
