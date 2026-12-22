#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace gay {

// The byte range [begin, end) of a source file
struct Span {
    uint32_t begin = 0;
    uint32_t end = 0;

    Span to(Span last) const { return {begin, last.end}; }
};

// Both start at 1. The column counts characters, not bytes.
struct Location {
    uint32_t line;
    uint32_t column;
};

class SourceFile {
public:
    SourceFile(std::string name, std::string text);

    const std::string& name() const { return name_; }
    std::string_view text() const { return text_; }
    std::string_view slice(Span span) const;

    Location locate(uint32_t offset) const;
    uint32_t lineBegin(uint32_t line) const { return lineBegins_[line - 1]; }
    std::string_view lineText(uint32_t line) const;

private:
    std::string name_;
    std::string text_;
    std::vector<uint32_t> lineBegins_;
};

}
