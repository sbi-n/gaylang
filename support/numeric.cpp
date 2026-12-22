#include "support/numeric.h"

#include <charconv>
#include <cstdlib>

namespace gay::numeric {

double floorModuloSlow(double left, double right) {
    double remainder = std::fmod(left, right);
    if (remainder != 0 && (remainder < 0) != (right < 0)) remainder += right;
    return remainder;
}

void append(std::string& out, double value) {
    if (std::isnan(value)) {
        out += "NaN";
        return;
    }
    if (std::isinf(value)) {
        out += value > 0 ? "Infinity" : "-Infinity";
        return;
    }

    char buffer[64];
    char* const end = buffer + sizeof buffer;
    const double magnitude = std::fabs(value);
    constexpr double SmallIntegerLimit = 1e15;
    if (magnitude < SmallIntegerLimit && std::trunc(value) == value) {
        out.append(buffer, std::to_chars(buffer, end, static_cast<int64_t>(value)).ptr);
        return;
    }
    const bool isReadable = magnitude >= 1e-6 && magnitude < 1e21;
    const auto shape = isReadable ? std::chars_format::fixed : std::chars_format::scientific;
    out.append(buffer, std::to_chars(buffer, end, value, shape).ptr);
}

std::string format(double value) {
    std::string out;
    append(out, value);
    return out;
}

namespace {

std::optional<double> parseInteger(std::string_view digits, int base) {
    if (digits.empty()) return std::nullopt;
    double value = 0;
    for (const char& c : digits) {
        int digit = 0;
        if (std::from_chars(&c, &c + 1, digit, base).ec != std::errc()) return std::nullopt;
        value = value * base + digit;
    }
    return std::isfinite(value) ? std::optional(value) : std::nullopt;
}

std::optional<double> parseUnsigned(std::string_view text) {
    const std::string_view prefix = text.substr(0, 2);
    if (prefix == "0x" || prefix == "0X") return parseInteger(text.substr(2), 16);
    if (prefix == "0o" || prefix == "0O") return parseInteger(text.substr(2), 8);
    if (prefix == "0b" || prefix == "0B") return parseInteger(text.substr(2), 2);

    return parseDecimal(std::string(text));
}

}

std::optional<double> parseDecimal(const std::string& text) {
    // strtod also reads "inf", "nan", spaces and a sign, which are not decimal digits.
    const bool startsNumber = !text.empty() && ((text.front() >= '0' && text.front() <= '9') || text.front() == '.');
    if (!startsNumber) return std::nullopt;
    // std::from_chars would do, but macOS only has it for doubles since version 26.
    char* end = nullptr;
    const double value = std::strtod(text.c_str(), &end);
    const bool isTooSmall = value == 0 && text.find_first_of("123456789") < text.find_first_of("eE");
    if (end != text.c_str() + text.size() || !std::isfinite(value) || isTooSmall) return std::nullopt;
    return value;
}

std::optional<double> parse(std::string_view text) {
    constexpr std::string_view Blanks = " \t\r\n";
    const size_t begin = text.find_first_not_of(Blanks);
    if (begin == std::string_view::npos) return std::nullopt;
    text = text.substr(begin, text.find_last_not_of(Blanks) - begin + 1);

    const bool isNegative = text.starts_with('-');
    if (isNegative || text.starts_with('+')) text.remove_prefix(1);
    const std::optional<double> value = parseUnsigned(text);
    return value && isNegative ? -*value : value;
}

}
