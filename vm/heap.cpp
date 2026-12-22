#include "vm/heap.h"

#include <algorithm>

namespace gay {

Heap::~Heap() {
    while (objects_) {
        Object* next = objects_->next;
        destroy(objects_);
        objects_ = next;
    }
}

template <typename T>
T* Heap::adopt(T* object, size_t size) {
    object->next = objects_;
    objects_ = object;
    allocated_ += size;
    return object;
}

Value Heap::newString(std::string text) {
    auto* string = new String(std::move(text));
    return {ValueType::String, adopt(string, sizeOf(string))};
}

Value Heap::join(const String& left, std::string_view right) {
    String* string = left.append(right);
    return {ValueType::String, adopt(string, sizeOf(string))};
}

Table* Heap::newTable(size_t expectedFields) {
    auto* table = new Table(expectedFields);
    return adopt(table, table->byteSize());
}

Closure* Heap::newClosure(const LoadedFunction* function) {
    return adopt(new Closure(function), sizeof(Closure));
}

Instance* Heap::newInstance(const LoadedClass& type) {
    return adopt(Instance::create(type), type.instanceSize);
}

BuiltinFunction* Heap::newBuiltin(std::string name, BuiltinCode code) {
    return adopt(new BuiltinFunction(std::move(name), code), sizeof(BuiltinFunction));
}

Box* Heap::newBox(Value value) {
    return adopt(new Box(value), sizeof(Box));
}

PendingError* Heap::newPendingError(RuntimeError error) {
    auto* pending = new PendingError(std::move(error));
    return adopt(pending, sizeOf(pending));
}

void Heap::collect(const std::function<void(const MarkValue&)>& visitRoots) {
    visitRoots([this](Value value) { mark(value); });
    while (!pending_.empty()) {
        Object* object = pending_.back();
        pending_.pop_back();
        trace(object);
    }
    sweep();
    threshold_ = std::max(MinimumThreshold, allocated_ * 2);
}

void Heap::mark(Value value) {
    if (!value.isOnHeap() || value.object()->isMarked) return;
    value.object()->isMarked = true;
    pending_.push_back(value.object());
}

void Heap::trace(Object* object) {
    switch (object->kind) {
        case ObjectKind::Table: static_cast<Table*>(object)->visitValues([this](Value value) { mark(value); }); return;
        case ObjectKind::Closure:
            for (const Value value : static_cast<Closure*>(object)->captures) mark(value);
            return;
        case ObjectKind::Instance: {
            const auto* instance = static_cast<Instance*>(object);
            for (size_t i = 0; i < instance->fieldCount(); i++) mark(instance->fields()[i]);
            return;
        }
        case ObjectKind::Box: mark(static_cast<Box*>(object)->value); return;
        case ObjectKind::PendingError: mark(static_cast<PendingError*>(object)->error.thrown.value_or(Value())); return;
        case ObjectKind::String:
        case ObjectKind::Builtin: return;
    }
}

void Heap::sweep() {
    allocated_ = 0;
    Object** link = &objects_;
    while (Object* object = *link) {
        if (object->isMarked) {
            object->isMarked = false;
            allocated_ += sizeOf(object);
            link = &object->next;
        } else {
            *link = object->next;
            destroy(object);
        }
    }
}

size_t Heap::sizeOf(const Object* object) {
    switch (object->kind) {
        case ObjectKind::String: return static_cast<const String*>(object)->byteSize();
        case ObjectKind::Table: return static_cast<const Table*>(object)->byteSize();
        case ObjectKind::Closure:
            return sizeof(Closure) + static_cast<const Closure*>(object)->captures.capacity() * sizeof(Value);
        case ObjectKind::Builtin: return sizeof(BuiltinFunction);
        case ObjectKind::Instance: return static_cast<const Instance*>(object)->type->instanceSize;
        case ObjectKind::Box: return sizeof(Box);
        case ObjectKind::PendingError: {
            const RuntimeError& error = static_cast<const PendingError*>(object)->error;
            return sizeof(PendingError) + error.message.capacity() + error.trace.capacity() * sizeof(TraceEntry);
        }
    }
    return 0;
}

void Heap::destroy(Object* object) {
    switch (object->kind) {
        case ObjectKind::String: delete static_cast<String*>(object); return;
        case ObjectKind::Table: delete static_cast<Table*>(object); return;
        case ObjectKind::Closure: delete static_cast<Closure*>(object); return;
        case ObjectKind::Builtin: delete static_cast<BuiltinFunction*>(object); return;
        case ObjectKind::Instance: Instance::destroy(static_cast<Instance*>(object)); return;
        case ObjectKind::Box: delete static_cast<Box*>(object); return;
        case ObjectKind::PendingError: delete static_cast<PendingError*>(object); return;
    }
}

}
