#pragma once

#include "vm/instance.h"
#include "vm/object.h"
#include "vm/table.h"

#include <algorithm>
#include <memory>
#include <new>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace gay {

// Creates objects and frees unused ones (mark and sweep).
// Never frees anything while creating an object. The VM calls collect when it is safe.
class Heap {
public:
    Heap() = default;
    ~Heap();
    Heap(const Heap&) = delete;
    Heap& operator=(const Heap&) = delete;

    Value newString(std::string_view text) { return newString(text, {}); }
    // The first text followed by the second one
    Value newString(std::string_view first, std::string_view second);
    // The same for a string that may be long, and may get even longer
    Value join(const String& left, std::string_view right);
    // With room for some fields, and for the first elements of a list
    Table* newTable(size_t fields = 0, size_t elements = 0) { return adopt(Table::create(pool_, fields, elements)); }
    // Whoever calls this must fill in the captured values.
    Closure* newClosure(const LoadedFunction* function, size_t captureCount) {
        return adopt(Closure::create(pool_, function, captureCount));
    }
    Instance* newInstance(const LoadedClass& type) { return adopt(Instance::create(pool_, type)); }
    Buffer* newBuffer(size_t size) { return adopt(Buffer::create(pool_, size)); }
    BuiltinFunction* newBuiltin(std::string name, BuiltinCode code, const void* data = nullptr) {
        return create<BuiltinFunction>(std::move(name), code, data);
    }
    Box* newBox(Value value) { return create<Box>(value); }
    PendingError* newPendingError(RuntimeError error) { return create<PendingError>(std::move(error)); }

    Pool& pool() { return pool_; }

    bool shouldCollect() const {
#ifdef GAY_GC_STRESS
        return true;
#else
        return pool_.used() >= threshold_;
#endif
    }

    // visitRoots(mark) must pass every live value to mark.
    template <typename VisitRoots>
    void collect(VisitRoots visitRoots) {
        visitRoots([this](Value value) { mark(value); });
        while (!pending_.empty()) {
            Object* object = pending_.back();
            pending_.pop_back();
            trace(object);
        }
        sweep();
        threshold_ = std::max(MinimumThreshold, pool_.used() * 2);
    }

private:
    template <typename T, typename... Parts>
    T* create(Parts&&... parts) {
        return adopt(::new (pool_.allocate(sizeof(T))) T(std::forward<Parts>(parts)...));
    }
    template <typename T>
    T* adopt(T* object) {
        object->next = objects_;
        objects_ = object;
        return object;
    }
    void mark(Value value) {
        if (!value.isOnHeap() || value.object()->isMarked) return;
        value.object()->isMarked = true;
        if (!value.isString()) pending_.push_back(value.object()); // a string contains no other values
    }
    void trace(Object* object);
    void sweep();
    template <typename T>
    void destroyAs(Object* object) {
        std::destroy_at(static_cast<T*>(object));
        pool_.free(object, sizeof(T));
    }
    void destroy(Object* object);

    static constexpr size_t MinimumThreshold = 4 * 1024 * 1024;

    Pool pool_;
    Object* objects_ = nullptr;
    size_t threshold_ = MinimumThreshold;
    std::vector<Object*> pending_; // marked, but their contents are not visited yet
};

}
