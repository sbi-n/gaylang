#pragma once

#include "bytecode/class_descriptor.h"
#include "vm/object.h"

#include <algorithm>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace gay {

// A 게익체 that is ready to use
class LoadedClass {
public:
    // What a name stands for. One of the two is empty.
    struct Member {
        const FieldDescriptor* field = nullptr;
        const MethodDescriptor* method = nullptr;
        uint32_t number = 0;
    };

    const ClassDescriptor& descriptor;
    const std::vector<Value> methods; // by their number
    const size_t instanceSize;        // in bytes

    LoadedClass(const ClassDescriptor& descriptor, uint32_t index, const LoadedClass* parent, std::vector<Value> methods);

    // Whether it is the 게익체 with this index in the program, or extends it
    bool extends(uint32_t index) const { return std::ranges::contains(line_, index); }
    const Member* find(std::string_view name) const;

private:
    std::vector<uint32_t> line_; // its own index, then that of its parent, and so on
    std::unordered_map<std::string_view, Member> members_;
};

// An object of a 게익체. The values of its fields directly follow it in memory.
struct Instance : Object {
    static constexpr ObjectKind Kind = ObjectKind::Instance;
    const LoadedClass* const type;

    static Instance* create(Pool& pool, const LoadedClass& type);
    static void destroy(Pool& pool, Instance* instance);

    Value* fields() { return reinterpret_cast<Value*>(this + 1); }
    const Value* fields() const { return reinterpret_cast<const Value*>(this + 1); }
    size_t fieldCount() const { return type->descriptor.fields.size(); }

    // For names that the compiler has checked. The first one also finds methods.
    Value member(Value name) const;
    void setMember(Value name, Value value);

    // What everyone can use, for a program around the VM. It also gets methods as they are.
    Value readPublic(Value name) const;

    // For an `아무거나`. These throw what the compiler would report if it knew the type.
    Value readChecked(Value name) const;
    void writeChecked(Value name, Value value);
    Value findMethodChecked(Value name) const;

private:
    explicit Instance(const LoadedClass& type) : Object(Kind), type(&type) {}

    const LoadedClass::Member& memberFor(Value name) const;
    const LoadedClass::Member& publicMemberFor(Value name) const;
    [[noreturn]] void failUnchecked(const char* action, const std::string& name) const;
};
static_assert(sizeof(Instance) % alignof(Value) == 0);

}
