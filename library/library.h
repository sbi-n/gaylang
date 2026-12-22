#pragma once

#include <span>

namespace gay {

class Arguments;
class Value;
class VirtualMachine;

// How a builtin function is written in C++
using BuiltinCode = Value (*)(VirtualMachine& vm, const Arguments& arguments);

// A function or a constant that every file can use. The type is written in the language itself.
struct BuiltinDefinition {
    const char* name;
    const char* type;
    BuiltinCode function = nullptr;
    double constant = 0; // if there is no function
};

// A table of builtins, like 수학. One library has no name: its members are global names, like print.
struct Library {
    const char* name;
    std::span<const BuiltinDefinition> members;
};

// Types that the signatures use, in the language itself. They can also name 객체, the type of every object.
extern const char* const SignatureHelpers;

// Both the compiler and the VM number the global slots in this order: first the members of a library, then its table.
std::span<const Library> libraries();

}
