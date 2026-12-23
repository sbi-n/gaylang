#include "compiler/ir/type_guards.h"

namespace gay::ir {

TypeGuard guardFor(TypeStore& store, const Type* type) {
    TypeGuard rule;
    for (const Type* member : store.membersOf(type)) {
        switch (member->kind) {
            case TypeKind::Null: rule.allowsNull = true; break;
            case TypeKind::Number: rule.allowsNumber = true; break;
            case TypeKind::String: rule.allowsString = true; break;
            case TypeKind::Buffer: rule.allowsBuffer = true; break;
            case TypeKind::BooleanLiteral: rule.literals.emplace_back(typeAs<BooleanLiteralType>(member)->value); break;
            case TypeKind::NumberLiteral: rule.literals.emplace_back(typeAs<NumberLiteralType>(member)->value); break;
            case TypeKind::StringLiteral: rule.literals.emplace_back(typeAs<StringLiteralType>(member)->value); break;
            case TypeKind::Table:
            case TypeKind::DynamicTable: rule.allowsTable = true; break;
            case TypeKind::Function: rule.allowsFunction = true; break;
            case TypeKind::Instance: rule.classes.push_back(typeAs<InstanceType>(member)->info->index); break;
            default: return {};
        }
    }
    rule.typeName = store.toString(type);
    return rule;
}

}
