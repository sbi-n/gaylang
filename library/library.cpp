#include "library/library.h"

#include <array>

namespace gay {

extern const std::span<const BuiltinDefinition> GlobalFunctions;
extern const std::span<const BuiltinDefinition> MathLibrary;
extern const std::span<const BuiltinDefinition> BitLibrary;
extern const std::span<const BuiltinDefinition> BufferLibrary;
extern const std::span<const BuiltinDefinition> TableLibrary;
extern const std::span<const BuiltinDefinition> StringLibrary;

// A parameter `F | 견줌<T>` can only be left out if the T are numbers or strings, which have an order of their own.
extern const char* const SignatureHelpers = R"(
유형 견줌<T> = [T] 인 [게이숫자] | [게이문자열] ? 보추 : 절대
)";

std::span<const Library> libraries() {
    static const std::array<Library, 6> all = {{
        {nullptr, GlobalFunctions},
        {"수학", MathLibrary},
        {"삼십이비트", BitLibrary},
        {"버퍼", BufferLibrary},
        {"게이블", TableLibrary},
        {"게이문자열", StringLibrary},
    }};
    return all;
}

}
