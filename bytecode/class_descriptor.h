#pragma once

#include "bytecode/constant.h"

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace gay {

// What is known about a 게익체 while the program runs. The code usually finds a member by its number. Only a value that
// can have several types, and an `아무거나`, need the names. Nobody knows the type of an `아무거나`, so whatever it does
// with an object is checked here: nothing in the object may get a wrong type.

struct FieldDescriptor {
    std::string name;
    std::string owner;       // the 게익체 that declares it
    bool isPrivate = false;  // 내부
    bool isReadonly = false; // 리드온리
    bool isDynamicSafe = false;      // whether an 아무거나 may hold every table and function that can be in it
    std::optional<TypeGuard> guard;  // what an 아무거나 may write to it. Empty if the value alone does not show its type.
};

struct MethodDescriptor {
    std::string name;
    std::string owner;
    std::optional<uint32_t> function; // its index in the program. Empty if it has no body.
    bool isPrivate = false;
    bool isDynamicSafe = false; // whether the arguments of an 아무거나 can be checked, and the result can be one again
};

struct ClassDescriptor {
    std::string name;
    std::optional<uint32_t> parent; // its index in the program. Empty only for the one that all others extend.
    // Both with those of the parents. The fields are in the order in which an object stores them.
    std::vector<FieldDescriptor> fields;
    std::vector<MethodDescriptor> methods;
};

}
