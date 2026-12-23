#pragma once

#include <filesystem>
#include <string>
#include <string_view>

namespace gay {

// Windows would read a plain string in the code page of the system. All text of the compiler is UTF-8.
inline std::filesystem::path pathFrom(std::string_view text) {
    return std::u8string(text.begin(), text.end());
}

// With `/` on every system, as in the paths of `가져오기`
inline std::string textOf(const std::filesystem::path& path) {
    const std::u8string text = path.generic_u8string();
    return {text.begin(), text.end()};
}

}
