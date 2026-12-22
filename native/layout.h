#pragma once

#include "vm/table.h"

#include <cstdint>
#include <optional>

namespace gay::native {

// Where machine code finds the parts of objects, in bytes from the start of each
struct Layout {
    int32_t interned; // String
    int32_t function; // Closure
    int32_t captures;
    int32_t content;  // Box
    int32_t type;     // Instance
    int32_t fields;
    int32_t methods;  // LoadedClass
    Table::Layout table;

    // Returns nullopt if a std::vector is not what machine code expects: a pointer to the first element, then one to the
    // end of the last element, and then one to the end of the memory.
    static std::optional<Layout> find();
};

}
