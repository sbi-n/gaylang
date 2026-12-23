#pragma once

#include "vm/value.h"

#include <cstddef>
#include <cstdint>
#include <unordered_map>
#include <vector>

namespace gay {

// Values that a program around the VM still uses. They stay alive although no script can reach them.
class Handles {
public:
    // Until the number of held values is reduced again
    Value hold(Value value) {
        if (value.isOnHeap()) held_.push_back(value);
        return value;
    }
    size_t heldCount() const { return held_.size(); }
    void reduceTo(size_t count) {
        if (count < held_.size()) held_.resize(count);
    }

    // Until every keep has its release
    void keep(Value value) {
        if (value.isOnHeap()) kept_[value.bits()]++;
    }
    void release(Value value) {
        const auto found = kept_.find(value.bits());
        if (found != kept_.end() && --found->second == 0) kept_.erase(found);
    }

    template <typename Visit>
    void visitValues(Visit visit) const {
        for (const Value value : held_) visit(value);
        for (const auto& [bits, _] : kept_) visit(Value::fromBits(bits));
    }

private:
    std::vector<Value> held_;
    std::unordered_map<uint64_t, size_t> kept_; // how often each one is kept
};

}
