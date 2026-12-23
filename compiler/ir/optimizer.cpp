#include "compiler/ir/optimizer.h"

#include "support/numeric.h"

#include <algorithm>
#include <cmath>
#include <iterator>
#include <map>
#include <ranges>
#include <set>
#include <unordered_map>

namespace gay::ir {

namespace {

// How often every register is read and written
struct UseCounts {
    std::vector<uint32_t> uses;
    std::vector<uint32_t> definitions; // receiving an argument is one too

    explicit UseCounts(const Function& function) : uses(function.registerCount), definitions(function.registerCount) {
        for (Register parameter = 0; parameter < function.parameterCount; parameter++) definitions[parameter]++;
        for (const Block& block : function.blocks) {
            for (const Instruction& instruction : block.instructions) {
                for (const Register arg : instruction.args) uses[arg]++;
                if (instruction.dest != NoRegister) definitions[instruction.dest]++;
            }
            for (const Register arg : block.terminator.args) uses[arg]++;
        }
    }
};

// ─── Constant folding and copy propagation ──────────

std::optional<Constant> foldNumbers(Op op, double left, double right) {
    switch (op) {
        case Op::Add: return left + right;
        case Op::Subtract: return left - right;
        case Op::Multiply: return left * right;
        case Op::Divide: return left / right;
        case Op::FloorDivide: return numeric::floorDivide(left, right);
        case Op::Modulo: return numeric::floorModulo(left, right);
        case Op::Power: return std::pow(left, right);
        case Op::Less: return left < right;
        case Op::LessEqual: return left <= right;
        default: return std::nullopt;
    }
}

bool isTruthy(const Constant& constant) {
    const auto* boolean = std::get_if<bool>(&constant);
    return !std::holds_alternative<std::monostate>(constant) && !(boolean && !*boolean);
}

std::optional<Constant> fold(Op op, const std::vector<const Constant*>& args) {
    if (op == Op::Concat) {
        std::string text;
        for (const Constant* arg : args) {
            if (std::holds_alternative<FunctionReference>(*arg)) return std::nullopt; // its name is not known here
            const auto* piece = std::get_if<std::string>(arg);
            text += piece ? *piece : describe(*arg);
        }
        return text;
    }
    if (op == Op::Not) return !isTruthy(*args[0]);
    if (op == Op::Equal) return *args[0] == *args[1];

    const auto* left = args.empty() ? nullptr : std::get_if<double>(args[0]);
    if (op == Op::Negate && left) return -*left;
    const auto* right = args.size() < 2 ? nullptr : std::get_if<double>(args[1]);
    return left && right ? foldNumbers(op, *left, *right) : std::nullopt;
}

bool neverReturnsNull(Op op) {
    switch (op) {
        case Op::Add:
        case Op::Subtract:
        case Op::Multiply:
        case Op::Divide:
        case Op::FloorDivide:
        case Op::Modulo:
        case Op::Power:
        case Op::Minimum:
        case Op::Maximum:
        case Op::Negate:
        case Op::Not:
        case Op::Math:
        case Op::Equal:
        case Op::Less:
        case Op::LessEqual:
        case Op::Concat:
        case Op::Length:
        case Op::NewClosure:
        case Op::NewTable:
        case Op::NewObject:
        case Op::IsInstance: return true;
        default: return false;
    }
}

// Replaces registers and variables by what is known about them. A register that is written only once has the same value
// wherever it is used, because registers are never read before they are written. For the others it matters what happens
// between two places.
class Propagation {
public:
    explicit Propagation(Function& function)
        : function_(function), definitions_(function.registerCount), predecessors_(function.blocks.size()) {
        const UseCounts counts(function);
        for (BlockId id = 0; id < function.blocks.size(); id++) {
            const Block& block = function.blocks[id];
            for (const BlockId next : function.successorsOf(id)) predecessors_[next].push_back(id);
            if (block.handler) predecessors_[*block.handler].push_back(id);
            for (const Instruction& instruction : block.instructions) {
                const Place place{id, &instruction};
                if (instruction.op == Op::SetGlobal) globals_[instruction.index] = place;
                if (instruction.dest == NoRegister) continue;
                if (counts.definitions[instruction.dest] == 1) {
                    definitions_[instruction.dest] = place;
                } else {
                    rewrites_[instruction.dest].push_back(place);
                }
            }
        }
    }

    void run() {
        for (BlockId id = 0; id < function_.blocks.size(); id++) {
            Block& block = function_.blocks[id];
            constants_.clear();
            copies_.clear();
            for (Instruction& instruction : block.instructions) {
                here_ = {id, &instruction};
                visit(instruction);
            }
            here_ = {id, block.instructions.data() + block.instructions.size()};
            visit(block.terminator);
        }
    }

private:
    struct Place {
        BlockId block = 0;
        const Instruction* instruction = nullptr;
    };

    void visit(Instruction& instruction) {
        for (Register& arg : instruction.args) arg = sourceOf(arg);
        if (const Register source = sourceOfVariable(instruction); source != NoRegister) {
            instruction = {Op::Copy, instruction.dest, {sourceOf(source)}, 0, instruction.origin};
        }
        if (instruction.op == Op::RequireValue && isNeverNull(instruction.args[0])) {
            const Register reg = instruction.args[0];
            instruction = {Op::Copy, reg, {reg}, 0, instruction.origin}; // does nothing
            return;
        }
        if (instruction.op == Op::Call) {
            const Instruction* closure = definitionOf(instruction.args[0], Op::NewClosure);
            const Constant* constant = constantIn(instruction.args[0]);
            const auto* function = constant ? std::get_if<FunctionReference>(constant) : nullptr;
            if (closure) instruction.index = closure->index;
            if (function) instruction.index = function->index;
        }

        std::vector<const Constant*> known;
        for (const Register arg : instruction.args) {
            if (const Constant* constant = constantIn(arg)) known.push_back(constant);
        }
        if (instruction.dest != NoRegister && !known.empty() && known.size() == instruction.args.size()) {
            const auto folded = instruction.op == Op::Copy ? std::optional(*known[0]) : fold(instruction.op, known);
            if (folded) {
                instruction.op = Op::Constant;
                instruction.args.clear();
                instruction.index = function_.addConstant(*folded);
            }
        }

        if (instruction.dest == NoRegister || definitions_[instruction.dest].instruction) return;
        forget(instruction.dest);
        if (instruction.op == Op::Constant) constants_[instruction.dest] = instruction.index;
        if (instruction.op == Op::Copy && instruction.args[0] != instruction.dest) {
            copies_[instruction.dest] = instruction.args[0];
        }
    }

    void visit(Terminator& terminator) {
        for (Register& arg : terminator.args) arg = sourceOf(arg);
        if (terminator.kind != TerminatorKind::Branch) return;
        if (const Constant* condition = constantIn(terminator.args[0])) {
            const BlockId target = isTruthy(*condition) ? terminator.target : terminator.otherwise;
            terminator = {TerminatorKind::Jump, {}, target, 0, terminator.origin};
        }
    }

    void forget(Register reg) {
        constants_.erase(reg);
        copies_.erase(reg);
        std::erase_if(copies_, [&](const auto& entry) { return entry.second == reg; });
    }

    // The instruction that sets a register, if there is only one and it is of this kind
    const Instruction* definitionOf(Register reg, Op op) const {
        const Instruction* definition = definitions_[reg].instruction;
        return definition && definition->op == op ? definition : nullptr;
    }

    const Constant* constantIn(Register reg) const {
        if (const Instruction* definition = definitionOf(reg, Op::Constant)) return &function_.constants[definition->index];
        const auto known = constants_.find(reg);
        return known == constants_.end() ? nullptr : &function_.constants[known->second];
    }

    bool isNeverNull(Register reg) const {
        if (const Constant* constant = constantIn(reg)) return !std::holds_alternative<std::monostate>(*constant);
        const Instruction* definition = definitions_[reg].instruction;
        return definition && neverReturnsNull(definition->op);
    }

    Register sourceOf(Register reg) const {
        while (true) {
            if (const Instruction* definition = definitionOf(reg, Op::Copy)) {
                if (!isUnchangedSince(definitions_[reg], definition->args[0])) return reg;
                reg = definition->args[0];
            } else {
                const auto copy = copies_.find(reg);
                if (copy == copies_.end()) return reg;
                reg = copy->second;
            }
        }
    }

    // The register that a global or captured variable got its value from, if that happened in this function
    Register sourceOfVariable(const Instruction& instruction) const {
        Place place;
        size_t position = 0;
        if (instruction.op == Op::GetFixed) {
            const auto known = globals_.find(instruction.index);
            if (known != globals_.end()) place = known->second;
        } else if (instruction.op == Op::GetCapture && !instruction.args.empty()) {
            if (definitionOf(instruction.args[0], Op::NewClosure)) place = definitions_[instruction.args[0]];
            position = instruction.index;
        }
        if (!place.instruction) return NoRegister;
        const Register source = place.instruction->args[position];
        return isUnchangedSince(place, source) ? source : NoRegister;
    }

    // Whether a register still has the value that it had at an earlier place. Every way to here goes through that place,
    // so only the code between the two can have changed the register.
    bool isUnchangedSince(const Place& since, Register reg) const {
        constexpr size_t MaxWrites = 32;
        constexpr size_t MaxBlocks = 32;
        const auto writes = rewrites_.find(reg);
        if (writes == rewrites_.end()) return true;
        if (writes->second.size() > MaxWrites) return false;

        std::vector<BlockId> between;
        std::vector<BlockId> pending;
        if (since.block != here_.block) pending = predecessors_[here_.block];
        while (!pending.empty()) {
            const BlockId id = pending.back();
            pending.pop_back();
            if (id == since.block || std::ranges::contains(between, id)) continue;
            if (between.size() == MaxBlocks) return false;
            between.push_back(id);
            pending.insert(pending.end(), predecessors_[id].begin(), predecessors_[id].end());
        }
        return std::ranges::none_of(writes->second, [&](const auto& write) {
            if (std::ranges::contains(between, write.block)) return true;
            if (write.block != since.block && write.block != here_.block) return false;
            return (write.block != since.block || write.instruction > since.instruction) &&
                   (write.block != here_.block || write.instruction < here_.instruction);
        });
    }

    Function& function_;
    std::vector<Place> definitions_; // of the registers that are written once
    std::unordered_map<Register, std::vector<Place>> rewrites_; // of the others
    std::unordered_map<uint32_t, Place> globals_; // where a global is set
    std::vector<std::vector<BlockId>> predecessors_;
    Place here_;
    // For registers that are written several times, only within the current block
    std::unordered_map<Register, uint32_t> constants_;
    std::unordered_map<Register, Register> copies_;
};

// ─── Unused code ────────────────────────────────────────

// A variable needs no box if no closure shares it. This is common after a call of a local function was inlined.
bool removeBoxes(Function& function) {
    std::vector<bool> isShared(function.registerCount);
    for (const Block& block : function.blocks) {
        for (const Instruction& instruction : block.instructions) {
            if (instruction.dest != NoRegister && instruction.op != Op::NewBox) isShared[instruction.dest] = true;
            const bool isAccess = instruction.op == Op::GetBox || instruction.op == Op::SetBox;
            for (size_t i = isAccess ? 1 : 0; i < instruction.args.size(); i++) isShared[instruction.args[i]] = true;
        }
    }

    bool changed = false;
    for (Block& block : function.blocks) {
        for (Instruction& instruction : block.instructions) {
            const auto& [op, dest, args, index, origin] = instruction;
            const bool isAccess = op == Op::GetBox || op == Op::SetBox;
            if ((op != Op::NewBox && !isAccess) || isShared[isAccess ? args[0] : dest]) continue;
            const bool isWrite = op == Op::SetBox;
            instruction = {Op::Copy, isWrite ? args[0] : dest, {isWrite ? args[1] : args[0]}, 0, origin};
            changed = true;
        }
    }
    return changed;
}

// Replaces tables and objects that never leave the function by registers for their fields. This is common after small
// functions were inlined, like in `더하기(가, 곱하기(나, 2))`.
class TableRemoval {
public:
    explicit TableRemoval(Function& function) : function_(function) {}

    bool run() {
        findCandidates();
        for (const Block& block : function_.blocks) {
            for (const Instruction& instruction : block.instructions) inspect(instruction);
            for (const Register arg : block.terminator.args) candidates_.erase(arg);
        }
        assignRegisters();
        if (candidates_.empty()) return false;
        for (Block& block : function_.blocks) {
            findFirstWrites(block);
            std::vector<Instruction> instructions;
            for (Instruction& instruction : block.instructions) replace(instruction, instructions);
            block.instructions = std::move(instructions);
        }
        return true;
    }

private:
    enum class KeyKind { Name, Position, Slot };
    using Key = std::pair<KeyKind, uint32_t>;

    struct Field {
        Register reg = NoRegister;
        bool isWrittenFirst = false; // right after the creation. The others start with 보추.
    };
    struct Candidate {
        Op creation;
        std::map<Key, Field> fields;
    };

    static bool isCreation(const Instruction& instruction) {
        return instruction.op == Op::NewTable || instruction.op == Op::NewObject;
    }

    void findCandidates() {
        const UseCounts counts(function_);
        positions_.resize(function_.registerCount);
        for (const Block& block : function_.blocks) {
            for (const Instruction& instruction : block.instructions) {
                const Register dest = instruction.dest;
                if (dest == NoRegister || counts.definitions[dest] != 1) continue;
                if (isCreation(instruction)) candidates_[dest].creation = instruction.op;
                if (instruction.op == Op::Constant) positions_[dest] = positionIn(function_.constants[instruction.index]);
            }
        }
    }

    static std::optional<uint32_t> positionIn(const Constant& constant) {
        constexpr double Limit = 1000;
        const auto* number = std::get_if<double>(&constant);
        if (!number || !(*number >= 0 && *number < Limit) || std::floor(*number) != *number) return std::nullopt;
        return static_cast<uint32_t>(*number);
    }

    // The fields of args[0] that an instruction reads into its dest, or sets to the other args. Empty if it does something
    // else, or if that is not certain.
    std::vector<Key> keysOf(const Instruction& instruction) const {
        const uint32_t index = instruction.index;
        switch (instruction.op) {
            case Op::GetField:
            case Op::SetField:
            case Op::AddField: return {{KeyKind::Name, index}};
            case Op::GetSlot:
            case Op::SetSlot: return {{KeyKind::Slot, index}};
            case Op::GetIndex: {
                const std::optional<uint32_t> position = positions_[instruction.args[1]];
                return position ? std::vector{Key{KeyKind::Position, *position}} : std::vector<Key>();
            }
            case Op::AppendItems: {
                std::vector<Key> keys;
                for (uint32_t i = 1; i < instruction.args.size(); i++) keys.emplace_back(KeyKind::Position, index + i - 1);
                return keys;
            }
            default: return {};
        }
    }

    // Drops the candidates that the instruction uses in another way.
    void inspect(const Instruction& instruction) {
        const std::vector<Register>& args = instruction.args;
        const std::vector<Key> keys = keysOf(instruction);
        for (size_t i = keys.empty() ? 0 : 1; i < args.size(); i++) candidates_.erase(args[i]);
        const auto found = keys.empty() ? candidates_.end() : candidates_.find(args[0]);
        if (found == candidates_.end()) return;
        // An object that is an `아무거나` has no slots here, only names.
        const bool isSlot = keys.front().first == KeyKind::Slot;
        if (isSlot != (found->second.creation == Op::NewObject)) {
            candidates_.erase(found);
            return;
        }
        for (const Key& key : keys) found->second.fields.try_emplace(key);
    }

    void assignRegisters() {
        // More of them would cost more than the tables.
        constexpr size_t MaxFields = 32;
        constexpr size_t MaxRegisters = 512;
        size_t total = 0;
        std::erase_if(candidates_, [&](auto& entry) {
            std::map<Key, Field>& fields = entry.second.fields;
            if (fields.size() > MaxFields || total + fields.size() > MaxRegisters) return true;
            total += fields.size();
            for (auto& [_, field] : fields) field.reg = function_.registerCount++;
            return false;
        });
    }

    void findFirstWrites(const Block& block) {
        std::map<Register, std::set<Key>> written; // before anything could read them, seen from the current place
        for (const Instruction& instruction : block.instructions | std::views::reverse) {
            const std::vector<Key> keys = keysOf(instruction);
            if (isCreation(instruction) && candidates_.contains(instruction.dest)) {
                std::map<Key, Field>& fields = candidates_.at(instruction.dest).fields;
                for (const Key& key : written[instruction.dest]) fields.at(key).isWrittenFirst = true;
            } else if (!keys.empty() && candidates_.contains(instruction.args[0])) {
                std::set<Key>& known = written[instruction.args[0]];
                if (instruction.dest == NoRegister) {
                    known.insert(keys.begin(), keys.end());
                } else {
                    known.erase(keys.front());
                }
            } else if (block.handler && !isPure(instruction.op)) {
                written.clear(); // after an error here, the handler could read them
            }
        }
    }

    void replace(Instruction& instruction, std::vector<Instruction>& out) {
        const std::vector<Key> keys = keysOf(instruction);
        const auto found = isCreation(instruction) ? candidates_.find(instruction.dest)
                           : keys.empty()          ? candidates_.end()
                                                   : candidates_.find(instruction.args[0]);
        if (found == candidates_.end()) {
            out.push_back(std::move(instruction));
            return;
        }
        const std::map<Key, Field>& fields = found->second.fields;
        const Origin origin = instruction.origin;
        if (isCreation(instruction)) {
            for (const auto& [_, field] : fields) {
                if (!field.isWrittenFirst) out.push_back({Op::Constant, field.reg, {}, function_.addConstant({}), origin});
            }
        } else if (instruction.dest != NoRegister) {
            out.push_back({Op::Copy, instruction.dest, {fields.at(keys.front()).reg}, 0, origin});
        } else {
            for (size_t i = 0; i < keys.size(); i++) {
                out.push_back({Op::Copy, fields.at(keys[i]).reg, {instruction.args[1 + i]}, 0, origin});
            }
        }
    }

    Function& function_;
    std::map<Register, Candidate> candidates_;
    std::vector<std::optional<uint32_t>> positions_; // what registers hold, if it is a possible position in a list
};

bool removeDeadCode(Function& function) {
    const UseCounts counts(function);
    size_t removed = 0;
    for (Block& block : function.blocks) {
        removed += std::erase_if(block.instructions, [&](const Instruction& instruction) {
            const bool isSelfCopy = instruction.op == Op::Copy && instruction.args[0] == instruction.dest;
            return isSelfCopy || (isPure(instruction.op) && counts.uses[instruction.dest] == 0);
        });
    }
    return removed > 0;
}

// Replaces a register in the rest of a block. Fails if that does not reach all of its `count` uses.
bool renameUses(Block& block, size_t first, Register from, Register to, size_t count) {
    std::vector<Register*> uses;
    const auto collect = [&](std::vector<Register>& args) {
        for (Register& arg : args) {
            if (arg == from) uses.push_back(&arg);
        }
    };
    bool isOverwritten = false;
    for (size_t i = first; i < block.instructions.size() && uses.size() < count && !isOverwritten; i++) {
        collect(block.instructions[i].args);
        isOverwritten = block.instructions[i].dest == to;
    }
    if (!isOverwritten) collect(block.terminator.args);
    if (uses.size() != count) return false;
    for (Register* use : uses) *use = to;
    return true;
}

// Turns `t = a + b; x = t` into `x = a + b` if t is only used in this block.
bool combineCopies(Function& function) {
    UseCounts counts(function);
    bool changed = false;
    for (Block& block : function.blocks) {
        std::vector<Instruction> kept;
        for (size_t i = 0; i < block.instructions.size(); i++) {
            Instruction& instruction = block.instructions[i];
            if (instruction.op == Op::Copy && !kept.empty() && kept.back().dest == instruction.args[0]) {
                const Register temporary = instruction.args[0];
                const size_t otherUses = counts.uses[temporary] - 1;
                if (counts.definitions[temporary] == 1 && renameUses(block, i + 1, temporary, instruction.dest, otherUses)) {
                    kept.back().dest = instruction.dest;
                    counts.uses[instruction.dest] += static_cast<uint32_t>(otherUses);
                    changed = true;
                    continue;
                }
            }
            kept.push_back(std::move(instruction));
        }
        block.instructions = std::move(kept);
    }
    return changed;
}

// ─── Blocks ──────────────────────────────────────────────

bool canThrow(const Block& block) {
    const TerminatorKind end = block.terminator.kind;
    return end == TerminatorKind::Error || end == TerminatorKind::Rethrow ||
           std::ranges::any_of(block.instructions, [](const Instruction& item) { return !isPure(item.op); });
}

// Skips blocks that do nothing but jump, or branch on a condition that is already decided. This is what is left of
// `만약 (a && b)` if a function computes the condition.
bool threadJumps(Function& function) {
    bool changed = false;
    // The condition is known to be true or false on the way to the target.
    const auto finalTarget = [&](BlockId target, Register condition, bool isTrue) {
        for (size_t steps = 0; steps < function.blocks.size(); steps++) {
            const Block& block = function.blocks[target];
            const Terminator& terminator = block.terminator;
            const bool isDecided = terminator.kind == TerminatorKind::Branch && terminator.args[0] == condition;
            if (!block.instructions.empty() || (terminator.kind != TerminatorKind::Jump && !isDecided)) break;
            target = isDecided && !isTrue ? terminator.otherwise : terminator.target;
            changed |= isDecided;
        }
        return target;
    };
    for (Block& block : function.blocks) {
        Terminator& terminator = block.terminator;
        if (terminator.kind == TerminatorKind::Jump) {
            terminator.target = finalTarget(terminator.target, NoRegister, false);
            const Block& next = function.blocks[terminator.target];
            if (next.instructions.empty() && next.terminator.kind == TerminatorKind::Branch && &next != &block) {
                terminator = next.terminator;
                changed = true;
            }
        }
        if (!terminator.isBranch()) continue;
        const Register condition = terminator.kind == TerminatorKind::Branch ? terminator.args[0] : NoRegister;
        terminator.target = finalTarget(terminator.target, condition, true);
        terminator.otherwise = finalTarget(terminator.otherwise, condition, false);
        if (terminator.kind == TerminatorKind::Branch && terminator.target == terminator.otherwise) {
            terminator = {TerminatorKind::Jump, {}, terminator.target, 0, terminator.origin};
        }
    }
    return changed;
}

// Appends a block to the one before it if that is the only way to reach it.
void mergeBlocks(Function& function) {
    std::vector<uint32_t> predecessors(function.blocks.size());
    predecessors[0]++;
    for (BlockId id = 0; id < function.blocks.size(); id++) {
        for (const BlockId next : function.successorsOf(id)) predecessors[next]++;
        if (function.blocks[id].handler) predecessors[*function.blocks[id].handler] += 2;
    }
    for (BlockId id = 0; id < function.blocks.size(); id++) {
        Block& block = function.blocks[id];
        while (block.terminator.kind == TerminatorKind::Jump) {
            const BlockId nextId = block.terminator.target;
            Block& next = function.blocks[nextId];
            const bool sameRegion = block.handler == next.handler || !canThrow(block) || !canThrow(next);
            if (nextId == id || predecessors[nextId] != 1 || !sameRegion) break;
            if (canThrow(next)) {
                block.handler = next.handler;
                block.errorRegister = next.errorRegister;
            }
            std::ranges::move(next.instructions, std::back_inserter(block.instructions));
            block.terminator = next.terminator;
            next.instructions.clear();
            next.terminator = {};
            next.handler.reset();
        }
    }
}

// Keeps the reachable blocks, ordered so that the true branch directly follows its condition.
void orderBlocks(Function& function) {
    for (Block& block : function.blocks) {
        if (!canThrow(block)) block.handler.reset();
    }

    enum class Visit { None, Open, Done };
    std::vector<Visit> visits(function.blocks.size(), Visit::None);
    std::vector<BlockId> postorder;
    std::vector<BlockId> stack{0};
    while (!stack.empty()) {
        const BlockId id = stack.back();
        if (visits[id] != Visit::None) {
            stack.pop_back();
            if (visits[id] == Visit::Open) postorder.push_back(id);
            visits[id] = Visit::Done;
            continue;
        }
        visits[id] = Visit::Open;
        const std::vector<BlockId> successors = function.successorsOf(id);
        // What is added last finishes first, and what finishes first is placed last.
        for (const BlockId next : successors) {
            if (visits[next] == Visit::None) stack.push_back(next);
        }
        const auto handler = function.blocks[id].handler;
        if (handler && visits[*handler] == Visit::None) stack.push_back(*handler);
    }

    std::vector<BlockId> renamed(function.blocks.size());
    std::vector<Block> ordered;
    for (auto id = postorder.rbegin(); id != postorder.rend(); ++id) {
        renamed[*id] = static_cast<BlockId>(ordered.size());
        ordered.push_back(std::move(function.blocks[*id]));
    }
    for (Block& block : ordered) {
        block.terminator.target = renamed[block.terminator.target];
        block.terminator.otherwise = renamed[block.terminator.otherwise];
        if (block.handler) block.handler = renamed[*block.handler];
    }
    function.blocks = std::move(ordered);
}

// The registers that a block gets from other blocks
std::vector<bool> findSharedRegisters(const Function& function) {
    std::vector<bool> isShared(function.registerCount);
    std::vector<BlockId> writer(function.registerCount, UINT32_MAX);
    for (BlockId id = 0; id < function.blocks.size(); id++) {
        const auto read = [&](const std::vector<Register>& args) {
            for (const Register arg : args) {
                if (writer[arg] != id) isShared[arg] = true;
            }
        };
        for (const Instruction& instruction : function.blocks[id].instructions) {
            read(instruction.args);
            if (instruction.dest != NoRegister) writer[instruction.dest] = id;
        }
        read(function.blocks[id].terminator.args);
    }
    return isShared;
}

// Combines `t = a < b; branch t` into one comparing branch.
bool fuseBranch(Block& block, const std::vector<bool>& isShared) {
    Terminator& terminator = block.terminator;
    if (terminator.kind != TerminatorKind::Branch || block.instructions.empty()) return false;
    const Instruction& last = block.instructions.back();
    if (last.dest != terminator.args[0] || isShared[last.dest]) return false;

    switch (last.op) {
        case Op::Not: std::swap(terminator.target, terminator.otherwise); break;
        case Op::Equal: terminator.kind = TerminatorKind::BranchEqual; break;
        case Op::Less: terminator.kind = TerminatorKind::BranchLess; break;
        case Op::LessEqual: terminator.kind = TerminatorKind::BranchLessEqual; break;
        default: return false;
    }
    terminator.args = last.args;
    terminator.origin = last.origin;
    block.instructions.pop_back();
    return true;
}

// ─── Loops ────────────────────────────────────────────────

// A variable that never changes is read once at the start, so that loops need not read it every round. It has its value
// before a function that uses it can run, except in the function that sets it.
bool loadGlobalsOnce(Function& function) {
    std::set<uint32_t> own;
    for (const Block& block : function.blocks) {
        for (const Instruction& instruction : block.instructions) {
            if (instruction.op == Op::SetGlobal) own.insert(instruction.index);
        }
    }

    const std::vector<bool> isInLoop = function.findLoopBlocks();
    std::map<uint32_t, Instruction> loads; // by slot
    for (BlockId id = 0; id < function.blocks.size(); id++) {
        if (!isInLoop[id]) continue;
        for (const Instruction& instruction : function.blocks[id].instructions) {
            const uint32_t slot = instruction.index;
            if (instruction.op != Op::GetFixed || own.contains(slot) || loads.contains(slot)) continue;
            loads.emplace(slot, Instruction{Op::GetFixed, function.registerCount++, {}, slot, instruction.origin});
        }
    }
    if (loads.empty()) return false;

    for (Block& block : function.blocks) {
        for (Instruction& instruction : block.instructions) {
            const auto load = instruction.op == Op::GetFixed ? loads.find(instruction.index) : loads.end();
            if (load == loads.end()) continue;
            instruction = {Op::Copy, instruction.dest, {load->second.dest}, 0, instruction.origin};
        }
    }
    std::vector<Instruction>& entry = function.blocks.front().instructions;
    for (const auto& [slot, load] : loads) entry.insert(entry.begin(), load);
    return true;
}

// A constant that is set once is put into its register by the call, so that loops need not load it every round.
void pinConstants(Function& function) {
    constexpr size_t MaxPinnedInLoops = 200;
    constexpr size_t MaxPinned = 16; // every call has to fill them, so only a few come from outside of loops

    const UseCounts counts(function);
    const std::vector<bool> isInLoop = function.findLoopBlocks();
    std::unordered_map<uint32_t, Register> pinned; // constant index → register
    std::unordered_map<Register, Register> replacements;

    const auto pinBlocks = [&](bool inLoops, size_t limit) {
        for (BlockId id = 0; id < function.blocks.size(); id++) {
            if (isInLoop[id] != inLoops) continue;
            std::erase_if(function.blocks[id].instructions, [&](const Instruction& instruction) {
                const bool isFixed = instruction.op == Op::Constant && counts.definitions[instruction.dest] == 1;
                if (!isFixed || (!pinned.contains(instruction.index) && pinned.size() >= limit)) return false;
                const auto [entry, isNew] = pinned.try_emplace(instruction.index, instruction.dest);
                if (isNew) function.pinnedConstants.push_back({instruction.dest, instruction.index});
                replacements[instruction.dest] = entry->second;
                return true;
            });
        }
    };
    pinBlocks(true, MaxPinnedInLoops);
    pinBlocks(false, MaxPinned);

    const auto replace = [&](std::vector<Register>& args) {
        for (Register& arg : args) {
            if (const auto found = replacements.find(arg); found != replacements.end()) arg = found->second;
        }
    };
    for (Block& block : function.blocks) {
        for (Instruction& instruction : block.instructions) replace(instruction.args);
        replace(block.terminator.args);
    }
}

// Checks the condition at the end of a loop instead of jumping back to it. This saves one jump per round.
void rotateLoops(Function& function) {
    constexpr size_t MaxCopied = 4;
    for (BlockId id = 0; id < function.blocks.size(); id++) {
        Block& end = function.blocks[id];
        if (end.terminator.kind != TerminatorKind::Jump || end.terminator.target > id) continue;
        const Block& header = function.blocks[end.terminator.target];
        const bool sameRegion = end.handler == header.handler && end.errorRegister == header.errorRegister;
        if (&header == &end || !header.terminator.isBranch() || !sameRegion || header.instructions.size() > MaxCopied) {
            continue;
        }
        end.instructions.insert(end.instructions.end(), header.instructions.begin(), header.instructions.end());
        end.terminator = header.terminator;
    }
}

// Every round of a loop goes through the target of a jump back.
void addStopChecks(Function& function) {
    std::set<BlockId> targets;
    for (BlockId id = 0; id < function.blocks.size(); id++) {
        for (const BlockId next : function.successorsOf(id)) {
            if (next <= id) targets.insert(next);
        }
    }
    for (const BlockId id : targets) {
        auto& [instructions, terminator, handler, errorRegister] = function.blocks[id];
        const Origin origin = instructions.empty() ? terminator.origin : instructions.front().origin;
        instructions.insert(instructions.begin(), {Op::CheckStop, NoRegister, {}, 0, origin});
    }
}

}

void simplify(Function& function) {
    constexpr int MaxRounds = 8;
    orderBlocks(function);
    for (int round = 0; round < MaxRounds; round++) {
        Propagation(function).run();
        const bool removedBranches = threadJumps(function);
        mergeBlocks(function);
        orderBlocks(function);
        const bool removedBoxes = removeBoxes(function);
        const bool removedTables = TableRemoval(function).run();
        const bool removedCode = removeDeadCode(function);
        const bool removedCopies = combineCopies(function);
        if (!removedBranches && !removedBoxes && !removedTables && !removedCode && !removedCopies) break;
    }
}

void prepareForBytecode(Function& function, bool canBeStopped) {
    if (loadGlobalsOnce(function)) simplify(function);
    pinConstants(function);

    const std::vector<bool> isShared = findSharedRegisters(function);
    for (Block& block : function.blocks) {
        while (fuseBranch(block, isShared)) {}
    }
    rotateLoops(function);
    if (canBeStopped) addStopChecks(function);
}

}
