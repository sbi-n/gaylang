#include "source/diagnostic.h"

#include "support/utf8.h"

#include <algorithm>

namespace gay {

void Diagnostics::add(Diagnostic diagnostic) {
    // An expression can be checked twice. The same problem is only reported once.
    const bool isDuplicate = std::ranges::any_of(items_, [&](const Diagnostic& other) {
        return other.source == diagnostic.source && other.span.begin == diagnostic.span.begin &&
               other.span.end == diagnostic.span.end && other.message == diagnostic.message;
    });
    if (!isDuplicate) items_.push_back(std::move(diagnostic));
}

size_t Diagnostics::errorCount() const {
    return static_cast<size_t>(std::ranges::count(items_, Severity::Error, &Diagnostic::severity));
}

void Reporter::error(Span span, std::string message, std::string hint) const {
    diagnostics_->add({Severity::Error, source_, span, std::move(message), std::move(hint)});
}

void Reporter::warning(Span span, std::string message, std::string hint) const {
    diagnostics_->add({Severity::Warning, source_, span, std::move(message), std::move(hint)});
}

std::string renderSnippet(const SourceFile& source, Span span) {
    const Location location = source.locate(span.begin);
    const std::string_view line = source.lineText(location.line);
    const uint32_t lineBegin = source.lineBegin(location.line);
    const auto lineEnd = static_cast<uint32_t>(lineBegin + line.size());

    const uint32_t underlineBegin = std::min(span.begin, lineEnd);
    const uint32_t underlineEnd = std::clamp(span.end, underlineBegin, lineEnd);
    const size_t indent = utf8::displayWidth(source.slice({lineBegin, underlineBegin}));
    const size_t width = std::max<size_t>(1, utf8::displayWidth(source.slice({underlineBegin, underlineEnd})));

    const std::string number = std::to_string(location.line);
    const std::string margin(number.size(), ' ');
    std::string visibleLine(line);
    std::ranges::replace(visibleLine, '\t', ' ');

    std::string out;
    out += margin + "--> " + source.name() + ":" + number + ":" + std::to_string(location.column) + "\n";
    out += margin + " |\n";
    out += number + " | " + visibleLine + "\n";
    out += margin + " | " + std::string(indent, ' ') + std::string(width, '^') + "\n";
    return out;
}

std::string render(const Diagnostic& diagnostic) {
    std::string out = diagnostic.severity == Severity::Error ? "error: " : "warning: ";
    out += diagnostic.message + "\n";
    if (diagnostic.source) out += renderSnippet(*diagnostic.source, diagnostic.span);
    if (!diagnostic.hint.empty()) out += "help: " + diagnostic.hint + "\n";
    return out;
}

std::string render(const Diagnostics& diagnostics) {
    // Function bodies are checked late, so problems are not found in the order of the source.
    std::vector<Diagnostic> sorted = diagnostics.all();
    std::ranges::stable_sort(sorted, [](const Diagnostic& left, const Diagnostic& right) {
        return left.source == right.source && left.span.begin < right.span.begin;
    });
    std::string out;
    for (const Diagnostic& diagnostic : sorted) out += (out.empty() ? "" : "\n") + render(diagnostic);
    return out;
}

}
