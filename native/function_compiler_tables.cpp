#include "native/function_compiler.h"

#include <bit>

// Reading and changing tables
namespace gay::native {

Gp FunctionCompiler::object(uint16_t reg, ValueType type, Gp to) {
    asm_->load(to, at(reg));
    if (facts_[reg].kinds == only(type)) {
        asm_->unbox(to, to, type);
    } else {
        asm_->unbox(to, to, type, slow());
    }
    return to;
}

// ─── The array ─────────────────────────────────────────────

FunctionCompiler::Element FunctionCompiler::elementAt(Gp table, Gp index, Label outside) {
    const auto& [first, second, begin, size, spare, spare2] = roles_.free;
    asm_->loadPair(begin, size, {table, layout_.table.array});
    asm_->subtract(size, size, begin);
    asm_->shiftRight(size, size, std::countr_zero(sizeof(Value)));
    asm_->jumpIfNotBelow(index, size, outside);
    return {begin, index};
}

FunctionCompiler::Element FunctionCompiler::elementAt(uint16_t table, uint16_t key, Label outside) {
    const auto& [parts, index, begin, size, spare, spare2] = roles_.free;
    if (const std::optional<uint64_t> constant = wholeConstant(key)) {
        asm_->set(index, *constant);
    } else {
        asm_->toInteger(index, read(key, roles_.freeDoubles[0]), slow());
    }
    return elementAt(object(table, ValueType::Table, parts), index, outside);
}

void FunctionCompiler::emitGetIndex() {
    const auto [opcode, a, b, c] = *current_;
    if (!canBe(c, ValueType::Number)) return performCurrent();
    const auto [begin, index] = elementAt(b, c, slow());
    copyElement(begin, index, a);
}

void FunctionCompiler::emitSetIndex() {
    const auto [opcode, a, b, c] = *current_;
    if (!canBe(c, ValueType::Number)) return performCurrent();
    const Label isHole = asm_->newLabel();
    const Label isAfterEnd = asm_->newLabel();
    const auto [begin, index] = elementAt(a, c, isAfterEnd);
    const Gp value = roles_.free[4];
    asm_->loadElement(value, begin, index);
    asm_->jumpIfEqual(value, roles_.null, isHole);
    if (isCached(b) && !canBe(b, ValueType::Null)) {
        asm_->storeElement(read(b, {}), begin, index);
    } else {
        asm_->load(value, at(b));
        if (canBe(b, ValueType::Null)) asm_->jumpIfEqual(value, roles_.null, slow());
        asm_->storeElement(value, begin, index);
    }

    const Label other = slow();
    const Label done = slowPaths_.back().done;
    detours_.push_back([=, this, reg = b] { emitNewElement(reg, isHole, isAfterEnd, other, done); });
}

// Adds an entry inside the array or right after it. Expects what elementAt leaves in the registers.
void FunctionCompiler::emitNewElement(uint16_t reg, Label isHole, Label isAfterEnd, Label other, Label done) {
    const auto& [table, index, begin, size, value, spare] = roles_.free;
    const auto& [array, arrayCount, entries, count, additions] = layout_.table;
    const Address end = {table, array + ValueSize};
    const Label counted = asm_->newLabel();

    asm_->bind(isAfterEnd);
    asm_->jumpIfNotEqual(index, size, other);
    asm_->loadPair(size, spare, {table, entries});
    asm_->jumpIfNotEqual(size, spare, other); // there may be entries that would now follow the array
    asm_->loadPair(size, spare, end);
    asm_->jumpIfEqual(size, spare, other); // the memory is full
    asm_->load(value, at(reg));
    asm_->jumpIfEqual(value, roles_.null, other);
    asm_->add(size, size, ValueSize);
    asm_->store(size, end);
    asm_->jump(counted);

    asm_->bind(isHole);
    asm_->load(value, at(reg));
    asm_->jumpIfEqual(value, roles_.null, other);
    asm_->bind(counted);
    asm_->storeElement(value, begin, index);
    for (const int32_t counter : {arrayCount, count, additions}) {
        asm_->load(spare, {table, counter});
        asm_->add(spare, spare, 1);
        asm_->store(spare, {table, counter});
    }
    asm_->jump(done);
}

// ─── Fields ────────────────────────────────────────────────

// Looks only at the place where the field was the last time.
Gp FunctionCompiler::fieldAt(uint16_t table, uint16_t name) {
    const auto& [parts, hint, entry, end, found, wanted] = roles_.free;
    object(table, ValueType::Table, parts);
    asm_->setAddress(hint, &function_.fieldHints[name]);
    asm_->load32(hint, {hint, 0});
    asm_->loadPair(entry, end, {parts, layout_.table.entries});
    asm_->shiftLeft(hint, hint, std::countr_zero(2 * sizeof(Value)));
    asm_->add(entry, entry, hint);
    asm_->jumpIfNotBelow(entry, end, slow());
    asm_->load(found, {entry, 0});
    asm_->set(wanted, function_.constants[name]);
    asm_->jumpIfNotEqual(found, wanted, slow());
    return entry;
}

void FunctionCompiler::emitGetField() {
    copy({fieldAt(current_->b, current_->c), ValueSize}, current_->a);
}

// Replaces a value with another one. If one of them is 보추, the number of entries changes.
void FunctionCompiler::emitSetField() {
    const auto [opcode, a, b, c] = *current_;
    const Address place = {fieldAt(a, c), ValueSize};
    const Gp value = roles_.free[4];
    asm_->load(value, place);
    asm_->jumpIfEqual(value, roles_.null, slow());
    asm_->load(value, at(b));
    if (canBe(b, ValueType::Null)) asm_->jumpIfEqual(value, roles_.null, slow());
    asm_->store(value, place);
}

// A new table usually has room, and nothing else knows it yet.
void FunctionCompiler::emitAddField() {
    const auto [opcode, a, b, c] = *current_;
    if (room_[a] == 0) return performCurrent();
    room_[a]--;
    const auto& [table, end, spare, spare2, spare3, spare4] = roles_.free;
    const Address endOfEntries = {table, layout_.table.entries + ValueSize};
    const Address count = {table, layout_.table.count};
    const Label done = asm_->newLabel();
    if (canBe(b, ValueType::Null)) {
        asm_->load(spare, at(b));
        asm_->jumpIfEqual(spare, roles_.null, done);
    }
    object(a, ValueType::Table, table);
    asm_->load(end, endOfEntries);
    asm_->set(spare, function_.constants[c]);
    asm_->store(spare, {end, 0});
    copyTo(b, {end, ValueSize});
    asm_->add(end, end, 2 * ValueSize);
    asm_->store(end, endOfEntries);
    asm_->load(spare, count);
    asm_->add(spare, spare, 1);
    asm_->store(spare, count);
    asm_->bind(done);
}

void FunctionCompiler::emitLength() {
    const auto [opcode, a, b, c] = *current_;
    if (!canBe(b, ValueType::Table)) return performCurrent();
    const Gp count = roles_.free[0];
    asm_->load(count, {object(b, ValueType::Table, count), layout_.table.count});
    const Fp result = target(a, roles_.freeDoubles[2]);
    asm_->toDouble(result, count);
    write(a, result);
}

// ─── Iteration ─────────────────────────────────────────────

// Goes from one entry in the array to the next one.
void FunctionCompiler::emitNextCursor() {
    const auto [opcode, a, b, c] = *current_;
    const auto& [table, place, begin, size, cursor, stamp] = roles_.free;
    asm_->toInteger(cursor, read(c, roles_.freeDoubles[0]), slow()); // not at the start, where it is 보추
    object(b, ValueType::Table, table);
    asm_->load(stamp, {table, layout_.table.additions});
    asm_->lowBits(stamp, stamp, Table::AdditionBits);
    asm_->shiftRight(place, cursor, Table::PlaceBits);
    asm_->jumpIfNotEqual(stamp, place, slow());
    asm_->lowBits(place, cursor, Table::PlaceBits);
    asm_->add(place, place, 1);
    elementAt(table, place, slow());
    asm_->loadElement(size, begin, place);
    asm_->jumpIfEqual(size, roles_.null, slow());
    asm_->add(cursor, cursor, 1);
    const Fp result = target(a, roles_.freeDoubles[2]);
    asm_->toDouble(result, cursor);
    write(a, result);
}

Gp FunctionCompiler::placeOf(uint16_t cursor) {
    const Gp place = roles_.free[1];
    asm_->toInteger(place, read(cursor, roles_.freeDoubles[0]), slow());
    asm_->lowBits(place, place, Table::PlaceBits);
    return place;
}

void FunctionCompiler::emitCursorKey() {
    const auto [opcode, a, b, c] = *current_;
    const auto& [table, place, high, spare, spare2, spare3] = roles_.free;
    object(b, ValueType::Table, table);
    placeOf(c);
    asm_->shiftRight(high, place, std::countr_zero(Table::FirstEntry));
    asm_->jumpIfNotEqual(high, uint16_t{0}, slow()); // not in the array
    const Fp result = target(a, roles_.freeDoubles[2]);
    asm_->toDouble(result, place);
    write(a, result);
}

void FunctionCompiler::emitCursorValue() {
    const auto [opcode, a, b, c] = *current_;
    const Gp table = object(b, ValueType::Table, roles_.free[0]);
    const auto [begin, index] = elementAt(table, placeOf(c), slow());
    copyElement(begin, index, a);
}

}
