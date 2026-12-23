// 게이블

#include "library/helpers.h"
#include "library/merge_sort.h"
#include "vm/inspect.h"

#include <algorithm>
#include <ranges>
#include <unordered_map>
#include <utility>

namespace gay {

namespace {

bool holds(VirtualMachine& vm, Value condition, Value value, Value key) {
    return vm.call(condition, {value, key}).isTruthy();
}

// ─── Changing a list ───────────────────────────────────────

Value insert(VirtualMachine& vm, const Arguments& arguments) {
    Table& list = arguments.table(0);
    const size_t end = list.listEnd();
    size_t index = end;
    if (arguments.has(2)) {
        const double wanted = arguments.wholeNumber(2);
        const auto last = static_cast<double>(end);
        if (wanted > last || wanted < -last) arguments.fail(2, "a position in a list that ends at " + std::to_string(end));
        index = arguments.place(2, end, end);
    }
    list.insertAt(vm.heap().pool(), index, arguments[1]);
    return {};
}

Value remove(VirtualMachine& vm, const Arguments& arguments) {
    Table& list = arguments.table(0);
    const size_t end = list.listEnd();
    double index = static_cast<double>(end) - 1;
    if (arguments.has(1)) {
        index = arguments.wholeNumber(1);
        if (index < 0) index += static_cast<double>(end);
    }
    if (index < 0 || index >= static_cast<double>(end)) return {};
    const Value removed = list.get(Value(index));
    list.removeAt(vm.heap().pool(), static_cast<size_t>(index));
    return removed;
}

Value clear(VirtualMachine&, const Arguments& arguments) {
    arguments.table(0).clear();
    return {};
}

// ─── New lists ─────────────────────────────────────────────

Value slice(VirtualMachine& vm, const Arguments& arguments) {
    const Table& list = arguments.list(0);
    const size_t length = list.listEnd();
    const size_t begin = arguments.place(1, length, 0);
    const size_t end = arguments.place(2, length, length);
    NewTable result(vm);
    for (const auto [index, value] : list.elements()) {
        if (index >= begin && index < end) result.add(value);
    }
    return result.value();
}

Value concat(VirtualMachine& vm, const Arguments& arguments) {
    NewTable result(vm);
    for (size_t i = 0; i < arguments.size(); i++) result.addAll(arguments.list(i));
    return result.value();
}

Value merge(VirtualMachine& vm, const Arguments& arguments) {
    NewTable result(vm);
    for (size_t i = 0; i < arguments.size(); i++) {
        for (const auto [key, value] : Entries(arguments.table(i))) result.set(key, value);
    }
    return result.value();
}

Value reverse(VirtualMachine& vm, const Arguments& arguments) {
    std::vector<Table::Element> elements = arguments.list(0).elements();
    NewTable result(vm);
    for (const auto [_, value] : std::views::reverse(elements)) result.add(value);
    return result.value();
}

Value make(VirtualMachine& vm, const Arguments& arguments) {
    const size_t count = arguments.count(0);
    const Value function = arguments.function(1);
    NewTable result(vm);
    for (size_t i = 0; i < count; i++) result.add(vm.call(function, {toValue(i)}));
    return result.value();
}

Value flatten(VirtualMachine& vm, const Arguments& arguments) {
    NewTable result(vm);
    for (const auto [_, list] : Entries(arguments.list(0))) {
        if (!list.isTable()) arguments.fail(0, "a list of lists");
        result.addAll(*list.table());
    }
    return result.value();
}

Value flatMap(VirtualMachine& vm, const Arguments& arguments) {
    const Value function = arguments.function(1);
    NewTable result(vm);
    for (const auto [key, value] : Entries(arguments.list(0))) {
        const Value list = vm.call(function, {value, key});
        if (!list.isTable()) throw RuntimeError("The function for `게이블.펼쳐바꾸기` must return a list, got " + summarize(list));
        result.addAll(*list.table());
    }
    return result.value();
}

Value unique(VirtualMachine& vm, const Arguments& arguments) {
    Table& seen = *vm.heap().newTable(); // the values are its keys
    NewTable result(vm);
    for (const auto [_, value] : Entries(arguments.list(0))) {
        const bool isNaN = value.isNumber() && std::isnan(value.number()); // cannot be a key, and equals nothing
        if (!isNaN && seen.get(value).isTruthy()) continue;
        if (!isNaN) seen.set(vm.heap().pool(), value, Value(true));
        result.add(value);
    }
    return result.value();
}

Value shuffle(VirtualMachine& vm, const Arguments& arguments) {
    std::vector<Table::Element> elements = arguments.list(0).elements();
    for (size_t i = elements.size(); i > 1; i--) std::swap(elements[i - 1], elements[vm.random()() % i]);
    NewTable result(vm);
    for (const auto [_, value] : elements) result.add(value);
    return result.value();
}

// ─── Order ─────────────────────────────────────────────────

// Compares numbers with numbers, or strings with strings.
class NaturalOrder {
public:
    explicit NaturalOrder(const char* function) : function_(function) {}

    bool operator()(Value left, Value right) const {
        if (left.isNumber() && right.isNumber()) return left.number() < right.number();
        if (left.isString() && right.isString()) return left.string()->text < right.string()->text;
        throw RuntimeError(std::string("`") + function_ + "` cannot compare " + summarize(left) + " and " + summarize(right));
    }

private:
    const char* function_;
};

Value sort(VirtualMachine& vm, const Arguments& arguments) {
    NewTable result(vm); // also keeps the values alive while the function runs
    result.addAll(arguments.list(0));
    std::vector<Value> values;
    for (const auto [_, value] : Entries(result.table())) values.push_back(value);

    if (arguments.has(1)) {
        const Value function = arguments.function(1);
        // Both `가 < 나` and `가 - 나` can say that 가 comes first.
        mergeSort(values, [&](Value left, Value right) {
            const Value answer = vm.call(function, {left, right});
            return answer.isNumber() ? answer.number() < 0 : answer.isTruthy();
        });
    } else if (std::ranges::all_of(values, &Value::isNumber)) {
        mergeSort(values, [](Value left, Value right) { return left.number() < right.number(); });
    } else {
        mergeSort(values, NaturalOrder("게이블.정렬"));
    }
    for (size_t i = 0; i < values.size(); i++) result.table().set(vm.heap().pool(), toValue(i), values[i]);
    return result.value();
}

// The first value that no other one comes before. The optional function says what to compare.
template <typename ComesFirst>
Value findBest(VirtualMachine& vm, const Arguments& arguments, ComesFirst comesFirst) {
    Value& best = vm.keep({});
    Value& bestRank = vm.keep({});
    for (const auto [_, value] : Entries(arguments.table(0))) {
        const Value rank = arguments.has(1) ? vm.call(arguments.function(1), {value}) : value;
        if (!best.isNull() && !comesFirst(rank, bestRank)) continue;
        best = value;
        bestRank = rank;
    }
    return best;
}

Value minimum(VirtualMachine& vm, const Arguments& arguments) {
    return findBest(vm, arguments, NaturalOrder("게이블.최소"));
}

Value maximum(VirtualMachine& vm, const Arguments& arguments) {
    const NaturalOrder isLess("게이블.최대");
    return findBest(vm, arguments, [&](Value left, Value right) { return isLess(right, left); });
}

// ─── Functions for every entry ─────────────────────────────

Value map(VirtualMachine& vm, const Arguments& arguments) {
    const Value function = arguments.function(1);
    NewTable result(vm);
    for (const auto [key, value] : Entries(arguments.table(0))) {
        const Value changed = vm.call(function, {value, key});
        result.table().set(vm.heap().pool(), key, changed);
    }
    return result.value();
}

Value filter(VirtualMachine& vm, const Arguments& arguments) {
    const Value condition = arguments.function(1);
    NewTable result(vm);
    for (const auto [key, value] : Entries(arguments.list(0))) {
        if (holds(vm, condition, value, key)) result.add(value);
    }
    return result.value();
}

Value reduce(VirtualMachine& vm, const Arguments& arguments) {
    const Value function = arguments.function(1);
    Value total = arguments[2];
    for (const auto [key, value] : Entries(arguments.table(0))) total = vm.call(function, {total, value, key});
    return total;
}

Value find(VirtualMachine& vm, const Arguments& arguments) {
    const Value condition = arguments.function(1);
    for (const auto [key, value] : Entries(arguments.table(0))) {
        if (holds(vm, condition, value, key)) return value;
    }
    return {};
}

Value findKey(VirtualMachine& vm, const Arguments& arguments) {
    const Value condition = arguments.function(1);
    for (const auto [key, value] : Entries(arguments.table(0))) {
        if (holds(vm, condition, value, key)) return key;
    }
    return {};
}

Value any(VirtualMachine& vm, const Arguments& arguments) {
    return Value(!findKey(vm, arguments).isNull());
}

Value all(VirtualMachine& vm, const Arguments& arguments) {
    const Value condition = arguments.function(1);
    for (const auto [key, value] : Entries(arguments.table(0))) {
        if (!holds(vm, condition, value, key)) return Value(false);
    }
    return Value(true);
}

Value group(VirtualMachine& vm, const Arguments& arguments) {
    const Value function = arguments.function(1);
    NewTable result(vm);
    for (const auto [key, value] : Entries(arguments.list(0))) {
        const Value name = vm.call(function, {value, key});
        Value list = name.isNull() ? Value() : result.table().get(name);
        if (list.isNull()) {
            list = Value(ValueType::Table, vm.heap().newTable());
            result.set(name, list);
        }
        vm.setIndex(list, toValue(list.table()->length()), value);
    }
    return result.value();
}

// ─── Looking at a table ────────────────────────────────────

Value keyOf(VirtualMachine&, const Arguments& arguments) {
    for (const auto [key, value] : Entries(arguments.table(0))) {
        if (isEqual(value, arguments[1])) return key;
    }
    return {};
}

Value contains(VirtualMachine& vm, const Arguments& arguments) {
    return Value(!keyOf(vm, arguments).isNull());
}

Value sum(VirtualMachine&, const Arguments& arguments) {
    double total = 0;
    for (const auto [_, value] : Entries(arguments.table(0))) {
        if (!value.isNumber()) arguments.fail(0, "a table of numbers");
        total += value.number();
    }
    return Value(total);
}

Value join(VirtualMachine& vm, const Arguments& arguments) {
    const std::string_view separator = arguments.string(1).text;
    std::string text;
    bool isFirst = true;
    for (const auto [_, value] : Entries(arguments.table(0))) {
        if (!std::exchange(isFirst, false)) text += separator;
        appendDisplay(text, value);
        vm.requireStringSize(text.size());
    }
    return vm.heap().newString(std::move(text));
}

Value keys(VirtualMachine& vm, const Arguments& arguments) {
    NewTable result(vm);
    for (const auto [key, _] : Entries(arguments.table(0))) result.add(key);
    return result.value();
}

Value values(VirtualMachine& vm, const Arguments& arguments) {
    NewTable result(vm);
    result.addAll(arguments.table(0));
    return result.value();
}

Value pairs(VirtualMachine& vm, const Arguments& arguments) {
    NewTable result(vm);
    for (const auto [key, value] : Entries(arguments.table(0))) {
        Table* pair = vm.heap().newTable(0, 2);
        pair->set(vm.heap().pool(), Value(0.0), key);
        pair->set(vm.heap().pool(), Value(1.0), value);
        result.add({ValueType::Table, pair});
    }
    return result.value();
}

Value fromPairs(VirtualMachine& vm, const Arguments& arguments) {
    NewTable result(vm);
    for (const auto [_, pair] : Entries(arguments.table(0))) {
        if (!pair.isTable()) arguments.fail(0, "a list of `[key, value]`");
        result.set(pair.table()->get(Value(0.0)), pair.table()->get(Value(1.0)));
    }
    return result.value();
}

// ─── Copies ────────────────────────────────────────────────

Value copy(VirtualMachine& vm, const Arguments& arguments) {
    NewTable result(vm);
    result.table().copyFrom(vm.heap().pool(), arguments.table(0));
    return result.value();
}

// Copies the tables inside too. A table that appears several times is copied once, so that cycles stay cycles.
Value deepCopy(VirtualMachine& vm, const Arguments& arguments) {
    if (!arguments[0].isTable()) return arguments[0];
    std::unordered_map<const Table*, Table*> copies;
    std::vector<const Table*> waiting;
    const auto copyOf = [&](Value value) {
        if (!value.isTable()) return value;
        const auto [known, isNew] = copies.try_emplace(value.table());
        if (isNew) {
            known->second = vm.heap().newTable();
            waiting.push_back(value.table());
        }
        return Value(ValueType::Table, known->second);
    };
    const Value result = copyOf(arguments[0]);
    while (!waiting.empty()) {
        const Table* source = waiting.back();
        waiting.pop_back();
        Table& target = *copies.at(source);
        for (const auto [key, value] : Entries(*source)) target.set(vm.heap().pool(), key, copyOf(value));
    }
    return result;
}

// Functions that go through a table as `{ [K]: V }` work for lists and for any other table. `목록` parameters are lists,
// and the elements of the results get new positions without gaps.
constexpr BuiltinDefinition Members[] = {
    {"넣기", "<T>(목록: T[], 값: T, 자리?: 게이숫자) => 보추", insert},
    {"빼기", "<T>(목록: T[], 자리?: 게이숫자) => T | 보추", remove},
    {"비우기", "<K, V>(표: { [K]: V }) => 보추", clear},

    {"자르기", "<T>(목록: 리드온리 T[], 처음?: 게이숫자, 끝?: 게이숫자) => T[]", slice},
    {"합치기", "<T>(...목록들: (리드온리 T[])[]) => T[]", concat},
    {"겹치기", "<K, V>(...표들: (리드온리 { [K]: V })[]) => { [K]: V }", merge},
    {"뒤집기", "<T>(목록: 리드온리 T[]) => T[]", reverse},
    {"만들기", "<T>(개수: 게이숫자, 함수: (자리: 게이숫자) => T) => T[]", make},
    {"펼치기", "<T>(목록: 리드온리 (리드온리 T[])[]) => T[]", flatten},
    {"중복없이", "<T>(목록: 리드온리 T[]) => T[]", unique},
    {"섞기", "<T>(목록: 리드온리 T[]) => T[]", shuffle},
    {"정렬", "<T>(목록: 리드온리 T[], 먼저: ((가: T, 나: T) => 게이부울 | 게이숫자) | 견줌<T>) => T[]", sort},

    {"바꾸기", "<K, V, U>(표: 리드온리 { [K]: V }, 함수: (값: V, 열쇠: K) => U) => { [K]: U }", map},
    {"펼쳐바꾸기", "<T, U>(목록: 리드온리 T[], 함수: (값: T, 자리: 게이숫자) => 리드온리 U[]) => U[]", flatMap},
    {"거르기", "<T, U: T = T>(목록: 리드온리 T[], 함수: (값: T, 자리: 게이숫자) => 값 인 U) => U[]", filter},
    {"줄이기", "<K, V, U>(표: 리드온리 { [K]: V }, 함수: (모음: U, 값: V, 열쇠: K) => U, 처음: U) => U", reduce},
    {"묶기", "<T, K>(목록: 리드온리 T[], 함수: (값: T, 자리: 게이숫자) => K) => { [K]: T[] }", group},
    {"찾기", "<K, V, U: V = V>(표: 리드온리 { [K]: V }, 함수: (값: V, 열쇠: K) => 값 인 U) => U | 보추", find},
    {"자리찾기", "<K, V>(표: 리드온리 { [K]: V }, 함수: (값: V, 열쇠: K) => 게이부울) => K | 보추", findKey},
    {"하나라도", "<K, V>(표: 리드온리 { [K]: V }, 함수: (값: V, 열쇠: K) => 게이부울) => 게이부울", any},
    {"모두", "<K, V>(표: 리드온리 { [K]: V }, 함수: (값: V, 열쇠: K) => 게이부울) => 게이부울", all},

    {"자리", "<K, V>(표: 리드온리 { [K]: V }, 값: V) => K | 보추", keyOf},
    {"포함", "<V>(표: 리드온리 { [모름]: V }, 값: V) => 게이부울", contains},
    {"합", "(표: 리드온리 { [모름]: 게이숫자 }) => 게이숫자", sum},
    {"최소", "<T>(표: 리드온리 { [모름]: T }, 기준: ((값: T) => 게이숫자 | 게이문자열) | 견줌<T>) => T | 보추", minimum},
    {"최대", "<T>(표: 리드온리 { [모름]: T }, 기준: ((값: T) => 게이숫자 | 게이문자열) | 견줌<T>) => T | 보추", maximum},
    {"잇기", "(표: 리드온리 { [모름]: 모름 }, 사이: 게이문자열) => 게이문자열", join},

    {"키들", "<K>(표: 리드온리 { [K]: 모름 }) => K[]", keys},
    {"값들", "<V>(표: 리드온리 { [모름]: V }) => V[]", values},
    {"짝들", "<K, V>(표: 리드온리 { [K]: V }) => [K, V][]", pairs},
    {"짝으로", "<K, V>(짝들: 리드온리 (리드온리 [K, V])[]) => { [K]: V }", fromPairs},
    {"복사", "<T: 리드온리 { [모름]: 모름 }>(표: 리드온리 T) => T", copy},
    {"깊은복사", "<T>(값: T) => T", deepCopy},
};

}

extern const std::span<const BuiltinDefinition> TableLibrary = Members;

}
