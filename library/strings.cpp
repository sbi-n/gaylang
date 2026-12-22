// 게이문자열. All positions count characters, not bytes.

#include "library/helpers.h"
#include "support/numeric.h"
#include "support/utf8.h"

#include <algorithm>
#include <charconv>
#include <limits>

namespace gay {

namespace {

constexpr size_t NotFound = std::string_view::npos;

Value newString(VirtualMachine& vm, std::string_view text) {
    return vm.heap().newString(std::string(text));
}

// ─── Parts ─────────────────────────────────────────────────

Value split(VirtualMachine& vm, const Arguments& arguments) {
    std::string_view text = arguments.string(0).text;
    const std::string_view separator = arguments.string(1).text;
    NewTable result(vm);
    if (separator.empty()) { // into characters
        for (size_t offset = 0; offset < text.size();) {
            const size_t length = utf8::decode(text, offset).length;
            result.add(vm.newCharacter(text.substr(offset, length)));
            offset += length;
        }
        return result.value();
    }
    for (size_t end = text.find(separator); end != NotFound; end = text.find(separator)) {
        result.add(newString(vm, text.substr(0, end)));
        text.remove_prefix(end + separator.size());
    }
    result.add(newString(vm, text));
    return result.value();
}

Value slice(VirtualMachine& vm, const Arguments& arguments) {
    String& string = arguments.string(0);
    const size_t length = string.length();
    const size_t begin = arguments.place(1, length, 0);
    const size_t end = arguments.place(2, length, length);
    if (begin == 0 && end == length) return arguments[0];
    if (begin >= end) return newString(vm, "");
    const size_t offset = string.offsetOf(begin);
    return newString(vm, string.text.substr(offset, string.offsetOf(end) - offset));
}

enum class Side { Start, End, Both };

template <Side side>
Value trim(VirtualMachine& vm, const Arguments& arguments) {
    const std::string_view text = arguments.string(0).text;
    size_t begin = 0;
    size_t end = 0; // after the last character that is no space
    for (size_t offset = 0; offset < text.size();) {
        const utf8::Decoded character = utf8::decode(text, offset);
        const bool isSpace = utf8::isSpace(character.codepoint);
        if (isSpace && begin == offset) begin += character.length;
        offset += character.length;
        if (!isSpace) end = offset;
    }
    if (side == Side::End) begin = 0;
    if (side == Side::Start) end = text.size();
    if (begin == 0 && end == text.size()) return arguments[0];
    return newString(vm, begin < end ? text.substr(begin, end - begin) : "");
}

// ─── Searching ─────────────────────────────────────────────

Value indexOf(VirtualMachine&, const Arguments& arguments) {
    String& string = arguments.string(0);
    const std::string_view wanted = arguments.string(1).text;
    const size_t begin = arguments.has(2) ? string.offsetOf(arguments.place(2, string.length(), 0)) : 0;
    const size_t offset = string.text.find(wanted, begin);
    return offset == NotFound ? Value() : toValue(string.characterAt(offset));
}

Value lastIndexOf(VirtualMachine&, const Arguments& arguments) {
    String& string = arguments.string(0);
    const size_t offset = string.text.rfind(arguments.string(1).text);
    return offset == NotFound ? Value() : toValue(string.characterAt(offset));
}

Value contains(VirtualMachine&, const Arguments& arguments) {
    return Value(arguments.string(0).text.contains(arguments.string(1).text));
}

Value startsWith(VirtualMachine&, const Arguments& arguments) {
    return Value(arguments.string(0).text.starts_with(arguments.string(1).text));
}

Value endsWith(VirtualMachine&, const Arguments& arguments) {
    return Value(arguments.string(0).text.ends_with(arguments.string(1).text));
}

// ─── New strings ───────────────────────────────────────────

Value replaceAll(VirtualMachine& vm, const Arguments& arguments) {
    std::string_view text = arguments.string(0).text;
    const std::string_view wanted = arguments.string(1).text;
    const std::string_view replacement = arguments.string(2).text;
    if (wanted.empty()) arguments.fail(1, "a text to search for");
    std::string result;
    for (size_t end = text.find(wanted); end != NotFound; end = text.find(wanted)) {
        result.append(text.substr(0, end)).append(replacement);
        vm.requireStringSize(result.size());
        text.remove_prefix(end + wanted.size());
    }
    result += text;
    vm.requireStringSize(result.size());
    return vm.heap().newString(std::move(result));
}

// Only the letters from A to Z have another case here. Hangul has none.
Value toUpper(VirtualMachine& vm, const Arguments& arguments) {
    std::string text(arguments.string(0).text);
    for (char& c : text) c = c >= 'a' && c <= 'z' ? static_cast<char>(c - 'a' + 'A') : c;
    return vm.heap().newString(std::move(text));
}

Value toLower(VirtualMachine& vm, const Arguments& arguments) {
    std::string text(arguments.string(0).text);
    for (char& c : text) c = c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c;
    return vm.heap().newString(std::move(text));
}

Value repeat(VirtualMachine& vm, const Arguments& arguments) {
    const std::string_view text = arguments.string(0).text;
    const size_t count = arguments.count(1);
    if (text.empty()) return arguments[0];
    vm.requireStringSize(count > std::numeric_limits<size_t>::max() / text.size() ? count : count * text.size());
    std::string result;
    result.reserve(count * text.size());
    for (size_t i = 0; i < count; i++) result += text;
    return vm.heap().newString(std::move(result));
}

template <Side side>
Value pad(VirtualMachine& vm, const Arguments& arguments) {
    String& string = arguments.string(0);
    const size_t length = arguments.count(1);
    if (length <= string.length()) return arguments[0];
    const std::string_view filler = arguments.has(2) ? arguments.string(2).text : " ";
    if (filler.empty()) arguments.fail(2, "a text that is not empty");

    std::string padding;
    size_t offset = 0;
    for (size_t missing = length - string.length(); missing > 0; missing--) {
        const size_t size = utf8::decode(filler, offset).length;
        padding += filler.substr(offset, size);
        offset = offset + size < filler.size() ? offset + size : 0;
        vm.requireStringSize(padding.size() + string.text.size());
    }
    const std::string text(string.text);
    return vm.heap().newString(side == Side::Start ? padding + text : text + padding);
}

Value reverse(VirtualMachine& vm, const Arguments& arguments) {
    const std::string_view text = arguments.string(0).text;
    std::string result(text.size(), '\0');
    for (size_t offset = 0; offset < text.size();) {
        const size_t length = utf8::decode(text, offset).length;
        std::ranges::copy(text.substr(offset, length), result.end() - static_cast<ptrdiff_t>(offset + length));
        offset += length;
    }
    return vm.heap().newString(std::move(result));
}

// ─── Numbers ───────────────────────────────────────────────

// Takes no position, so that it can be passed to functions whose callbacks get an index as the second argument.
Value codeOf(VirtualMachine&, const Arguments& arguments) {
    const std::string_view text = arguments.string(0).text;
    return text.empty() ? Value() : toValue(static_cast<size_t>(utf8::decode(text, 0).codepoint));
}

Value fromCodes(VirtualMachine& vm, const Arguments& arguments) {
    constexpr size_t LastCode = 0x10FFFF;
    std::string text;
    for (size_t i = 0; i < arguments.size(); i++) {
        const size_t code = arguments.count(i);
        const bool isSurrogate = code >= 0xD800 && code <= 0xDFFF;
        if (code > LastCode || isSurrogate) arguments.fail(i, "the code of a character");
        utf8::append(text, static_cast<char32_t>(code));
    }
    return vm.heap().newString(std::move(text));
}

std::string formatFixed(double number, int digits) {
    char buffer[512]; // the largest number has 309 digits before the point
    return {buffer, std::to_chars(buffer, std::end(buffer), number, std::chars_format::fixed, digits).ptr};
}

// Whether the number lies exactly in the middle between two numbers with this many digits
bool isHalf(double number, int digits) {
    const double scaled = std::ldexp(number, digits + 1);
    return scaled == std::trunc(scaled) && formatFixed(number, digits + 1).back() == '5';
}

Value withDigits(VirtualMachine& vm, const Arguments& arguments) {
    constexpr size_t MaxDigits = 100;
    double number = arguments.number(0);
    if (arguments.count(1) > MaxDigits) arguments.fail(1, "at most 100 digits");
    const auto digits = static_cast<int>(arguments.count(1));
    if (!std::isfinite(number)) return newString(vm, numeric::format(number));
    // Like 수학.반올림, this rounds a half away from 0.
    if (isHalf(number, digits)) number = std::nextafter(number, std::copysign(std::numeric_limits<double>::infinity(), number));
    return vm.heap().newString(formatFixed(number, digits));
}

constexpr const char* OneText = "(글: 게이문자열) => 게이문자열";
constexpr const char* Question = "(글: 게이문자열, 찾을글: 게이문자열) => 게이부울";
constexpr const char* Padding = "(글: 게이문자열, 길이: 게이숫자, 채울글?: 게이문자열) => 게이문자열";

constexpr BuiltinDefinition Members[] = {
    {"나누기", "(글: 게이문자열, 사이: 게이문자열) => 게이문자열[]", split},
    {"자르기", "(글: 게이문자열, 처음?: 게이숫자, 끝?: 게이숫자) => 게이문자열", slice},
    {"다듬기", OneText, trim<Side::Both>},
    {"앞다듬기", OneText, trim<Side::Start>},
    {"뒤다듬기", OneText, trim<Side::End>},

    {"자리", "(글: 게이문자열, 찾을글: 게이문자열, 처음?: 게이숫자) => 게이숫자 | 보추", indexOf},
    {"끝자리", "(글: 게이문자열, 찾을글: 게이문자열) => 게이숫자 | 보추", lastIndexOf},
    {"포함", Question, contains},
    {"시작하는가", Question, startsWith},
    {"끝나는가", Question, endsWith},

    {"바꾸기", "(글: 게이문자열, 찾을글: 게이문자열, 새글: 게이문자열) => 게이문자열", replaceAll},
    {"대문자", OneText, toUpper},
    {"소문자", OneText, toLower},
    {"반복", "(글: 게이문자열, 횟수: 게이숫자) => 게이문자열", repeat},
    {"앞채우기", Padding, pad<Side::Start>},
    {"뒤채우기", Padding, pad<Side::End>},
    {"뒤집기", OneText, reverse},

    {"코드", "(글: 게이문자열) => 게이숫자 | 보추", codeOf},
    {"코드로", "(...코드들: 게이숫자[]) => 게이문자열", fromCodes},
    {"소수", "(수: 게이숫자, 자리: 게이숫자) => 게이문자열", withDigits},
};

}

extern const std::span<const BuiltinDefinition> StringLibrary = Members;

}
