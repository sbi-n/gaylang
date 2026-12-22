#pragma once

#include "compiler/types/type.h"

namespace gay {

// Computes type operators like 키오브 T and T[K]. The operands are expanded already. If one of them depends on an unknown
// T, the result contains the operator itself, as a type that waits for T.
class TypeOperators {
public:
    explicit TypeOperators(TypeStore& store) : store_(store) {}

    // One step towards the result. Returns the type itself if it has to wait.
    const Type* evaluate(const Type* type);

    const Type* keyOf(const Type* object);
    const Type* access(const Type* object, const Type* key, bool isHeld);
    const Type* readonly(const Type* type);
    const Type* tuple(const std::vector<TupleElement>& elements);
    const Type* textCase(TextCase textCase, const Type* text);
    const Type* length(const Type* type);

    // Something that a waiting type always fits. Empty if nothing is known.
    const Type* boundOf(const Type* type);

private:
    // What a table or an object offers to 키오브 and T[K]. Empty for anything else.
    const TableType* outlineOf(const Type* expanded);
    // Whether it is an object whose 게익체 is not read completely yet. The result must not be kept then.
    bool isUnfinished(const Type* object);
    const Type* keysOf(const Type* member);
    const Type* accessMember(const Type* object, const Type* key, bool isHeld);
    const Type* accessTable(const TableType& table, const Type* key, bool isHeld);
    const Type* accessMapped(const MappedType& mapped, const Type* key);
    const Type* intersection(const std::vector<const Type*>& members);
    const Type* intersectMembers(const Type* left, const Type* right);
    const Type* intersectOpaque(const Type* left, const Type* right);
    const Type* mergeTables(const TableType& left, const TableType& right);
    const Type* mapped(const MappedType& type);
    const Type* mapKeys(const MappedType& type, const Type* source);
    const Type* conditional(const ConditionalType& type);
    const Type* decide(const ConditionalType& type, const Type* subject);
    bool canMatchLater(const ConditionalType& type, const Type* subject, const Type* pattern);

    const Type* boundOfAccess(const AccessType& type);
    const Type* boundOfTuple(const TupleType& type);
    const Type* boundOfMapped(const MappedType& type);
    const Type* boundOfConditional(const ConditionalType& type);

    TypeStore& store_;
};

// Whether it has the form of a list or tuple: only the fields 0, 1, 2, ... and perhaps a number indexer
bool isListLike(const TableType& table);

}
