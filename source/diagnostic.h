#pragma once

#include "source/source_file.h"

#include <string>
#include <vector>

namespace gay {

enum class Severity { Error, Warning };

struct Diagnostic {
    Severity severity;
    const SourceFile* source; // empty if the problem is not in a file
    Span span;
    std::string message;
    std::string hint;
};

class Diagnostics {
public:
    void add(Diagnostic diagnostic);
    size_t errorCount() const;
    bool hasErrors() const { return errorCount() > 0; }
    const std::vector<Diagnostic>& all() const { return items_; }

    // For undoing an attempt, such as a speculative type check.
    size_t mark() const { return items_.size(); }
    std::vector<Diagnostic> since(size_t mark) const { return {items_.begin() + static_cast<ptrdiff_t>(mark), items_.end()}; }
    void rollback(size_t mark) { items_.erase(items_.begin() + static_cast<ptrdiff_t>(mark), items_.end()); }

private:
    std::vector<Diagnostic> items_;
};

// Reports problems in one source file.
class Reporter {
public:
    Reporter(Diagnostics& diagnostics, const SourceFile& source) : diagnostics_(&diagnostics), source_(&source) {}

    void error(Span span, std::string message, std::string hint = {}) const;
    void warning(Span span, std::string message, std::string hint = {}) const;

    Diagnostics& diagnostics() const { return *diagnostics_; }
    const SourceFile& source() const { return *source_; }

private:
    Diagnostics* diagnostics_;
    const SourceFile* source_;
};

std::string render(const Diagnostic& diagnostic);
// All of them in the order of the source, with an empty line in between
std::string render(const Diagnostics& diagnostics);

// "--> file:line:column" and the source line with the problem underlined
std::string renderSnippet(const SourceFile& source, Span span);

}
