#pragma once

#include "compiler/ir/ir.h"

#include <optional>

namespace gay::codegen {

struct RegisterAssignment {
    std::vector<uint16_t> physical; // virtual register → physical register
    uint32_t count = 0;
};

// Lets virtual registers that are never live together share a physical register (linear scan).
// Returns nullopt if the function needs more registers than there are.
std::optional<RegisterAssignment> allocateRegisters(const ir::Function& function);

}
