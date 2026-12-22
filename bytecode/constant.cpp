#include "bytecode/constant.h"

#include "support/numeric.h"

namespace gay {

std::string describe(const Constant& constant) {
    if (const auto* boolean = std::get_if<bool>(&constant)) return *boolean ? "찐" : "구라";
    if (const auto* number = std::get_if<double>(&constant)) return numeric::format(*number);
    if (const auto* text = std::get_if<std::string>(&constant)) {
        std::string out = "\"";
        for (const char c : *text) {
            if (c == '\n') {
                out += "\\n";
            } else {
                out += c;
            }
        }
        return out + "\"";
    }
    if (const auto* function = std::get_if<FunctionReference>(&constant)) return "function #" + std::to_string(function->index);
    return "보추";
}

}
