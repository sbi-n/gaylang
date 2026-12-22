#include "compiler/types/utility_types.h"

#include <functional>

namespace gay {

const std::string_view UtilityTypesSource = R"(
내보내기 유형 페이셜<T> = { [K in 키오브 T]?: T[K] }
내보내기 유형 리콰이어드<T> = { [K in 키오브 T]-?: T[K] }
내보내기 유형 픽<T, K: 키오브 T> = { [P in K]: T[P] }
내보내기 유형 오밋<T, K> = 픽<T, 익스클루드<키오브 T, K>>
내보내기 유형 익스클루드<T, U> = T in U ? 절대 : T
내보내기 유형 익스트랙트<T, U> = T in U ? T : 절대
내보내기 유형 엘리먼트<T> = T in 리드온리 { [모름]: 인퍼 U } ? U : 절대
내보내기 유형 리턴타입<F: (...절대) => 모름> = F in (...절대) => 인퍼 R ? R : 절대
내보내기 유형 파라미터스<F: (...절대) => 모름> = F in (...인퍼 P) => 모름 ? P : 절대
)";

void declareIntrinsicTypes(TypeStore& store, SymbolArena& symbols, Scope& scope) {
    const auto declare = [&](const char* name, const char* parameterName, const Type* bound,
                             const std::function<const Type*(const Type*)>& body) {
        TypeParameter* parameter = store.newParameter(parameterName);
        parameter->bound = bound;
        TypeSymbol* symbol = symbols.newTypeSymbol();
        symbol->name = name;
        symbol->kind = TypeSymbolKind::Alias;
        symbol->alias = std::make_shared<TypeAlias>();
        symbol->alias->name = name;
        symbol->alias->parameters = {parameter};
        symbol->alias->body = body(store.parameter(parameter));
        scope.types.emplace(name, symbol);
    };
    const auto declareTextCase = [&](const char* name, TextCase textCase) {
        declare(name, "S", store.string(), [&](const Type* text) { return store.textCase(textCase, text); });
    };
    declareTextCase("어퍼케이스", TextCase::Upper);
    declareTextCase("로워케이스", TextCase::Lower);
    declareTextCase("캐피탈라이즈", TextCase::UpperFirst);
    declareTextCase("언캐피탈라이즈", TextCase::LowerFirst);
    declare("렝스", "T", nullptr, [&](const Type* type) { return store.length(type); });
    declare("논널러블", "T", nullptr, [&](const Type* type) { return store.nonNull(type); });
}

}
