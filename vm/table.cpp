#include "vm/table.h"

#include <algorithm>
#include <array>
#include <bit>
#include <new>

namespace gay {

namespace {

constexpr int32_t EmptySlot = -1;
constexpr double MaxArrayIndex = 4294967296.0;

uint64_t mix(uint64_t bits) {
    bits ^= bits >> 32;
    bits *= 0x9E3779B97F4A7C15;
    return bits ^ bits >> 32;
}

uint64_t hashOf(Value key) {
    switch (key.type()) {
        case ValueType::String: return key.string()->hash();
        case ValueType::Boolean: return mix(key.boolean() ? 1 : 2);
        case ValueType::Number: return mix(std::bit_cast<uint64_t>(key.number() == 0 ? 0 : key.number())); // -0 and 0 are equal
        default: return mix(reinterpret_cast<uintptr_t>(key.object()));
    }
}

uint32_t upperHalf(uint64_t hash) {
    return static_cast<uint32_t>(hash >> 32);
}

// The array index of a key, if it can have one
std::optional<size_t> arrayIndex(Value key) {
    if (!key.isNumber()) return std::nullopt;
    const double number = key.number();
    if (!(number >= 0 && number < MaxArrayIndex)) return std::nullopt;
    const auto index = static_cast<size_t>(number);
    return static_cast<double>(index) == number ? std::optional(index) : std::nullopt;
}

}

// ─── Memory ────────────────────────────────────────────────

Table* Table::create(Pool& pool, size_t fields, size_t elements) {
    constexpr size_t MaxFollowingElements = 16;
    const size_t nearFields = fields <= MaxUnhashedEntries ? fields : 0;
    const size_t nearElements = elements <= MaxFollowingElements ? elements : 0;
    const size_t followingSize = nearFields * sizeof(Entry) + nearElements * sizeof(Value);
    void* const memory = pool.allocate(sizeof(Table) + followingSize);
    auto* table = ::new (memory) Table();
    table->followingSize = static_cast<uint16_t>(followingSize);
    auto* const firstEntry = reinterpret_cast<Entry*>(table + 1);
    auto* const firstElement = reinterpret_cast<Value*>(firstEntry + nearFields);
    table->entries_ = {firstEntry, firstEntry, firstEntry + nearFields};
    table->array_ = {firstElement, firstElement, firstElement + nearElements};
    if (nearFields != fields) table->reserve(pool, table->entries_, fields);
    if (nearElements != elements) table->reserve(pool, table->array_, elements);
    return table;
}

void Table::destroy(Pool& pool, Table* table) {
    const size_t size = sizeof(Table) + table->followingSize;
    table->release(pool, table->array_);
    table->release(pool, table->entries_);
    table->release(pool, table->slots_);
    pool.free(table, size);
}

template <typename T>
void Table::release(Pool& pool, Storage<T>& storage) {
    const auto* const following = reinterpret_cast<const std::byte*>(this + 1);
    const auto* const memory = reinterpret_cast<const std::byte*>(storage.first);
    const bool isFollowing = memory >= following && memory < following + followingSize;
    if (!isFollowing && storage.capacity() > 0) pool.free(storage.first, storage.capacity() * sizeof(T));
}

template <typename T>
void Table::reserve(Pool& pool, Storage<T>& storage, size_t capacity) {
    if (capacity <= storage.capacity()) return;
    T* const memory = static_cast<T*>(pool.allocate(capacity * sizeof(T)));
    T* const last = std::uninitialized_copy(storage.first, storage.last, memory);
    release(pool, storage);
    storage = {memory, last, memory + capacity};
}

template <typename T>
void Table::grow(Pool& pool, Storage<T>& storage, size_t size) {
    constexpr size_t SmallestCapacity = 64 / sizeof(T);
    if (size > storage.capacity()) reserve(pool, storage, std::max({size, storage.capacity() * 2, SmallestCapacity}));
}

template <typename T>
void Table::add(Pool& pool, Storage<T>& storage, T item) {
    if (storage.isFull()) [[unlikely]] grow(pool, storage, storage.size() + 1);
    *storage.last++ = item;
}

template <typename T, typename Condition>
void Table::removeIf(Storage<T>& storage, Condition condition) {
    storage.last = std::remove_if(storage.first, storage.last, condition);
}

// ─── Reading ───────────────────────────────────────────────

Value Table::getEntry(Value key) const {
    const Entry* entry = findEntry(key);
    return entry ? entry->value : Value();
}

Table::Entry* Table::findEntry(Value key) const {
    if (slots_.isEmpty()) {
        for (Entry& entry : entries_) {
            if (entry.key.isIdentical(key)) return &entry;
        }
        for (Entry& entry : entries_) {
            if (isEqual(entry.key, key)) return &entry;
        }
        return nullptr;
    }
    const uint64_t hash = hashOf(key);
    const size_t mask = slots_.size() - 1;
    for (size_t i = hash & mask; slots_[i].entry != EmptySlot; i = (i + 1) & mask) {
        if (slots_[i].hash != upperHalf(hash)) continue;
        Entry& entry = entries_[static_cast<size_t>(slots_[i].entry)];
        if (isEqual(entry.key, key)) return &entry;
    }
    return nullptr;
}

// ─── Writing ───────────────────────────────────────────────

void Table::set(Pool& pool, Value key, Value value) {
    if (const auto index = arrayIndex(key)) {
        if (*index < array_.size()) {
            setInArray(*index, value);
            return;
        }
        if (*index == array_.size() && !value.isNull()) {
            append(pool, value);
            return;
        }
    }
    if (Entry* entry = findEntry(key)) {
        const bool isAdded = entry->value.isNull() && !value.isNull();
        const bool isDeleted = !entry->value.isNull() && value.isNull();
        count_ += isAdded;
        count_ -= isDeleted;
        additions_ += isAdded;
        entry->value = value;
    } else if (!value.isNull()) {
        insertEntry(pool, key, value);
    }
}

void Table::setInArray(size_t index, Value value) {
    const int change = !value.isNull() - !array_[index].isNull();
    array_[index] = value;
    arrayCount_ += change;
    count_ += change;
    additions_ += change > 0;
    while (!array_.isEmpty() && array_.last[-1].isNull()) array_.last--;
}

void Table::append(Pool& pool, Value value) {
    add(pool, array_, value);
    arrayCount_++;
    count_++;
    additions_++;
    moveFollowingToArray(pool);
}

// Moves the entries that directly follow the array out of the hash.
void Table::moveFollowingToArray(Pool& pool) {
    while (!entries_.isEmpty()) {
        Entry* entry = findEntry(Value(static_cast<double>(array_.size())));
        if (!entry || entry->value.isNull()) return;
        add(pool, array_, entry->value);
        arrayCount_++;
        entry->value = {};
    }
}

void Table::insertEntry(Pool& pool, Value key, Value value) {
    if (entries_.size() >= MaxUnhashedEntries && (entries_.size() + 1) * 4 > slots_.size() * 3) {
        makeRoom(pool);
        // Making room may have grown the array up to this index.
        const auto index = arrayIndex(key);
        if (index && *index <= array_.size()) {
            set(pool, key, value);
            return;
        }
    }
    add(pool, entries_, {key, value});
    count_++;
    additions_++;
    if (!slots_.isEmpty()) addSlot(entries_.size() - 1);
}

void Table::makeRoom(Pool& pool) {
    removeIf(entries_, [](const Entry& entry) { return entry.value.isNull(); });
    moveDenseEntriesToArray(pool);
    rebuildSlots(pool);
    moveFollowingToArray(pool);
}

// Lists that start at 1 or have holes also move to the array, if they are dense enough to take less memory there.
void Table::moveDenseEntriesToArray(Pool& pool) {
    constexpr size_t SparsestDensity = 4; // an array slot takes 8 bytes, a hash entry about 32
    std::array<size_t, 33> counts{};      // counts[n] is the number of indices in [2^(n-1), 2^n)
    for (const Entry& entry : entries_) {
        if (const auto index = arrayIndex(entry.key)) counts[std::bit_width(*index)]++;
    }

    size_t limit = 0;
    size_t below = arrayCount_;
    for (size_t width = 0; width < counts.size(); width++) {
        below += counts[width];
        const size_t size = size_t{1} << width;
        if (counts[width] > 0 && size > array_.size() && below * SparsestDensity >= size) limit = size;
    }
    if (limit == 0) return;

    size_t newSize = array_.size();
    for (const Entry& entry : entries_) {
        const auto index = arrayIndex(entry.key);
        if (index && *index < limit) newSize = std::max(newSize, *index + 1);
    }
    grow(pool, array_, newSize);
    while (array_.size() < newSize) *array_.last++ = {};
    removeIf(entries_, [&](const Entry& entry) {
        const auto index = arrayIndex(entry.key);
        if (!index || *index >= newSize) return false;
        array_[*index] = entry.value;
        arrayCount_++;
        return true;
    });
}

void Table::rebuildSlots(Pool& pool) {
    slots_.last = slots_.first;
    if (entries_.size() < MaxUnhashedEntries) return;
    const size_t size = std::bit_ceil((entries_.size() + 1) * 2);
    reserve(pool, slots_, size);
    while (slots_.size() < size) *slots_.last++ = {EmptySlot, 0};
    for (size_t i = 0; i < entries_.size(); i++) addSlot(i);
}

void Table::addSlot(size_t entry) {
    const uint64_t hash = hashOf(entries_[entry].key);
    const size_t mask = slots_.size() - 1;
    size_t slot = hash & mask;
    while (slots_[slot].entry != EmptySlot) slot = (slot + 1) & mask;
    slots_[slot] = {static_cast<int32_t>(entry), upperHalf(hash)};
}

// ─── Lists ─────────────────────────────────────────────────

bool Table::isList() const {
    return std::ranges::all_of(entries_, [](const Entry& entry) { return entry.key.isNumber() || entry.value.isNull(); });
}

std::vector<Table::Element> Table::elements() const {
    std::vector<Element> result;
    result.reserve(count_);
    for (size_t i = 0; i < array_.size(); i++) {
        if (!array_[i].isNull()) result.push_back({i, array_[i]});
    }
    if (isSequence()) return result;
    for (const Entry& entry : entries_) {
        const auto index = arrayIndex(entry.key);
        if (index && !entry.value.isNull()) result.push_back({*index, entry.value});
    }
    std::ranges::sort(result, {}, &Element::index);
    return result;
}

size_t Table::listEnd() const {
    size_t end = array_.size();
    for (const Entry& entry : entries_) {
        const auto index = arrayIndex(entry.key);
        if (index && !entry.value.isNull()) end = std::max(end, *index + 1);
    }
    return end;
}

void Table::insertAt(Pool& pool, size_t index, Value value) {
    if (value.isNull()) return;
    if (isSequence() && index <= array_.size()) {
        add(pool, array_, value);
        std::rotate(array_.first + index, array_.last - 1, array_.last);
        arrayCount_++;
        count_++;
        additions_++;
        return;
    }
    if (index >= listEnd()) return set(pool, Value(static_cast<double>(index)), value);
    std::vector<Element> moved = elements();
    const auto next = std::ranges::lower_bound(moved, index, {}, &Element::index);
    for (auto element = next; element != moved.end(); ++element) element->index++;
    moved.insert(next, {index, value});
    replaceElements(pool, moved);
}

void Table::removeAt(Pool& pool, size_t index) {
    if (isSequence() && index < array_.size()) {
        additions_ += index + 1 < array_.size(); // others move
        array_.last = std::copy(array_.first + index + 1, array_.last, array_.first + index);
        arrayCount_--;
        count_--;
        return;
    }
    if (index + 1 >= listEnd()) return set(pool, Value(static_cast<double>(index)), {});
    std::vector<Element> moved = elements();
    std::erase_if(moved, [&](const Element& element) { return element.index == index; });
    for (Element& element : moved) element.index -= element.index > index;
    replaceElements(pool, moved);
}

void Table::replaceElements(Pool& pool, const std::vector<Element>& elements) {
    for (const Element& old : this->elements()) set(pool, Value(static_cast<double>(old.index)), {});
    makeRoom(pool); // forgets the old places, so that the new ones follow each other
    for (const Element& element : elements) set(pool, Value(static_cast<double>(element.index)), element.value);
}

void Table::clear() {
    array_.last = array_.first;
    arrayCount_ = 0;
    entries_.last = entries_.first;
    slots_.last = slots_.first;
    count_ = 0;
}

void Table::copyFrom(Pool& pool, const Table& other) {
    const auto copy = [&](auto& to, const auto& from) {
        reserve(pool, to, from.size());
        to.last = std::copy(from.first, from.last, to.first);
    };
    copy(array_, other.array_);
    copy(entries_, other.entries_);
    copy(slots_, other.slots_);
    arrayCount_ = other.arrayCount_;
    count_ = other.count_;
}

// ─── Iteration ─────────────────────────────────────────────

Value Table::skipToEntry(uint64_t place) const {
    for (; place < array_.size(); place++) {
        if (!array_[place].isNull()) return encode(place);
    }
    for (place = std::max(place, FirstEntry); place - FirstEntry < entries_.size(); place++) {
        if (!entries_[place - FirstEntry].value.isNull()) return encode(place);
    }
    return {};
}

Value Table::keyAt(Value cursor) const {
    const uint64_t place = decode(cursor).place;
    return place < FirstEntry ? Value(static_cast<double>(place)) : entries_[place - FirstEntry].key;
}

Value Table::valueAt(Value cursor) const {
    const uint64_t place = decode(cursor).place;
    return place < FirstEntry ? array_[place] : entries_[place - FirstEntry].value;
}

Table::Layout Table::layout() {
    const Table sample;
    const auto distanceTo = [&](const auto& member) {
        return static_cast<int32_t>(reinterpret_cast<const char*>(&member) - reinterpret_cast<const char*>(&sample));
    };
    return {distanceTo(sample.array_), distanceTo(sample.arrayCount_), distanceTo(sample.entries_), distanceTo(sample.count_),
            distanceTo(sample.additions_)};
}

}
