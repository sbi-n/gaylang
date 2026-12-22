#pragma once

#include "source/source_file.h"

#include <cstdint>

namespace gay {

constexpr uint32_t NotInlined = UINT32_MAX;

// The place in the source that an instruction comes from
struct Origin {
    Span span;
    uint32_t inlinedCall = NotInlined; // an index into the inlinedCalls of the function that has the instruction
};

// A call that was replaced by the code of the function it called. Errors show it as if it were still there.
struct InlinedCall {
    uint32_t function; // its index in the program
    Origin origin;     // of the call
};

}
