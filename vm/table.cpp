#include "vm/table.h"

#include <algorithm>
#include <array>
#include <bit>

namespace gay {

namespace {

constexpr int32_t EmptySlot = -1;
constexpr double MaxArrayIndex = 4294967296.0;

size_t hashOf(Value key) {
    switch (key.type()) {
        case ValueType::String: {
            String& string = *key.string();
            if (!string.hash) string.hash = std::hash<std::string_view>{}(string.text);
            return *string.hash;
        }
        case ValueType::Boolean: return key.boolean() ? 0x9E37 : 0x79B9;
        case ValueType::Number: {
            const double number = key.number() == 0 ? 0 : key.number(); // -0 and 0 are the same key
            uint64_t bits = std::bit_cast<uint64_t>(number);
            bits ^= bits >> 33;
            bits *= 0xFF51AFD7ED558CCDull;
            return bits ^ (bits >> 33);
        }
        default: return reinterpret_cast<uintptr_t>(key.object()) >> 4;
    }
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

// ─── Reading ───────────────────────────────────────────────

Value Table::getEntry(Value key) const {
    const Entry* entry = findEntry(key);
    return entry ? entry->value : Value();
}

const Table::Entry* Table::findEntry(Value key) const {
    if (slots_.empty()) {
        const auto found = std::ranges::find_if(entries_, [&](const Entry& entry) { return isEqual(entry.key, key); });
        return found == entries_.end() ? nullptr : &*found;
    }
    const size_t mask = slots_.size() - 1;
    for (size_t slot = hashOf(key) & mask; slots_[slot] != EmptySlot; slot = (slot + 1) & mask) {
        const Entry& entry = entries_[slots_[slot]];
        if (isEqual(entry.key, key)) return &entry;
    }
    return nullptr;
}

// ─── Writing ───────────────────────────────────────────────

void Table::set(Value key, Value value) {
    if (const auto index = arrayIndex(key)) {
        if (*index < array_.size()) {
            setInArray(*index, value);
            return;
        }
        if (*index == array_.size() && !value.isNull()) {
            append(value);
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
        insertEntry(key, value);
    }
}

void Table::setInArray(size_t index, Value value) {
    const int change = !value.isNull() - !array_[index].isNull();
    array_[index] = value;
    arrayCount_ += change;
    count_ += change;
    additions_ += change > 0;
    while (!array_.empty() && array_.back().isNull()) array_.pop_back();
}

void Table::append(Value value) {
    array_.push_back(value);
    arrayCount_++;
    count_++;
    additions_++;
    moveFollowingToArray();
}

// Moves the entries that directly follow the array out of the hash.
void Table::moveFollowingToArray() {
    while (!entries_.empty()) {
        Entry* entry = findEntry(Value(static_cast<double>(array_.size())));
        if (!entry || entry->value.isNull()) return;
        array_.push_back(entry->value);
        arrayCount_++;
        entry->value = {};
    }
}

void Table::insertEntry(Value key, Value value) {
    if (entries_.size() >= MaxUnhashedEntries && (entries_.size() + 1) * 4 > slots_.size() * 3) {
        makeRoom();
        // Making room may have grown the array up to this index.
        const auto index = arrayIndex(key);
        if (index && *index <= array_.size()) {
            set(key, value);
            return;
        }
    }
    entries_.push_back({key, value});
    count_++;
    additions_++;
    if (!slots_.empty()) addSlot(entries_.size() - 1);
}

void Table::makeRoom() {
    std::erase_if(entries_, [](const Entry& entry) { return entry.value.isNull(); });
    moveDenseEntriesToArray();
    rebuildSlots();
    moveFollowingToArray();
}

// Lists that start at 1 or have holes also move to the array, if they are dense enough to take less memory there.
void Table::moveDenseEntriesToArray() {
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
    array_.resize(newSize);
    std::erase_if(entries_, [&](const Entry& entry) {
        const auto index = arrayIndex(entry.key);
        if (!index || *index >= newSize) return false;
        array_[*index] = entry.value;
        arrayCount_++;
        return true;
    });
}

void Table::rebuildSlots() {
    slots_.clear();
    if (entries_.size() < MaxUnhashedEntries) return;
    slots_.assign(std::bit_ceil((entries_.size() + 1) * 2), EmptySlot);
    for (size_t i = 0; i < entries_.size(); i++) addSlot(i);
}

void Table::addSlot(size_t entry) {
    const size_t mask = slots_.size() - 1;
    size_t slot = hashOf(entries_[entry].key) & mask;
    while (slots_[slot] != EmptySlot) slot = (slot + 1) & mask;
    slots_[slot] = static_cast<int32_t>(entry);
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

void Table::insertAt(size_t index, Value value) {
    if (value.isNull()) return;
    if (isSequence() && index <= array_.size()) {
        array_.insert(array_.begin() + static_cast<ptrdiff_t>(index), value);
        arrayCount_++;
        count_++;
        additions_++;
        return;
    }
    if (index >= listEnd()) return set(Value(static_cast<double>(index)), value);
    std::vector<Element> moved = elements();
    const auto next = std::ranges::lower_bound(moved, index, {}, &Element::index);
    for (auto element = next; element != moved.end(); ++element) element->index++;
    moved.insert(next, {index, value});
    replaceElements(moved);
}

void Table::removeAt(size_t index) {
    if (isSequence() && index < array_.size()) {
        additions_ += index + 1 < array_.size(); // others move
        array_.erase(array_.begin() + static_cast<ptrdiff_t>(index));
        arrayCount_--;
        count_--;
        return;
    }
    if (index + 1 >= listEnd()) return set(Value(static_cast<double>(index)), {});
    std::vector<Element> moved = elements();
    std::erase_if(moved, [&](const Element& element) { return element.index == index; });
    for (Element& element : moved) element.index -= element.index > index;
    replaceElements(moved);
}

void Table::replaceElements(const std::vector<Element>& elements) {
    for (const Element& old : this->elements()) set(Value(static_cast<double>(old.index)), {});
    makeRoom(); // forgets the old places, so that the new ones follow each other
    for (const Element& element : elements) set(Value(static_cast<double>(element.index)), element.value);
}

void Table::clear() {
    array_.clear();
    arrayCount_ = 0;
    entries_.clear();
    slots_.clear();
    count_ = 0;
}

void Table::copyFrom(const Table& other) {
    array_ = other.array_;
    arrayCount_ = other.arrayCount_;
    entries_ = other.entries_;
    slots_ = other.slots_;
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

size_t Table::byteSize() const {
    return sizeof(Table) + array_.capacity() * sizeof(Value) + entries_.capacity() * sizeof(Entry) +
           slots_.capacity() * sizeof(int32_t);
}

}
