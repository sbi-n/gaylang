#include "native/layout.h"

#include "vm/instance.h"
#include "vm/object.h"

#include <cstring>
#include <vector>

namespace gay::native {

namespace {

template <typename Object, typename Member>
int32_t distance(const Object& object, const Member& member) {
    return static_cast<int32_t>(reinterpret_cast<const char*>(&member) - reinterpret_cast<const char*>(&object));
}

template <typename Vector>
bool isUsual(Vector sample) {
    sample.resize(3);
    sample.pop_back();
    const void* parts[3];
    static_assert(sizeof sample >= sizeof parts);
    std::memcpy(parts, &sample, sizeof parts);
    return parts[0] == sample.data() && parts[1] == sample.data() + sample.size() &&
           parts[2] == sample.data() + sample.capacity();
}

}

std::optional<Layout> Layout::find() {
    if (!isUsual(std::vector<Value>())) return std::nullopt;

    Pool pool;
    String* const string = String::create(pool, {});
    Closure* const closure = Closure::create(pool, nullptr, 1);
    const Box box{Value()};
    const ClassDescriptor descriptor;
    const LoadedClass type(descriptor, 0, nullptr, {});
    Instance* const instance = Instance::create(pool, type);
    const Layout layout = {
        .interned = distance(*string, string->isInterned),
        .function = distance(*closure, closure->function),
        .captures = distance(*closure, *closure->captures()),
        .content = distance(box, box.value),
        .type = distance(*instance, instance->type),
        .fields = distance(*instance, *instance->fields()),
        .methods = distance(type, type.methods),
        .table = Table::layout(),
    };
    String::destroy(pool, string);
    Closure::destroy(pool, closure);
    Instance::destroy(pool, instance);
    return layout;
}

}
