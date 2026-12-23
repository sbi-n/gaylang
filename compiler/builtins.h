#pragma once

#include "compiler/semantic/symbol.h"
#include "compiler/types/type.h"

#include <string>

namespace gay {

// The names that every file can use without declaring them. The types of the builtin functions are written in the
// language itself, so declaring them takes three steps:
//   1) the names of the primitive types  2) compile builtinTypesSource() with them  3) the values, with those types

void declareBuiltinTypes(TypeStore& store, SymbolArena& symbols, Scope& scope);

// The utility types and the signatures of all builtin functions
std::string builtinTypesSource();
// The scope around that source, with the types that only the signatures can name
const Scope& declareSignatureTypes(TypeStore& store, SymbolArena& symbols, const Scope& outer);

// types: the top-level scope of the compiled source
void declareBuiltinValues(TypeStore& store, SymbolArena& symbols, const Scope& types, Scope& scope);

// Adds a name of the program around the compiler, or replaces the one that was there. If a library is given, the name
// becomes a member of it.
const Symbol& declareForeignValue(TypeStore& store, SymbolArena& symbols, const std::string& library, const std::string& name,
                                  const Type* type, Scope& scope);

}
