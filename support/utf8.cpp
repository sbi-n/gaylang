#include "support/utf8.h"

namespace gay::utf8 {

namespace {

constexpr char32_t Invalid = 0xFFFD;

bool isBetween(char32_t value, char32_t low, char32_t high) {
    return value >= low && value <= high;
}

bool isWide(char32_t c) {
    return isBetween(c, 0x1100, 0x115F) || isBetween(c, 0x2E80, 0xA4CF) || isBetween(c, 0xAC00, 0xD7A3) ||
           isBetween(c, 0xF900, 0xFAFF) || isBetween(c, 0xFE30, 0xFE6F) || isBetween(c, 0xFF00, 0xFF60) ||
           isBetween(c, 0xFFE0, 0xFFE6) || isBetween(c, 0x1F300, 0x1FAFF) || isBetween(c, 0x20000, 0x3FFFD);
}

}

Decoded decode(std::string_view text, size_t offset) {
    const auto byteAt = [&](size_t index) { return static_cast<unsigned char>(text[index]); };
    const unsigned char first = byteAt(offset);
    if (first < 0x80) return {first, 1};

    uint32_t length;
    char32_t codepoint;
    char32_t smallest;
    if ((first & 0xE0) == 0xC0) {
        length = 2, codepoint = first & 0x1F, smallest = 0x80;
    } else if ((first & 0xF0) == 0xE0) {
        length = 3, codepoint = first & 0x0F, smallest = 0x800;
    } else if ((first & 0xF8) == 0xF0) {
        length = 4, codepoint = first & 0x07, smallest = 0x10000;
    } else {
        return {Invalid, 1};
    }

    if (offset + length > text.size()) return {Invalid, 1};
    for (uint32_t i = 1; i < length; i++) {
        const unsigned char next = byteAt(offset + i);
        if ((next & 0xC0) != 0x80) return {Invalid, 1};
        codepoint = (codepoint << 6) | (next & 0x3F);
    }
    if (codepoint < smallest || codepoint > 0x10FFFF || isBetween(codepoint, 0xD800, 0xDFFF)) return {Invalid, 1};
    return {codepoint, length};
}

void append(std::string& out, char32_t c) {
    if (c < 0x80) {
        out += static_cast<char>(c);
    } else if (c < 0x800) {
        out += static_cast<char>(0xC0 | (c >> 6));
        out += static_cast<char>(0x80 | (c & 0x3F));
    } else if (c < 0x10000) {
        out += static_cast<char>(0xE0 | (c >> 12));
        out += static_cast<char>(0x80 | ((c >> 6) & 0x3F));
        out += static_cast<char>(0x80 | (c & 0x3F));
    } else {
        out += static_cast<char>(0xF0 | (c >> 18));
        out += static_cast<char>(0x80 | ((c >> 12) & 0x3F));
        out += static_cast<char>(0x80 | ((c >> 6) & 0x3F));
        out += static_cast<char>(0x80 | (c & 0x3F));
    }
}

size_t countCharacters(std::string_view text) {
    size_t count = 0;
    for (size_t offset = 0; offset < text.size(); offset += decode(text, offset).length) count++;
    return count;
}

size_t displayWidth(std::string_view text) {
    size_t width = 0;
    for (size_t offset = 0; offset < text.size();) {
        const Decoded decoded = decode(text, offset);
        width += isWide(decoded.codepoint) ? 2 : 1;
        offset += decoded.length;
    }
    return width;
}

bool isSpace(char32_t c) {
    return isBetween(c, '\t', '\r') || c == ' ' || c == 0x85 || c == 0xA0 || c == 0x1680 || isBetween(c, 0x2000, 0x200A) ||
           c == 0x2028 || c == 0x2029 || c == 0x202F || c == 0x205F || c == 0x3000 || c == 0xFEFF;
}

bool isIdentifierStart(char32_t c) {
    if (c < 0x80) return isBetween(c, 'a', 'z') || isBetween(c, 'A', 'Z') || c == '_';
    const bool isSpaceOrPunctuation = isBetween(c, 0x80, 0xBF) || isBetween(c, 0x2000, 0x206F) ||
                                      isBetween(c, 0x3000, 0x303F) || isBetween(c, 0xFF00, 0xFF0F);
    return !isSpaceOrPunctuation && c != 0xFEFF && c != Invalid;
}

bool isIdentifierPart(char32_t c) {
    return isIdentifierStart(c) || isBetween(c, '0', '9');
}

}
