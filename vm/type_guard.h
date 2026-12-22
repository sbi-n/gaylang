#pragma once

#include "bytecode/constant.h"
#include "vm/value.h"

#include <string>

namespace gay {

bool matches(const TypeGuard& guard, Value value);
// Throws "<what>: expected `게이숫자`, got ...".
[[noreturn]] void failGuard(const TypeGuard& guard, Value value, const std::string& what);

}
