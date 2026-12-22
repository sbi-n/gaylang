#pragma once

#include "vm/instance.h"
#include "vm/object.h"
#include "vm/table.h"

#include <functional>

namespace gay {

// Creates objects and frees unused ones (mark and sweep).
// Never frees anything while creating an object. The VM calls collect when it is safe.
class Heap {
public:
    Heap() = default;
    ~Heap();
    Heap(const Heap&) = delete;
    Heap& operator=(const Heap&) = delete;

    Value newString(std::string text);
    // A new string: left followed by right
    Value join(const String& left, std::string_view right);
    Table* newTable(size_t expectedFields = 0);
    Closure* newClosure(const LoadedFunction* function);
    Instance* newInstance(const LoadedClass& type);
    BuiltinFunction* newBuiltin(std::string name, BuiltinCode code);
    Box* newBox(Value value);
    PendingError* newPendingError(RuntimeError error);

    // Must be called when an existing object has grown.
    void reportGrowth(size_t bytes) { allocated_ += bytes; }
    bool shouldCollect() const {
#ifdef GAY_GC_STRESS
        return true;
#else
        return allocated_ >= threshold_;
#endif
    }

    using MarkValue = std::function<void(Value)>;
    // visitRoots must pass every live value to MarkValue.
    void collect(const std::function<void(const MarkValue&)>& visitRoots);

private:
    template <typename T>
    T* adopt(T* object, size_t size);
    void mark(Value value);
    void trace(Object* object);
    void sweep();
    static size_t sizeOf(const Object* object);
    static void destroy(Object* object);

    static constexpr size_t MinimumThreshold = 4 * 1024 * 1024;

    Object* objects_ = nullptr;
    size_t allocated_ = 0;
    size_t threshold_ = MinimumThreshold;
    std::vector<Object*> pending_; // marked, but their contents are not visited yet
};

}
