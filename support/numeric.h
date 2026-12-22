#pragma once

#include <cmath>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

// Arithmetic shared by constant folding and the VM, so that both always give the same answer.
namespace gay::numeric {

inline double floorDivide(double left, double right) {
    return std::floor(left / right);
}

double floorModuloSlow(double left, double right);

// The remainder has the sign of the divisor.
inline double floorModulo(double left, double right) {
    // fmod is slow. For integers, integer division gives the same answer.
    constexpr double ExactLimit = 9007199254740992; // 2^53
    if (std::fabs(left) <= ExactLimit && std::fabs(right) <= ExactLimit) {
        const auto dividend = static_cast<int64_t>(left);
        const auto divisor = static_cast<int64_t>(right);
        const bool isExact = static_cast<double>(dividend) == left && static_cast<double>(divisor) == right;
        if (isExact && divisor != 0) {
            const int64_t remainder = dividend % divisor;
            if (remainder == 0) return std::copysign(0.0, left); // keep the sign of zero, like fmod
            return static_cast<double>((remainder < 0) != (divisor < 0) ? remainder + divisor : remainder);
        }
    }
    return floorModuloSlow(left, right);
}

// The way print shows a number
void append(std::string& out, double value);
std::string format(double value);

// The number that digits with an optional fraction and exponent spell. Returns nullopt for any other text, and if the
// number is out of range.
std::optional<double> parseDecimal(const std::string& text);

// The number that a text spells, in any form that the source accepts, with an optional sign and spaces around it
std::optional<double> parse(std::string_view text);

}
