#pragma once

#include "compiler/types/type.h"

#include <optional>
#include <vector>

// Types like `get_${T}`, which stand for every text of that form
namespace gay::templates {

// Puts literals into the text, and turns a union in a placeholder into a union of templates.
const Type* simplify(TypeStore& store, const TemplateType& type);

const Type* changeCase(TypeStore& store, TextCase textCase, const Type* text);

// Compares a text type with a pattern. Returns what each placeholder stands for, or nothing if the form differs.
// Like in TypeScript, a placeholder takes as little as possible, and one that is followed by another takes one character.
std::optional<std::vector<const Type*>> match(TypeStore& store, const Type* text, const TemplateType& pattern);

// Whether every text of the type also has the form of the pattern
bool isSubtype(TypeStore& store, const Type* text, const TemplateType& pattern);

// `인퍼 N: 게이숫자` in a pattern turns "12" into 12. Returns the text itself if the bound allows any text.
const Type* readAs(TypeStore& store, const Type* text, const Type* bound);

}
