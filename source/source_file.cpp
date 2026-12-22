#include "source/source_file.h"

#include "support/utf8.h"

#include <algorithm>

namespace gay {

SourceFile::SourceFile(std::string name, std::string text) : name_(std::move(name)), text_(std::move(text)) {
    lineBegins_.push_back(0);
    for (uint32_t i = 0; i < text_.size(); i++) {
        if (text_[i] == '\n') lineBegins_.push_back(i + 1);
    }
}

std::string_view SourceFile::slice(Span span) const {
    return text().substr(span.begin, span.end - span.begin);
}

Location SourceFile::locate(uint32_t offset) const {
    const auto next = std::upper_bound(lineBegins_.begin(), lineBegins_.end(), offset);
    const auto line = static_cast<uint32_t>(next - lineBegins_.begin());
    const std::string_view before = slice({lineBegin(line), offset});
    return {line, static_cast<uint32_t>(utf8::countCharacters(before)) + 1};
}

std::string_view SourceFile::lineText(uint32_t line) const {
    std::string_view rest = text().substr(lineBegin(line));
    rest = rest.substr(0, rest.find('\n'));
    if (!rest.empty() && rest.back() == '\r') rest.remove_suffix(1);
    return rest;
}

}
