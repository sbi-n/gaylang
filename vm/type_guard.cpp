#include "vm/type_guard.h"

#include "vm/inspect.h"
#include "vm/instance.h"

#include <algorithm>

namespace gay {

namespace {

bool matchesLiteral(const Constant& literal, Value value) {
    if (const auto* text = std::get_if<std::string>(&literal)) return value.isString() && value.string()->text == *text;
    if (const auto* number = std::get_if<double>(&literal)) return value.isNumber() && value.number() == *number;
    if (const auto* boolean = std::get_if<bool>(&literal)) {
        return value.type() == ValueType::Boolean && value.boolean() == *boolean;
    }
    return false;
}

}

bool matches(const TypeGuard& guard, Value value) {
    switch (value.type()) {
        case ValueType::Null: return guard.allowsNull;
        case ValueType::Table: return guard.allowsTable;
        case ValueType::Function: return guard.allowsFunction;
        case ValueType::Buffer: return guard.allowsBuffer;
        case ValueType::Instance: {
            const LoadedClass& type = *value.instance()->type;
            return std::ranges::any_of(guard.classes, [&](uint32_t index) { return type.extends(index); });
        }
        case ValueType::Number:
            if (guard.allowsNumber) return true;
            break;
        case ValueType::String:
            if (guard.allowsString) return true;
            break;
        default: break;
    }
    return std::ranges::any_of(guard.literals, [&](const Constant& literal) { return matchesLiteral(literal, value); });
}

void failGuard(const TypeGuard& guard, Value value, const std::string& what) {
    throw RuntimeError(what + ": expected `" + guard.typeName + "`, got " + summarize(value) + " (`" + typeName(value) + "`)");
}

}
