#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace gay::utf8 {

struct Decoded {
    char32_t codepoint;
    uint32_t length;
};

// For an invalid byte, returns U+FFFD with length 1.
Decoded decode(std::string_view text, size_t offset);
void append(std::string& out, char32_t codepoint);

size_t countCharacters(std::string_view text);

// The number of terminal cells. Hangul takes two.
size_t displayWidth(std::string_view text);

bool isSpace(char32_t codepoint);
bool isIdentifierStart(char32_t codepoint);
bool isIdentifierPart(char32_t codepoint);

}
