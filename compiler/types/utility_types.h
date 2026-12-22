#pragma once

#include "compiler/semantic/symbol.h"
#include "compiler/types/type.h"

#include <string_view>

namespace gay {

// Types that every file can use without a declaration, like 페이셜<T>. A file can also declare its own type of that name.
extern const std::string_view UtilityTypesSource;

// The ones that cannot be written in the language itself, like 어퍼케이스<T>
void declareIntrinsicTypes(TypeStore& store, SymbolArena& symbols, Scope& scope);

}
