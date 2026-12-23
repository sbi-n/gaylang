// print, len and the other names that belong to no library

#include "library/helpers.h"
#include "support/numeric.h"
#include "vm/inspect.h"

#include <chrono>

namespace gay {

namespace {

Value print(VirtualMachine& vm, const Arguments& arguments) {
    std::string line;
    for (size_t i = 0; i < arguments.size(); i++) {
        if (i > 0) line += ' ';
        appendDisplay(line, arguments[i]);
    }
    vm.writeLine(line);
    return {};
}

// Reads one line. 보추 means that there are no more.
Value input(VirtualMachine& vm, const Arguments& arguments) {
    auto line = vm.readLine(arguments.has(0) ? std::string_view(arguments.string(0).text) : "");
    if (!line) return {};
    vm.requireStringSize(line->size());
    return vm.heap().newString(std::move(*line));
}

Value error(VirtualMachine&, const Arguments& arguments) {
    const Value thrown = arguments[0];
    if (!thrown.isString() && !thrown.isTable() && !thrown.isInstance()) arguments.fail(0, "a string, a table or an object");
    throw RuntimeError(thrown);
}

// `len(x)` normally compiles to the Length instruction. This one is used when `len` is passed as a value.
Value len(VirtualMachine& vm, const Arguments& arguments) {
    return vm.lengthOf(arguments[0]);
}

Value type(VirtualMachine& vm, const Arguments& arguments) {
    return vm.heap().newString(typeName(arguments[0]));
}

// Seconds since January 1, 1970 (UTC). The fraction makes it usable for measuring time too.
Value time(VirtualMachine&, const Arguments&) {
    const std::chrono::duration<double> sinceEpoch = std::chrono::system_clock::now().time_since_epoch();
    return Value(sinceEpoch.count());
}

// Seconds, like time. Does not wait for a negative number, so that `sleep(end - time())` works if it is already late.
Value sleep(VirtualMachine& vm, const Arguments& arguments) {
    vm.sleep(arguments.number(0));
    return {};
}

// Takes no base, so that it can be passed to functions whose callbacks get an index as the second argument.
Value tonumber(VirtualMachine&, const Arguments& arguments) {
    if (arguments[0].isNumber()) return arguments[0];
    const auto number = arguments[0].isString() ? numeric::parse(arguments[0].string()->text) : std::nullopt;
    return number ? Value(*number) : Value();
}

Value tostring(VirtualMachine& vm, const Arguments& arguments) {
    if (arguments[0].isString()) return arguments[0];
    std::string text;
    appendDisplay(text, arguments[0]);
    return vm.heap().newString(std::move(text));
}

constexpr BuiltinDefinition Members[] = {
    {"print", "(...값들: 모름[]) => 보추", print},
    {"input", "(물음?: 게이문자열) => 게이문자열 | 보추", input},
    {"error", "(오류: 게이문자열 | 리드온리 { [모름]: 모름 } | 객체) => 절대", error},
    {"len", "(값: 게이문자열 | 게이버퍼 | 리드온리 { [모름]: 모름 }) => 게이숫자", len},
    {"type", R"((값: 모름) =>
        "보추" | "게이숫자" | "게이부울" | "게이문자열" | "게이버퍼" | "게이블" | "게이함수" | "게익체")", type},
    {"time", "() => 게이숫자", time},
    {"sleep", "(초: 게이숫자) => 보추", sleep},
    {"tonumber", "(값: 모름) => 게이숫자 | 보추", tonumber},
    {"tostring", "(값: 모름) => 게이문자열", tostring},
};

}

extern const std::span<const BuiltinDefinition> GlobalFunctions = Members;

}
