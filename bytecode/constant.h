#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <variant>
#include <vector>

namespace gay {

// A function that captures nothing, by its index in the program. It is one and the same value wherever it is used.
struct FunctionReference {
    uint32_t index;

    bool operator==(const FunctionReference&) const = default;
};

using Constant = std::variant<std::monostate, bool, double, std::string, FunctionReference>;

// A rule that checks at run time whether a value has a type. Used where an `아무거나` enters a typed place.
struct TypeGuard {
    std::string typeName;
    bool allowsNull = false;
    bool allowsNumber = false;
    bool allowsString = false;
    bool allowsTable = false;
    bool allowsFunction = false;
    bool allowsBuffer = false;
    std::vector<uint32_t> classes;  // the 게익체 whose objects are accepted, by their index in the program
    std::vector<Constant> literals; // the only other values accepted, such as 찐, 3 or "원"

    bool operator==(const TypeGuard&) const = default;
};

std::string describe(const Constant& constant);

}

template <>
struct std::hash<gay::FunctionReference> {
    size_t operator()(const gay::FunctionReference& function) const noexcept { return std::hash<uint32_t>{}(function.index); }
};
