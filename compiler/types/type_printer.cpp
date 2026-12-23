#include "compiler/types/type.h"

#include "compiler/types/type_operators.h"
#include "support/numeric.h"
#include "support/utf8.h"

#include <algorithm>

namespace gay {

namespace {

bool isIdentifier(const std::string& text) {
    if (text.empty()) return false;
    for (size_t offset = 0; offset < text.size();) {
        const utf8::Decoded decoded = utf8::decode(text, offset);
        const bool isAllowed = offset == 0 ? utf8::isIdentifierStart(decoded.codepoint) : utf8::isIdentifierPart(decoded.codepoint);
        if (!isAllowed) return false;
        offset += decoded.length;
    }
    return true;
}

// Writes a type the way it would be written in the source. Very large types are shortened.
class TypePrinter {
public:
    explicit TypePrinter(TypeStore& store) : store_(store) {}

    std::string print(const Type* type) { return printIn(type, Strength::Arrow); }

private:
    // How tightly the parts of a type hold together. A part that is weaker than its place needs parentheses.
    enum class Strength { Arrow, Union, Intersection, Prefix, Postfix };

    static constexpr int MaxDepth = 5; // of tables and functions inside each other
    static constexpr int MaxNesting = 30;
    static constexpr size_t MaxFields = 24;
    static constexpr size_t MaxMembers = 16;

    std::string printIn(const Type* type, Strength place);
    static Strength strengthOf(const Type* type);
    std::string printBare(const Type* type);
    std::string printTemplate(const TemplateType& type);
    std::string printTable(const TableType& table);
    std::string printTuple(const TableType& table);
    std::string printFunction(const FunctionType& function);
    std::string printUnion(const UnionType& type);
    std::string printAlias(const AliasType& type);
    std::string printInstance(const InstanceType& type);
    std::string printMapped(const MappedType& type);
    std::string printConditional(const ConditionalType& type);
    static bool isWithoutNull(const ConditionalType& type);

    static std::string join(const std::vector<std::string>& parts, const char* separator) {
        std::string out;
        for (size_t i = 0; i < parts.size(); i++) out += (i ? separator : "") + parts[i];
        return out;
    }

    class Level {
    public:
        explicit Level(int& depth) : depth_(depth) { depth_++; }
        ~Level() { depth_--; }

    private:
        int& depth_;
    };

    TypeStore& store_;
    int depth_ = 0;
    int nesting_ = 0;
    std::vector<const TypeParameter*> inferred_; // written with 인퍼 in a pattern
};

TypePrinter::Strength TypePrinter::strengthOf(const Type* type) {
    switch (type->kind) {
        case TypeKind::Function: return Strength::Arrow;
        case TypeKind::Conditional: return isWithoutNull(*typeAs<ConditionalType>(type)) ? Strength::Postfix : Strength::Arrow;
        case TypeKind::Union: return Strength::Union;
        case TypeKind::Intersection: return Strength::Intersection;
        case TypeKind::KeyOf:
        case TypeKind::Readonly: return Strength::Prefix;
        case TypeKind::Instance: return typeAs<InstanceType>(type)->isReadonly ? Strength::Prefix : Strength::Postfix;
        default: return Strength::Postfix;
    }
}

std::string TypePrinter::printIn(const Type* type, Strength place) {
    // Shows the result of an operator that can be computed by now.
    const auto problem = store_.takeProblem();
    const Type* shown = type->kind == TypeKind::Alias ? type : store_.evaluate(type);
    store_.setProblem(problem);

    const Level nested(nesting_);
    const std::string text = nesting_ > MaxNesting ? "..." : printBare(shown);
    const bool isPlain = shown == store_.boolean() || strengthOf(shown) >= place;
    // `리드온리 T[]` is read as `리드온리 (T[])`.
    const bool startsWithPrefix = place == Strength::Postfix && text.starts_with("리드온리 ");
    return isPlain && !startsWithPrefix ? text : "(" + text + ")";
}

std::string TypePrinter::printBare(const Type* type) {
    switch (type->kind) {
        case TypeKind::Error: return "<error>";
        case TypeKind::Never: return "절대";
        case TypeKind::Unknown: return "모름";
        case TypeKind::Dynamic: return "아무거나";
        case TypeKind::Null: return "보추";
        case TypeKind::Number: return "게이숫자";
        case TypeKind::String: return "게이문자열";
        case TypeKind::Buffer: return "게이버퍼";
        case TypeKind::DynamicTable: return "{ [아무거나]: 아무거나 }";
        case TypeKind::BooleanLiteral: return typeAs<BooleanLiteralType>(type)->value ? "찐" : "구라";
        case TypeKind::NumberLiteral: return numeric::format(typeAs<NumberLiteralType>(type)->value);
        case TypeKind::StringLiteral: return "\"" + typeAs<StringLiteralType>(type)->value + "\"";
        case TypeKind::Template: return printTemplate(*typeAs<TemplateType>(type));
        case TypeKind::Table: return printTable(*typeAs<TableType>(type));
        case TypeKind::Function: return printFunction(*typeAs<FunctionType>(type));
        case TypeKind::Instance: return printInstance(*typeAs<InstanceType>(type));
        case TypeKind::Union: return printUnion(*typeAs<UnionType>(type));
        case TypeKind::Alias: return printAlias(*typeAs<AliasType>(type));
        case TypeKind::Parameter: {
            const TypeParameter* parameter = typeAs<ParameterType>(type)->parameter;
            return (std::ranges::contains(inferred_, parameter) ? "인퍼 " : "") + parameter->name;
        }
        case TypeKind::KeyOf: return "키오브 " + printIn(typeAs<KeyOfType>(type)->object, Strength::Prefix);
        case TypeKind::Readonly: return "리드온리 " + printIn(typeAs<ReadonlyType>(type)->type, Strength::Prefix);
        case TypeKind::Access: {
            const auto* access = typeAs<AccessType>(type);
            return printIn(access->object, Strength::Postfix) + "[" + print(access->key) + "]";
        }
        case TypeKind::Intersection: {
            std::vector<std::string> parts;
            for (const Type* member : typeAs<IntersectionType>(type)->members) {
                parts.push_back(printIn(member, Strength::Intersection));
            }
            return join(parts, " & ");
        }
        case TypeKind::Tuple: {
            std::vector<std::string> parts;
            for (const auto& [element, isSpread] : typeAs<TupleType>(type)->elements) {
                parts.push_back(isSpread ? "..." + printIn(element, Strength::Prefix) : print(element));
            }
            return "[" + join(parts, ", ") + "]";
        }
        case TypeKind::Mapped: return printMapped(*typeAs<MappedType>(type));
        case TypeKind::Conditional: return printConditional(*typeAs<ConditionalType>(type));
        case TypeKind::TextCase: {
            constexpr const char* Names[] = {"어퍼케이스", "로워케이스", "캐피탈라이즈", "언캐피탈라이즈"};
            const auto* textCase = typeAs<TextCaseType>(type);
            return std::string(Names[static_cast<int>(textCase->textCase)]) + "<" + print(textCase->text) + ">";
        }
        case TypeKind::Length: return "렝스<" + print(typeAs<LengthType>(type)->type) + ">";
    }
    return "?";
}

std::string TypePrinter::printTemplate(const TemplateType& type) {
    std::string out = "`" + type.texts.front();
    for (size_t i = 0; i < type.types.size(); i++) out += "${" + print(type.types[i]) + "}" + type.texts[i + 1];
    return out + "`";
}

std::string TypePrinter::printTable(const TableType& table) {
    const bool isReadonly = (table.indexer || !table.fields.empty()) && (!table.indexer || table.indexer->isReadonly) &&
                            std::ranges::all_of(table.fields, &Field::isReadonly);
    const std::string prefix = isReadonly ? "리드온리 " : "";
    const bool isList = table.fields.empty() && table.indexer && table.indexer->key->kind == TypeKind::Number;
    if (isList) return prefix + printIn(table.indexer->value, Strength::Postfix) + "[]";
    if (isListLike(table)) return prefix + printTuple(table);

    const Level level(depth_);
    if (depth_ > MaxDepth) return "{ ... }";
    std::vector<std::string> parts;
    for (const Field& field : table.fields) {
        if (parts.size() == MaxFields) {
            parts.push_back("... " + std::to_string(table.fields.size() - MaxFields) + " more");
            break;
        }
        const bool isMarked = field.isReadonly && !isReadonly;
        parts.push_back((isMarked ? "리드온리 " : "") + nameOfKey(field.key) + ": " + print(field.type));
    }
    if (table.indexer) {
        const bool isMarked = table.indexer->isReadonly && !isReadonly;
        parts.push_back((isMarked ? "리드온리 [" : "[") + print(table.indexer->key) + "]: " + print(table.indexer->value));
    }
    return parts.empty() ? "{}" : prefix + "{ " + join(parts, ", ") + " }";
}

std::string TypePrinter::printTuple(const TableType& table) {
    std::vector<std::string> parts;
    for (const Field& field : table.fields) parts.push_back(print(field.type));
    if (table.indexer) parts.push_back("..." + printIn(table.indexer->value, Strength::Postfix) + "[]");
    return "[" + join(parts, ", ") + "]";
}

std::string TypePrinter::printFunction(const FunctionType& function) {
    const Level level(depth_);
    if (depth_ > MaxDepth) return "(...) => ...";
    std::string out;
    if (!function.typeParameters.empty()) {
        std::vector<std::string> parts;
        for (const TypeParameter* parameter : function.typeParameters) {
            parts.push_back(parameter->name + (parameter->bound ? ": " + print(parameter->bound) : ""));
        }
        out += "<" + join(parts, ", ") + ">";
    }
    std::vector<std::string> parameters;
    for (const Type* parameter : function.parameters) parameters.push_back(print(parameter));
    if (function.rest) parameters.push_back("..." + printIn(function.rest, Strength::Prefix));
    if (!function.predicate) return out + "(" + join(parameters, ", ") + ") => " + print(function.result);

    const TypePredicate& predicate = *function.predicate;
    if (predicate.parameter < parameters.size()) {
        parameters[predicate.parameter] = predicate.name + ": " + parameters[predicate.parameter];
    }
    return out + "(" + join(parameters, ", ") + ") => " + predicate.name + " 인 " + printIn(predicate.type, Strength::Union);
}

std::string TypePrinter::printUnion(const UnionType& type) {
    std::vector<std::string> parts;
    const bool hasBothBooleans = std::ranges::count(type.members, TypeKind::BooleanLiteral, &Type::kind) == 2;
    bool printedBoolean = false;
    for (const Type* member : type.members) {
        if (parts.size() == MaxMembers) {
            parts.push_back("... " + std::to_string(type.members.size() - MaxMembers) + " more");
            break;
        }
        if (member->kind == TypeKind::BooleanLiteral && hasBothBooleans) {
            if (!printedBoolean) parts.emplace_back("게이부울");
            printedBoolean = true;
        } else {
            parts.push_back(printIn(member, Strength::Intersection));
        }
    }
    return join(parts, " | ");
}

std::string TypePrinter::printAlias(const AliasType& type) {
    const TypeAlias& alias = *type.alias;
    const size_t visibleCount = alias.parameters.size() - alias.hiddenParameterCount;
    std::vector<std::string> visible;
    std::vector<std::string> hidden; // what the outer T became is only shown if it differs
    for (size_t i = 0; i < type.arguments.size(); i++) {
        const auto* same = typeAs<ParameterType>(type.arguments[i]);
        if (i < visibleCount) {
            visible.push_back(print(type.arguments[i]));
        } else if (!same || same->parameter != alias.parameters[i]) {
            hidden.push_back(alias.parameters[i]->name + " = " + print(type.arguments[i]));
        }
    }
    return alias.name + (visible.empty() ? "" : "<" + join(visible, ", ") + ">") +
           (hidden.empty() ? "" : " (" + join(hidden, ", ") + ")");
}

std::string TypePrinter::printInstance(const InstanceType& type) {
    std::vector<std::string> arguments;
    for (const Type* argument : type.arguments) arguments.push_back(print(argument));
    return (type.isReadonly ? "리드온리 " : "") + type.info->name + (arguments.empty() ? "" : "<" + join(arguments, ", ") + ">");
}

std::string TypePrinter::printMapped(const MappedType& type) {
    const Level level(depth_);
    if (depth_ > MaxDepth) return "{ ... }";
    std::string out = type.readonly == Modifier::Add ? "{ 리드온리 [" : type.readonly == Modifier::Remove ? "{ -리드온리 [" : "{ [";
    out += type.key->name + " 인 " + print(type.keys);
    if (type.name) out += " => " + print(type.name);
    out += type.optional == Modifier::Add ? "]?: " : type.optional == Modifier::Remove ? "]-?: " : "]: ";
    return out + print(type.value) + " }";
}

// Whether this is what 논널러블 stands for
bool TypePrinter::isWithoutNull(const ConditionalType& type) {
    const auto* rest = typeAs<ParameterType>(type.whenFalse);
    return type.pattern->kind == TypeKind::Null && type.whenTrue->kind == TypeKind::Never && rest &&
           rest->parameter == type.member;
}

std::string TypePrinter::printConditional(const ConditionalType& type) {
    if (isWithoutNull(type)) return "논널러블<" + print(type.subject) + ">";
    const Level level(depth_);
    if (depth_ > MaxDepth) return "... 인 ... ? ... : ...";
    std::string out = printIn(type.subject, Strength::Union) + " 인 ";
    const size_t outer = inferred_.size();
    inferred_.insert(inferred_.end(), type.inferred.begin(), type.inferred.end());
    out += printIn(type.pattern, Strength::Union);
    inferred_.resize(outer);
    return out + " ? " + printIn(type.whenTrue, Strength::Union) + " : " + print(type.whenFalse);
}

}

std::string TypeStore::toString(const Type* type) {
    return TypePrinter(*this).print(type);
}

std::string nameOfKey(const Type* key) {
    if (const auto* index = typeAs<NumberLiteralType>(key)) return numeric::format(index->value);
    const auto* name = typeAs<StringLiteralType>(key);
    if (!name) return "?";
    return isIdentifier(name->value) ? name->value : "\"" + name->value + "\"";
}

}
