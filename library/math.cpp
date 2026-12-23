// 수학

#include "library/helpers.h"

#include <algorithm>
#include <limits>
#include <numbers>

namespace gay {

namespace {

// A function of one number, like std::floor
template <double (*Function)(double)>
Value ofOne(VirtualMachine&, const Arguments& arguments) {
    return Value(Function(arguments.number(0)));
}

double sign(double x) {
    return x > 0 ? 1 : x < 0 ? -1 : x; // keeps 0, -0 and NaN
}

double toRadians(double degrees) {
    return degrees * (std::numbers::pi / 180);
}

double toDegrees(double radians) {
    return radians * (180 / std::numbers::pi);
}

// Some systems miss the root of a cube like 27 by a little, so this corrects it once.
double cubeRoot(double x) {
    const double root = std::cbrt(x);
    if (root == 0 || !std::isfinite(root)) return root;
    // How much root * root * root differs from x. fma does not round in between.
    const double square = root * root;
    const double difference = std::fma(square, root, -x) + std::fma(root, root, -square) * root;
    return root - difference / (3 * square);
}

double roundTo(double x, double digits) {
    // Past this many digits, a double has nothing left to round.
    constexpr double MaxDigits = 308;
    if (digits > MaxDigits || !std::isfinite(x)) return x;
    if (digits < -MaxDigits) return 0;
    const double scale = std::pow(10, std::fabs(digits));
    const double scaled = digits >= 0 ? x * scale : x / scale;
    if (!std::isfinite(scaled)) return x;
    return digits >= 0 ? std::round(scaled) / scale : std::round(scaled) * scale;
}

Value roundDigits(VirtualMachine&, const Arguments& arguments) {
    return Value(roundTo(arguments.number(0), arguments.wholeNumber(1)));
}

template <typename Choose>
Value choose(const Arguments& arguments, Choose choose) {
    double chosen = arguments.number(0);
    for (size_t i = 1; i < arguments.size(); i++) {
        const double next = arguments.number(i);
        if (std::isnan(next) || choose(next, chosen)) chosen = next;
        if (std::isnan(chosen)) break;
    }
    return Value(chosen);
}

Value minimum(VirtualMachine&, const Arguments& arguments) {
    return choose(arguments, std::less());
}

Value maximum(VirtualMachine&, const Arguments& arguments) {
    return choose(arguments, std::greater());
}

Value clamp(VirtualMachine&, const Arguments& arguments) {
    const double low = arguments.number(1);
    const double high = arguments.number(2);
    if (!(low <= high)) arguments.fail(2, "a number that is not below the minimum");
    return Value(std::clamp(arguments.number(0), low, high));
}

Value interpolate(VirtualMachine&, const Arguments& arguments) {
    return Value(std::lerp(arguments.number(0), arguments.number(1), arguments.number(2)));
}

Value hypotenuse(VirtualMachine&, const Arguments& arguments) {
    double length = 0;
    for (size_t i = 0; i < arguments.size(); i++) length = std::hypot(length, arguments.number(i));
    return Value(length);
}

Value angle(VirtualMachine&, const Arguments& arguments) {
    return Value(std::atan2(arguments.number(0), arguments.number(1)));
}

// ─── Random numbers ────────────────────────────────────────

Value random(VirtualMachine& vm, const Arguments&) {
    return Value(static_cast<double>(vm.random()() >> 11) * 0x1p-53);
}

// Both ends can come out.
Value randomWhole(VirtualMachine& vm, const Arguments& arguments) {
    constexpr double Limit = 9007199254740992; // 2^53
    const double low = arguments.wholeNumber(0);
    const double high = arguments.wholeNumber(1);
    if (high < low) arguments.fail(1, "a number that is not below the first one");
    if (std::fabs(low) > Limit || std::fabs(high) > Limit) arguments.fail(std::fabs(low) > Limit ? 0 : 1, "a smaller number");
    const auto count = static_cast<uint64_t>(high - low) + 1;
    // Skips the last, incomplete round of numbers, so that every result is equally likely.
    const uint64_t end = std::numeric_limits<uint64_t>::max() / count * count;
    uint64_t number = vm.random()();
    while (number >= end) number = vm.random()();
    return Value(low + static_cast<double>(number % count));
}

Value seedRandom(VirtualMachine& vm, const Arguments& arguments) {
    vm.random().seed(static_cast<uint64_t>(static_cast<int64_t>(arguments.wholeNumber(0))));
    return {};
}

// ─── Questions ─────────────────────────────────────────────

Value isWhole(VirtualMachine&, const Arguments& arguments) {
    return Value(arguments[0].isNumber() && std::isfinite(arguments[0].number()) &&
                 std::trunc(arguments[0].number()) == arguments[0].number());
}

Value isNaN(VirtualMachine&, const Arguments& arguments) {
    return Value(arguments[0].isNumber() && std::isnan(arguments[0].number()));
}

Value isFinite(VirtualMachine&, const Arguments& arguments) {
    return Value(arguments[0].isNumber() && std::isfinite(arguments[0].number()));
}

constexpr const char* OneNumber = "(수: 게이숫자) => 게이숫자";
constexpr const char* AnyNumbers = "(수: 게이숫자, ...수들: 게이숫자[]) => 게이숫자";
constexpr const char* Question = "(값: 모름) => 게이부울";

constexpr BuiltinDefinition Members[] = {
    {.name = "파이", .type = "게이숫자", .constant = std::numbers::pi},
    {.name = "자연상수", .type = "게이숫자", .constant = std::numbers::e},
    {.name = "무한", .type = "게이숫자", .constant = std::numeric_limits<double>::infinity()},
    {.name = "난", .type = "게이숫자", .constant = std::numeric_limits<double>::quiet_NaN()},

    {"내림", OneNumber, ofOne<std::floor>},
    {"올림", OneNumber, ofOne<std::ceil>},
    {"반올림", OneNumber, ofOne<std::round>},
    {"버림", OneNumber, ofOne<std::trunc>},
    {"자리반올림", "(수: 게이숫자, 자리: 게이숫자) => 게이숫자", roundDigits},
    {"절댓값", OneNumber, ofOne<std::fabs>},
    {"부호", OneNumber, ofOne<sign>},
    {"최소", AnyNumbers, minimum},
    {"최대", AnyNumbers, maximum},
    {"가두기", "(수: 게이숫자, 최소: 게이숫자, 최대: 게이숫자) => 게이숫자", clamp},
    {"보간", "(처음: 게이숫자, 끝: 게이숫자, 비율: 게이숫자) => 게이숫자", interpolate},

    {"제곱근", OneNumber, ofOne<std::sqrt>},
    {"세제곱근", OneNumber, ofOne<cubeRoot>},
    {"빗변", AnyNumbers, hypotenuse},
    {"지수", OneNumber, ofOne<std::exp>},
    {"자연로그", OneNumber, ofOne<std::log>},
    {"상용로그", OneNumber, ofOne<std::log10>},
    {"이진로그", OneNumber, ofOne<std::log2>},

    {"사인", OneNumber, ofOne<std::sin>},
    {"코사인", OneNumber, ofOne<std::cos>},
    {"탄젠트", OneNumber, ofOne<std::tan>},
    {"아크사인", OneNumber, ofOne<std::asin>},
    {"아크코사인", OneNumber, ofOne<std::acos>},
    {"아크탄젠트", OneNumber, ofOne<std::atan>},
    {"각도", "(y: 게이숫자, x: 게이숫자) => 게이숫자", angle},
    {"라디안으로", OneNumber, ofOne<toRadians>},
    {"도로", OneNumber, ofOne<toDegrees>},

    {"난수", "() => 게이숫자", random},
    {"정수난수", "(처음: 게이숫자, 끝: 게이숫자) => 게이숫자", randomWhole},
    {"난수고정", "(씨앗: 게이숫자) => 보추", seedRandom},

    {"정수인가", Question, isWhole},
    {"난인가", Question, isNaN},
    {"유한한가", Question, isFinite},
};

}

extern const std::span<const BuiltinDefinition> MathLibrary = Members;

}
