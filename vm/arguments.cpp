#include "vm/arguments.h"

#include "vm/inspect.h"

#include <algorithm>
#include <cmath>

namespace gay {

double Arguments::wholeNumber(size_t i) const {
    const double value = number(i);
    if (std::trunc(value) != value || std::isinf(value)) fail(i, "a whole number");
    return value;
}

size_t Arguments::count(size_t i) const {
    constexpr double Limit = 9007199254740992; // 2^53
    const double value = wholeNumber(i);
    if (value < 0 || value > Limit) fail(i, "a whole number from 0");
    return static_cast<size_t>(value);
}

size_t Arguments::place(size_t i, size_t length, size_t fallback) const {
    if (!has(i)) return fallback;
    const double wanted = std::isinf(number(i)) ? number(i) : wholeNumber(i);
    const auto end = static_cast<double>(length);
    return static_cast<size_t>(std::clamp(wanted < 0 ? end + wanted : wanted, 0.0, end));
}

void Arguments::fail(size_t i, std::string_view expected) const {
    const Value value = (*this)[i];
    throw RuntimeError("Wrong argument " + std::to_string(i + 1) + " for `" + callee_.name + "`: expected " +
                       std::string(expected) + ", got " + summarize(value) + " (`" + typeName(value) + "`)");
}

}
