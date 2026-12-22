#pragma once

#include "compiler/ir/ir.h"

#include <unordered_map>

namespace gay::ir {

// Puts the code of small functions in the place of the calls to them. Remembers those functions, also for the files
// and REPL lines that are compiled later.
class Inliner {
public:
    // Simplifies the function and inlines the calls in it. The functions it calls must have gone through this before.
    void run(Function& function);

private:
    bool inlineCalls(Function& function, size_t& room) const;

    std::unordered_map<uint32_t, Function> bodies_; // by index
};

}
