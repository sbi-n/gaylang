#pragma once

#include "source/diagnostic.h"
#include "vm/vm.h"

namespace gay::cli {

void printDiagnostics(const Diagnostics& diagnostics);
void printUncaughtError(const UncaughtError& error);

}
