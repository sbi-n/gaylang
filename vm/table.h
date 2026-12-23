#pragma once

#include "vm/object.h"

#include <utility>
#include <vector>

namespace gay {

// An array in the memory of a table, with room at its end. Machine code reads and writes this, too.
template <typename T>
struct Storage {
    T* first = nullptr;
    T* last = nullptr;  // behind the last element
    T* limit = nullptr; // the end of the memory

    size_t size() const { return static_cast<size_t>(last - first); }
    size_t capacity() const { return static_cast<size_t>(limit - first); }
    bool isEmpty() const { return first == last; }
    bool isFull() const { return last == limit; }
    T& operator[](size_t index) const { return first[index]; }
    T* begin() const { return first; }
    T* end() const { return last; }
};

// The only data structure. Dense indices live in an array, everything else in a hash that remembers insertion order.
// Users of the table cannot tell where an entry lives. Storing 보추 is the same as deleting.
class Table : public Object {
public:
    static constexpr ObjectKind Kind = ObjectKind::Table;

    Table() : Object(Kind) {}
    // A table with room for some fields, and for the first elements of a list. If they are few, they follow the table in
    // memory, so that a small table needs only one allocation.
    static Table* create(Pool& pool, size_t fields, size_t elements);
    static void destroy(Pool& pool, Table* table);

    Value get(Value key) const {
        const Value* place = placeInArray(key);
        return place ? *place : getEntry(key);
    }
    // A key must not be 보추 or NaN. Whatever makes the table grow needs the pool that it comes from.
    void set(Pool& pool, Value key, Value value);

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
        Entry* entry = findField(name, hint);
        return entry && replaceAt(entry->value, value);
    }

    // Adds a name that is known to be missing. Returns false if the table must grow: call set.
    bool addField(Value name, Value value) {
        if (value.isNull()) return true;
        if (entries_.isFull() || !slots_.isEmpty() || entries_.size() >= MaxUnhashedEntries) return false;
        *entries_.last++ = {name, value};
        count_++;
        return true;
    }
    // Adds an element of a list, if its index is the next one in the array. Returns false if set must do it.
    bool addElement(size_t index, Value value) {
        if (index != array_.size() || value.isNull() || array_.isFull() || !entries_.isEmpty()) return false;
        *array_.last++ = value;
        arrayCount_++;
        count_++;
        additions_++;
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
    void insertAt(Pool& pool, size_t index, Value value);
    void removeAt(Pool& pool, size_t index);

    void clear();
    // Only for an empty table
    void copyFrom(Pool& pool, const Table& other);

    // The number of entries. The keys need not be consecutive.
    size_t length() const { return count_; }
    // Whether the keys are exactly 0, 1, 2, ...
    bool isSequence() const { return count_ == array_.size() && arrayCount_ == count_; }

    struct Entry {
        Value key;
        Value value;
    };

    // Iteration. A place is where an entry lives: smaller ones are array indices, the others are in entries_.
    static constexpr uint64_t FirstEntry = uint64_t{1} << 32;
    static constexpr uint64_t End = UINT64_MAX;
    // The first place with an entry, from this one on
    uint64_t placeFrom(uint64_t place) const {
        return place < array_.size() && !array_[place].isNull() ? place : skipToEntry(place);
    }
    Entry entryAt(uint64_t place) const {
        if (place >= FirstEntry) return entries_[place - FirstEntry];
        return {Value(static_cast<double>(place)), array_[place]};
    }
    // Places stay right when entries change or get deleted. Adding a key can move the others, and changes this number.
    uint64_t additions() const { return additions_; }

    // In the language, a cursor is a number that has both, and 보추 marks the start and the end.
    bool isCursorValid(Value cursor) const { return cursor.isNull() || decode(cursor).additions == additionStamp(); }
    Value nextCursor(Value cursor) const {
        const uint64_t place = placeFrom(cursor.isNull() ? 0 : decode(cursor).place + 1);
        return place == End ? Value() : encode(place);
    }
    Value keyAt(Value cursor) const { return entryAt(decode(cursor).place).key; }
    Value valueAt(Value cursor) const { return entryAt(decode(cursor).place).value; }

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

    struct Slot {
        int32_t entry; // its index, or -1
        uint32_t hash; // a part of it, which tells most other keys apart without looking at them
    };

    Value* placeInArray(Value key) const {
        if (!key.isNumber()) return nullptr;
        const double number = key.number();
        if (!(number >= 0 && number < static_cast<double>(array_.size()))) return nullptr;
        const auto index = static_cast<size_t>(number);
        return static_cast<double>(index) == number ? &array_[index] : nullptr;
    }

    static bool replaceAt(Value& place, Value value) {
        if (place.isNull() || value.isNull()) return false; // the number of entries changes
        place = value;
        return true;
    }

    Entry* findField(Value name, uint32_t& hint) const {
        if (hint < entries_.size() && entries_[hint].key.isIdentical(name)) return &entries_[hint];
        Entry* entry = findEntry(name);
        if (entry) hint = static_cast<uint32_t>(entry - entries_.first);
        return entry;
    }

    uint64_t skipToEntry(uint64_t place) const;
    Value getEntry(Value key) const;
    Entry* findEntry(Value key) const;
    void setInArray(size_t index, Value value);
    void append(Pool& pool, Value value);
    void moveFollowingToArray(Pool& pool);
    void insertEntry(Pool& pool, Value key, Value value);
    void makeRoom(Pool& pool);
    void moveDenseEntriesToArray(Pool& pool);
    void replaceElements(Pool& pool, const std::vector<Element>& elements);
    void rebuildSlots(Pool& pool);
    void addSlot(size_t entry);

    // ─── Memory ───

    template <typename T>
    void reserve(Pool& pool, Storage<T>& storage, size_t capacity);
    // Makes room for this many items. At least doubles the memory, so that adding items one by one rarely copies them.
    template <typename T>
    void grow(Pool& pool, Storage<T>& storage, size_t size);
    template <typename T>
    void add(Pool& pool, Storage<T>& storage, T item);
    template <typename T>
    void release(Pool& pool, Storage<T>& storage);
    template <typename T, typename Condition>
    static void removeIf(Storage<T>& storage, Condition condition);

    Storage<Value> array_; // holes are 보추, the last value never is
    size_t arrayCount_ = 0;
    // A 보추 value marks a deleted entry. It stays until the hash grows, so that running iterations keep their place.
    Storage<Entry> entries_;
    Storage<Slot> slots_; // the size is a power of two. Small tables have none and are searched in order.
    size_t count_ = 0;
    uint64_t additions_ = 0; // how many times a key was added
};

}
