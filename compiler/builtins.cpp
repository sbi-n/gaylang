#include "compiler/builtins.h"

#include "compiler/types/utility_types.h"
#include "library/library.h"

#include <algorithm>

namespace gay {

namespace {

// The type that holds the signatures of a library
std::string typeNameOf(size_t library) {
    return "라이브러리" + std::to_string(library);
}

// Whether a function with this type neither changes a table nor calls a function. Its parameters show that.
bool isHarmless(TypeStore& store, const Type* type) {
    const auto* function = typeAs<FunctionType>(store.expand(type));
    if (!function) return true;
    std::vector<const Type*> parameters = function->parameters;
    if (const auto* rest = function->rest ? typeAs<TableType>(function->rest) : nullptr) {
        parameters.push_back(rest->indexer->value);
    }
    return std::ranges::none_of(parameters, [&](const Type* parameter) {
        return std::ranges::any_of(store.shapesOf(parameter), [](const Type* shape) {
            const auto* table = typeAs<TableType>(shape);
            return shape->kind == TypeKind::Function || (table && table->indexer && !table->indexer->isReadonly);
        });
    });
}

Builtin kindOf(const Library& library, const BuiltinDefinition& member) {
    if (member.ofNumber) return Builtin::OfNumber;
    const std::string name = std::string(library.name ? library.name : "") + "." + member.name;
    if (name == ".len") return Builtin::Len;
    if (name == ".type") return Builtin::Type;
    if (name == ".error") return Builtin::Error;
    if (name == "수학.최소") return Builtin::Minimum;
    if (name == "수학.최대") return Builtin::Maximum;
    return Builtin::Ordinary;
}

void declareType(SymbolArena& symbols, const std::string& name, const Type* type, Scope& scope) {
    TypeSymbol* symbol = symbols.newTypeSymbol();
    symbol->name = name;
    symbol->type = type;
    scope.types.emplace(name, symbol);
}

Symbol* declareValue(SymbolArena& symbols, std::string name, const Type* type, Scope& scope) {
    Symbol* symbol = symbols.newSymbol();
    symbol->name = std::move(name);
    symbol->kind = SymbolKind::Builtin;
    symbol->isConst = true;
    symbol->isTopLevel = true;
    symbol->globalSlot = symbols.newGlobalSlot();
    symbol->type = type;
    scope.values.insert_or_assign(symbol->name, symbol);
    return symbol;
}

}

void declareBuiltinTypes(TypeStore& store, SymbolArena& symbols, Scope& scope) {
    for (const auto& [name, type] : store.namedTypes()) declareType(symbols, name, type, scope);
    declareIntrinsicTypes(store, symbols, scope);
}

const Scope& declareSignatureTypes(TypeStore& store, SymbolArena& symbols, const Scope& outer) {
    Scope* scope = symbols.newScope(&outer);
    declareType(symbols, "객체", store.anyObject(), *scope);
    return *scope;
}

std::string builtinTypesSource() {
    std::string source = std::string(UtilityTypesSource) + SignatureHelpers;
    for (size_t i = 0; i < libraries().size(); i++) {
        source += "유형 " + typeNameOf(i) + " = 리드온리 {\n";
        for (const BuiltinDefinition& member : libraries()[i].members) {
            source += std::string(member.name) + ": " + member.type + ",\n";
        }
        source += "}\n";
    }
    return source;
}

void declareBuiltinValues(TypeStore& store, SymbolArena& symbols, const Scope& types, Scope& scope) {
    for (size_t i = 0; i < libraries().size(); i++) {
        const Library& library = libraries()[i];
        TypeAlias& alias = *types.findType(typeNameOf(i))->alias;
        const TableType& table = *typeAs<TableType>(store.expand(alias.body));
        Scope* members = library.name ? symbols.newScope(nullptr) : &scope;
        for (const BuiltinDefinition& member : library.members) {
            const Type* type = table.findField(store.stringLiteral(member.name))->type;
            Symbol* symbol = declareValue(symbols, member.name, type, *members);
            symbol->isHarmless = isHarmless(store, type);
            symbol->builtin = kindOf(library, member);
            if (!member.function) symbol->constant = member.constant;
        }
        if (!library.name) continue;
        alias.name = library.name; // for messages
        declareValue(symbols, library.name, store.alias(&alias, {}), scope)->members = members;
    }
}

const Symbol& declareForeignValue(TypeStore& store, SymbolArena& symbols, const std::string& library, const std::string& name,
                                  const Type* type, Scope& scope) {
    const auto declareIn = [&](Scope& target) -> const Symbol& {
        Symbol* symbol = declareValue(symbols, name, type, target);
        symbol->builtin = Builtin::Foreign;
        return *symbol;
    };
    if (library.empty()) return declareIn(scope);

    const auto known = scope.values.find(library);
    const bool isNew = known == scope.values.end() || !known->second->members;
    Symbol* owner = isNew ? declareValue(symbols, library, nullptr, scope) : known->second;
    if (isNew) owner->members = symbols.newScope(nullptr);
    const Symbol& member = declareIn(*owner->members);

    // Types never change, so the library gets another one.
    std::vector<Field> fields;
    for (const auto& [_, symbol] : owner->members->values) {
        fields.push_back({store.stringLiteral(symbol->name), symbol->type, true});
    }
    TypeAlias* alias = store.newAlias(library); // for messages
    alias->body = store.table(std::move(fields), std::nullopt);
    owner->type = store.alias(alias, {});
    return member;
}

}
