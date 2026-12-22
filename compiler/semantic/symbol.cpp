#include "compiler/semantic/symbol.h"

namespace gay {

Symbol* Scope::findValue(const std::string& name) const {
    for (const Scope* scope = this; scope; scope = scope->parent) {
        if (const auto found = scope->values.find(name); found != scope->values.end()) return found->second;
    }
    return nullptr;
}

TypeSymbol* Scope::findType(const std::string& name) const {
    for (const Scope* scope = this; scope; scope = scope->parent) {
        if (const auto found = scope->types.find(name); found != scope->types.end()) return found->second;
    }
    return nullptr;
}

}
