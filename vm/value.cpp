#include "vm/value.h"

#include "vm/object.h"

namespace gay {

bool isEqualText(const String* left, const String* right) {
    return !(left->isInterned && right->isInterned) && left->text == right->text;
}

const char* typeName(Value value) {
    switch (value.type()) {
        case ValueType::Null: return "보추";
        case ValueType::Boolean: return "게이부울";
        case ValueType::Number: return "게이숫자";
        case ValueType::String: return "게이문자열";
        case ValueType::Table: return "게이블";
        case ValueType::Function: return "게이함수";
        case ValueType::Box: return "box";
        case ValueType::Instance: return "게익체";
    }
    return "?";
}

}
