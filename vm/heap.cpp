#include "vm/heap.h"

namespace gay {

Heap::~Heap() {
    while (objects_) {
        Object* next = objects_->next;
        destroy(objects_);
        objects_ = next;
    }
}

Value Heap::newString(std::string_view first, std::string_view second) {
    return {ValueType::String, adopt(String::create(pool_, first, second))};
}

Value Heap::join(const String& left, std::string_view right) {
    return {ValueType::String, adopt(left.append(pool_, right))};
}

void Heap::trace(Object* object) {
    const auto visit = [this](Value value) { mark(value); };
    switch (object->kind) {
        case ObjectKind::Table: static_cast<Table*>(object)->visitValues(visit); return;
        case ObjectKind::Closure: {
            auto* closure = static_cast<Closure*>(object);
            std::for_each_n(closure->captures(), closure->captureCount, visit);
            return;
        }
        case ObjectKind::Instance: {
            auto* instance = static_cast<Instance*>(object);
            std::for_each_n(instance->fields(), instance->fieldCount(), visit);
            return;
        }
        case ObjectKind::Box: mark(static_cast<Box*>(object)->value); return;
        case ObjectKind::PendingError: mark(static_cast<PendingError*>(object)->error.thrown.value_or(Value())); return;
        case ObjectKind::String:
        case ObjectKind::Buffer:
        case ObjectKind::Builtin: return;
    }
}

void Heap::sweep() {
    Object** link = &objects_;
    while (Object* object = *link) {
        if (object->isMarked) {
            object->isMarked = false;
            link = &object->next;
        } else {
            *link = object->next;
            destroy(object);
        }
    }
}

void Heap::destroy(Object* object) {
    switch (object->kind) {
        case ObjectKind::String: String::destroy(pool_, static_cast<String*>(object)); return;
        case ObjectKind::Table: Table::destroy(pool_, static_cast<Table*>(object)); return;
        case ObjectKind::Closure: Closure::destroy(pool_, static_cast<Closure*>(object)); return;
        case ObjectKind::Builtin: destroyAs<BuiltinFunction>(object); return;
        case ObjectKind::Instance: Instance::destroy(pool_, static_cast<Instance*>(object)); return;
        case ObjectKind::Buffer: Buffer::destroy(pool_, static_cast<Buffer*>(object)); return;
        case ObjectKind::Box: destroyAs<Box>(object); return;
        case ObjectKind::PendingError: destroyAs<PendingError>(object); return;
    }
}

}
