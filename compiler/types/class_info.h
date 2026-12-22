#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace gay {

struct Type;
struct TypeParameter;
struct InstanceType;
struct ClassInfo;

struct ClassField {
    std::string name;
    const ClassInfo* owner = nullptr;
    bool isPrivate = false;  // 내부
    bool isReadonly = false; // 리드온리
    bool hasDefault = false;
    const Type* type = nullptr; // empty while it is not known
    uint32_t slot = 0;          // its place in an object
};

struct ClassMethod {
    std::string name;
    const ClassInfo* owner = nullptr;
    bool isPrivate = false;  // 내부
    bool isAbstract = false; // without a body
    bool hasSelf = false;    // otherwise it belongs to the 게익체 itself and not to an object
    bool isConstructor = false; // only findConstructor() finds it
    const Type* type = nullptr; // with the object as the first parameter. Empty while it is not known.
    // Where an object finds it. A child that replaces the method uses the same place. The others are always known.
    std::optional<uint32_t> slot;
    std::optional<uint32_t> functionIndex; // in the program, filled in by the Lowering
};

// What is known about a 게익체
struct ClassInfo {
    std::string name;
    std::vector<const TypeParameter*> parameters;
    const InstanceType* base = nullptr; // empty only for the root that every other one extends
    // Its own members, without those of the parents
    std::vector<ClassField> fields;
    std::vector<ClassMethod> methods;
    bool areMembersKnown = false; // whether the lists are complete
    bool hasUnknownParent = false; // after an error. Then nobody knows what else an object has.

    // The name as a value: a function that returns a new object. And the same as a constructor, with the object as the
    // first parameter. Both are empty while they are not known.
    const Type* creator = nullptr;
    const Type* construction = nullptr;
    uint32_t fieldCount = 0;  // with those of the parents
    uint32_t methodCount = 0; // the slots

    // Positions in the program, filled in by the Lowering
    uint32_t index = 0;
    std::optional<uint32_t> constructorIndex; // the function that fills in a new object, if there is anything to do

    const ClassInfo* parent() const;
    bool extends(const ClassInfo& other) const; // or is the same
    // These also look at the parents.
    const ClassField* findField(std::string_view name) const;
    const ClassMethod* findMethod(std::string_view name) const;
    const ClassMethod* findConstructor() const;
    const ClassMethod* findUnwritten() const; // a method that has no body yet, so there cannot be an object
    // The ones that everyone can use, with those of the parents, in the order of their slots
    std::vector<const ClassField*> publicFields() const;
};

}
