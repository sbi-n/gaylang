#pragma once

#include "bytecode/program.h"
#include "compiler/ir/ir.h"

#include <memory>

namespace gay::codegen {

// Turns an IR function into bytecode. Returns nullptr if the function is too large.
std::unique_ptr<FunctionCode> emit(const ir::Function& function);

}
