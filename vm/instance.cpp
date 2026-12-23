#include "vm/instance.h"

#include "vm/inspect.h"
#include "vm/type_guard.h"

#include <memory>
#include <new>
#include <utility>

namespace gay {

LoadedClass::LoadedClass(const ClassDescriptor& descriptor, uint32_t index, const LoadedClass* parent, std::vector<Value> methods)
    : descriptor(descriptor), methods(std::move(methods)),
      instanceSize(sizeof(Instance) + descriptor.fields.size() * sizeof(Value)), line_{index} {
    if (parent) line_.insert(line_.end(), parent->line_.begin(), parent->line_.end());
    for (uint32_t i = 0; i < descriptor.fields.size(); i++) {
        members_[descriptor.fields[i].name] = {&descriptor.fields[i], nullptr, i};
    }
    for (uint32_t i = 0; i < descriptor.methods.size(); i++) {
        members_[descriptor.methods[i].name] = {nullptr, &descriptor.methods[i], i};
    }
}

const LoadedClass::Member* LoadedClass::find(std::string_view name) const {
    const auto found = members_.find(name);
    return found == members_.end() ? nullptr : &found->second;
}

Instance* Instance::create(Pool& pool, const LoadedClass& type) {
    auto* instance = ::new (pool.allocate(type.instanceSize)) Instance(type);
    std::uninitialized_fill_n(instance->fields(), instance->fieldCount(), Value());
    return instance;
}

void Instance::destroy(Pool& pool, Instance* instance) {
    const size_t size = instance->type->instanceSize;
    std::destroy_at(instance);
    pool.free(instance, size);
}

// ─── Members by name ─────────────────────────────────────

const LoadedClass::Member& Instance::memberFor(Value name) const {
    const LoadedClass::Member* member = name.isString() ? type->find(name.string()->text) : nullptr;
    if (member) return *member;
    const std::string text = name.isString() ? std::string(name.string()->text) : inspect(name);
    throw RuntimeError("`" + text + "` does not exist on a `" + type->descriptor.name + "`");
}

Value Instance::member(Value name) const {
    const LoadedClass::Member& member = memberFor(name);
    return member.field ? fields()[member.number] : type->methods[member.number];
}

void Instance::setMember(Value name, Value value) {
    fields()[memberFor(name).number] = value;
}

const LoadedClass::Member& Instance::publicMemberFor(Value name) const {
    const LoadedClass::Member& member = memberFor(name);
    const auto& [field, method, _] = member;
    if (!(field ? field->isPrivate : method->isPrivate)) return member;
    throw RuntimeError("`" + (field ? field->name : method->name) + "` is `내부`, so only the code inside of `" +
                       (field ? field->owner : method->owner) + "` can use it");
}

void Instance::failUnchecked(const char* action, const std::string& name) const {
    throw RuntimeError(std::string("An `아무거나` cannot ") + action + " `" + name + "`, because its type would be lost; check `x 인 " +
                       type->descriptor.name + "` first");
}

Value Instance::readPublic(Value name) const {
    const LoadedClass::Member& member = publicMemberFor(name);
    return member.field ? fields()[member.number] : type->methods[member.number];
}

Value Instance::readChecked(Value name) const {
    const LoadedClass::Member& member = publicMemberFor(name);
    if (member.method) {
        const std::string& method = member.method->name;
        throw RuntimeError("`" + method + "` is a method, so it can only be called: `:" + method + "(...)`");
    }
    const Value value = fields()[member.number];
    const bool hasContent = value.isTable() || value.type() == ValueType::Function; // the others show their type
    if (hasContent && !member.field->isDynamicSafe) failUnchecked("read", member.field->name);
    return value;
}

void Instance::writeChecked(Value name, Value value) {
    const LoadedClass::Member& member = publicMemberFor(name);
    if (member.method) throw RuntimeError("`" + member.method->name + "` is a method, so it cannot be changed");
    const FieldDescriptor& field = *member.field;
    if (field.isReadonly) {
        throw RuntimeError("`" + field.name + "` is `리드온리`, so only the constructor of `" + field.owner + "` can set it");
    }
    if (!field.guard) failUnchecked("change", field.name);
    const bool acceptsAll = field.guard->typeName.empty();
    if (!acceptsAll && !matches(*field.guard, value)) failGuard(*field.guard, value, "Wrong value for `" + field.name + "`");
    fields()[member.number] = value;
}

Value Instance::findMethodChecked(Value name) const {
    const LoadedClass::Member& member = publicMemberFor(name);
    if (member.field) throw RuntimeError("`" + member.field->name + "` is a field and not a method");
    if (!member.method->isDynamicSafe) failUnchecked("call", member.method->name);
    return type->methods[member.number];
}

}
