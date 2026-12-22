#include "cli/report.h"

#include <algorithm>
#include <iostream>
#include <vector>

namespace gay::cli {

void printDiagnostics(const Diagnostics& diagnostics) {
    // Function bodies are checked late, so problems are shown in source order and not in the order they were found.
    std::vector<Diagnostic> sorted = diagnostics.all();
    std::ranges::stable_sort(sorted, [](const Diagnostic& left, const Diagnostic& right) {
        return left.source == right.source && left.span.begin < right.span.begin;
    });
    for (const Diagnostic& diagnostic : sorted) std::cerr << render(diagnostic) << '\n';
}

void printUncaughtError(const UncaughtError& error) {
    constexpr size_t MaxEntries = 10;
    std::cerr << "error: " << error.message << '\n';
    if (error.trace.empty()) return;

    std::cerr << renderSnippet(*error.trace.front().source, error.trace.front().span);
    for (size_t i = 1; i < error.trace.size() && i < MaxEntries; i++) {
        const TraceEntry& entry = error.trace[i];
        const uint32_t line = entry.source->locate(entry.span.begin).line;
        std::cerr << "  called from " << entry.source->name() << ":" << line << " (" << entry.functionName << ")\n";
    }
    if (error.trace.size() > MaxEntries) std::cerr << "  ... " << error.trace.size() - MaxEntries << " more\n";
}

}
