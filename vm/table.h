#pragma once

#include "vm/object.h"

#include <utility>
#include <vector>

namespace gay {

// The only data structure. Dense indices live in an array, everything else in a hash that remembers insertion order.
// Users of the table cannot tell where an entry lives. Storing 보추 is the same as deleting.
class Table : public Object {
public:
    static constexpr ObjectKind Kind = ObjectKind::Table;

    explicit Table(size_t expectedFields = 0) : Object(Kind) { entries_.reserve(expectedFields); }

    Value get(Value key) const {
        const Value* place = placeInArray(key);
        return place ? *place : getEntry(key);
    }
    // A key must not be 보추 or NaN.
    void set(Value key, Value value);

    // Finds a field by name. hint remembers where it was found and is tried first the next time.
    Value getField(Value name, uint32_t& hint) const {
        const Entry* entry = findField(name, hint);
        return entry ? entry->value : Value();
    }

    // Replaces an existing value with another value. Returns false if an entry must be added or deleted: call set.
    bool replace(Value key, Value value) {
        if (Value* place = placeInArray(key)) return replaceAt(*place, value);
        Entry* entry = key.isString() ? findEntry(key) : nullptr;
        return entry && replaceAt(entry->value, value);
    }
    bool replaceField(Value name, Value value, uint32_t& hint) {
        auto* entry = const_cast<Entry*>(findField(name, hint));
        return entry && replaceAt(entry->value, value);
    }

    // Adds a name that is known to be missing. Returns false if the table must grow: call set.
    bool addField(Value name, Value value) {
        if (value.isNull()) return true;
        if (entries_.size() == entries_.capacity() || !slots_.empty() || entries_.size() >= MaxUnhashedEntries) return false;
        entries_.push_back({name, value});
        count_++;
        return true;
    }

    // The table as a list, whose keys are whole numbers from 0. Places without a value are skipped.
    struct Element {
        size_t index;
        Value value;
    };
    bool isList() const;                   // whether all keys are numbers
    std::vector<Element> elements() const; // in the order of the index
    size_t listEnd() const;                // the index after the last element
    // The elements after this place move up by one, or down by one.
    void insertAt(size_t index, Value value);
    void removeAt(size_t index);

    void clear();
    // Only for an empty table
    void copyFrom(const Table& other);

    // The number of entries. The keys need not be consecutive.
    size_t length() const { return count_; }
    // Whether the keys are exactly 0, 1, 2, ...
    bool isSequence() const { return count_ == array_.size() && arrayCount_ == count_; }

    // Iteration. A cursor is a number, and 보추 marks both the start and the end. Changing and deleting entries keeps
    // cursors valid. Adding a key does not, since it can move the others.
    bool isCursorValid(Value cursor) const { return cursor.isNull() || decode(cursor).additions == additionStamp(); }
    Value nextCursor(Value cursor) const {
        const uint64_t place = cursor.isNull() ? 0 : decode(cursor).place + 1;
        if (place < array_.size() && !array_[place].isNull()) return encode(place);
        return skipToEntry(place);
    }
    Value keyAt(Value cursor) const;
    Value valueAt(Value cursor) const;

    size_t byteSize() const;

    // Where machine code finds the parts, in bytes from the start of the table
    struct Layout {
        int32_t array;
        int32_t arrayCount;
        int32_t entries; // each is a key and then a value
        int32_t count;
        int32_t additions;
    };
    static Layout layout();
    // A cursor packs a place and a stamp into the 53 bits that a number stores exactly. The stamp in the higher bits is
    // the lowest AdditionBits of additions_ when the iteration started.
    static constexpr uint64_t FirstEntry = uint64_t{1} << 32; // smaller places are array indices, others are in entries_
    static constexpr int PlaceBits = 33;
    static constexpr int AdditionBits = 20;
    // Up to this size, a new table has room for the number of fields that it was created for.
    static constexpr size_t MaxUnhashedEntries = 8;

    template <typename Visit>
    void visitValues(Visit visit) const {
        for (const Value value : array_) visit(value);
        for (const Entry& entry : entries_) {
            visit(entry.key);
            visit(entry.value);
        }
    }

private:
    // What is in a cursor
    struct Position {
        uint64_t place;
        uint64_t additions;
    };

    uint64_t additionStamp() const { return additions_ & ((uint64_t{1} << AdditionBits) - 1); }
    Value encode(uint64_t place) const { return Value(static_cast<double>(additionStamp() << PlaceBits | place)); }
    static Position decode(Value cursor) {
        const auto bits = static_cast<uint64_t>(cursor.number());
        return {bits & ((uint64_t{1} << PlaceBits) - 1), bits >> PlaceBits};
    }

    // A 보추 value marks a deleted entry. It stays until the hash grows, so that running iterations keep their place.
    struct Entry {
        Value key;
        Value value;
    };

    const Value* placeInArray(Value key) const {
        if (!key.isNumber()) return nullptr;
        const double number = key.number();
        if (!(number >= 0 && number < static_cast<double>(array_.size()))) return nullptr;
        const auto index = static_cast<size_t>(number);
        return static_cast<double>(index) == number ? &array_[index] : nullptr;
    }
    Value* placeInArray(Value key) { return const_cast<Value*>(std::as_const(*this).placeInArray(key)); }

    static bool replaceAt(Value& place, Value value) {
        if (place.isNull() || value.isNull()) return false; // the number of entries changes
        place = value;
        return true;
    }

    const Entry* findField(Value name, uint32_t& hint) const {
        if (hint < entries_.size() && entries_[hint].key.isIdentical(name)) return &entries_[hint];
        const Entry* entry = findEntry(name);
        if (entry) hint = static_cast<uint32_t>(entry - entries_.data());
        return entry;
    }

    // The cursor of the first entry at or after a place
    Value skipToEntry(uint64_t place) const;
    Value getEntry(Value key) const;
    const Entry* findEntry(Value key) const;
    Entry* findEntry(Value key) { return const_cast<Entry*>(std::as_const(*this).findEntry(key)); }
    void setInArray(size_t index, Value value);
    void append(Value value);
    void moveFollowingToArray();
    void insertEntry(Value key, Value value);
    void makeRoom();
    void moveDenseEntriesToArray();
    void replaceElements(const std::vector<Element>& elements);
    void rebuildSlots();
    void addSlot(size_t entry);

    std::vector<Value, PoolAllocator<Value>> array_; // holes are 보추, the last value never is
    size_t arrayCount_ = 0;
    std::vector<Entry, PoolAllocator<Entry>> entries_;
    // Indices into entries_, or -1. The size is a power of two. Small tables have no slots and are searched in order.
    std::vector<int32_t> slots_;
    size_t count_ = 0;
    uint64_t additions_ = 0; // how many times a key was added
};

}
