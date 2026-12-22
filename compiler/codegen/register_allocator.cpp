#include "compiler/codegen/register_allocator.h"

#include <algorithm>
#include <bit>
#include <cstdint>
#include <map>
#include <set>

namespace gay::codegen {

namespace {

// One bit per register. Large functions have thousands of blocks, so whole words are combined at once.
class RegisterSet {
public:
    explicit RegisterSet(size_t registerCount) : words_((registerCount + WordBits - 1) / WordBits) {}

    void add(ir::Register reg) { words_[reg / WordBits] |= uint64_t{1} << reg % WordBits; }
    void remove(ir::Register reg) { words_[reg / WordBits] &= ~(uint64_t{1} << reg % WordBits); }

    // Returns true if something new was added.
    bool addAll(const RegisterSet& other) {
        uint64_t added = 0;
        for (size_t i = 0; i < words_.size(); i++) {
            added |= other.words_[i] & ~words_[i];
            words_[i] |= other.words_[i];
        }
        return added != 0;
    }

    template <typename Visit>
    void visit(Visit visit) const {
        for (size_t i = 0; i < words_.size(); i++) {
            for (uint64_t rest = words_[i]; rest != 0; rest &= rest - 1) {
                visit(static_cast<ir::Register>(i * WordBits + std::countr_zero(rest)));
            }
        }
    }

private:
    static constexpr size_t WordBits = 64;
    std::vector<uint64_t> words_;
};

struct Liveness {
    std::vector<RegisterSet> in;
    std::vector<RegisterSet> out;
};

Liveness analyzeLiveness(const ir::Function& function) {
    const size_t blockCount = function.blocks.size();
    const RegisterSet empty(function.registerCount);
    Liveness live{{blockCount, empty}, {blockCount, empty}};

    // The VM writes the message on an error, so an unused message needs a register too.
    for (const ir::Block& block : function.blocks) {
        if (block.handler) live.in[*block.handler].add(block.errorRegister);
    }

    for (bool changed = true; changed;) {
        changed = false;
        for (size_t id = blockCount; id-- > 0;) {
            const ir::Block& block = function.blocks[id];
            for (const ir::BlockId next : function.successorsOf(static_cast<ir::BlockId>(id))) {
                changed |= live.out[id].addAll(live.in[next]);
            }
            if (block.handler) changed |= live.out[id].addAll(live.in[*block.handler]);

            RegisterSet current = live.out[id];
            for (const ir::Register arg : block.terminator.args) current.add(arg);
            for (size_t i = block.instructions.size(); i-- > 0;) {
                const ir::Instruction& instruction = block.instructions[i];
                if (instruction.dest != ir::NoRegister) current.remove(instruction.dest);
                for (const ir::Register arg : instruction.args) current.add(arg);
            }
            // An error can leave a block anywhere, so the values its handler uses are live in the whole block.
            if (block.handler) current.addAll(live.in[*block.handler]);
            changed |= live.in[id].addAll(current);
        }
    }
    return live;
}

struct Interval {
    ir::Register reg;
    uint32_t begin = UINT32_MAX;
    uint32_t end = 0;

    void include(uint32_t position) {
        begin = std::min(begin, position);
        end = std::max(end, position);
    }
};

// Every instruction has two positions: it reads its arguments at the even one and writes its result at the odd one.
// This way a result can go straight into a register that was just read for the last time.
std::vector<Interval> buildIntervals(const ir::Function& function) {
    const Liveness live = analyzeLiveness(function);
    std::vector<Interval> intervals(function.registerCount);
    for (ir::Register reg = 0; reg < function.registerCount; reg++) intervals[reg].reg = reg;
    for (ir::Register parameter = 0; parameter < function.parameterCount; parameter++) intervals[parameter].include(0);
    for (const ir::PinnedConstant& pinned : function.pinnedConstants) intervals[pinned.reg].include(0);

    const auto includeAll = [&](const RegisterSet& registers, uint32_t position) {
        registers.visit([&](ir::Register reg) { intervals[reg].include(position); });
    };

    uint32_t position = 2;
    for (size_t id = 0; id < function.blocks.size(); id++) {
        const ir::Block& block = function.blocks[id];
        includeAll(live.in[id], position);
        for (const ir::Instruction& instruction : block.instructions) {
            for (const ir::Register arg : instruction.args) intervals[arg].include(position);
            if (instruction.dest != ir::NoRegister) intervals[instruction.dest].include(position + 1);
            position += 2;
        }
        for (const ir::Register arg : block.terminator.args) intervals[arg].include(position);
        includeAll(live.out[id], position + 1);
        position += 2;
    }

    std::erase_if(intervals, [](const Interval& interval) { return interval.begin == UINT32_MAX; });
    std::ranges::sort(intervals, [](const Interval& left, const Interval& right) {
        return std::pair(left.begin, left.reg) < std::pair(right.begin, right.reg);
    });
    return intervals;
}

}

std::optional<RegisterAssignment> allocateRegisters(const ir::Function& function) {
    RegisterAssignment assignment;
    assignment.physical.resize(function.registerCount);

    std::set<uint32_t> free;
    std::multimap<uint32_t, uint32_t> active; // end position → physical register
    // Parameters start at position 0, so they are assigned first and get the registers from 0 in order.
    for (const Interval& interval : buildIntervals(function)) {
        while (!active.empty() && active.begin()->first < interval.begin) {
            free.insert(active.begin()->second);
            active.erase(active.begin());
        }
        uint32_t chosen;
        if (free.empty()) {
            chosen = assignment.count++;
        } else {
            chosen = *free.begin();
            free.erase(free.begin());
        }
        if (chosen > UINT16_MAX) return std::nullopt;
        assignment.physical[interval.reg] = static_cast<uint16_t>(chosen);
        active.emplace(interval.end, chosen);
    }
    return assignment;
}

}
