#pragma once

#include "bytecode/constant.h"
#include "compiler/types/type.h"

namespace gay::ir {

// The rule for the values of a type. Its typeName is empty if there is nothing to check.
TypeGuard guardFor(TypeStore& store, const Type* type);

}
