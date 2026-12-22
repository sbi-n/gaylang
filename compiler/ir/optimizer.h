#pragma once

#include "compiler/ir/ir.h"

namespace gay::ir {

// Constant folding, copy propagation, dead code elimination and block cleanup.
// Leaves the blocks in execution order.
void simplify(Function& function);

// The last step, after all calls are inlined: speeds up the loops and combines instructions.
void prepareForBytecode(Function& function);

}
