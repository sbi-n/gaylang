#include "compiler/ir/inliner.h"

#include "compiler/ir/optimizer.h"

#include <algorithm>
#include <iterator>
#include <utility>

namespace gay::ir {

namespace {

constexpr size_t MaxBodySize = 30; // a longer function gains little from saving the call
constexpr size_t MaxGrowth = 1000; // for all calls in one function
constexpr size_t MaxDepth = 4;     // for calls in code that was inlined itself

size_t sizeOf(const Function& function) {
    size_t size = function.blocks.size();
    for (const Block& block : function.blocks) size += block.instructions.size();
    return size;
}

bool hasLoop(const Function& function) {
    return std::ranges::contains(function.findLoopBlocks(), true);
}

bool createsClosure(const Function& function) {
    return std::ranges::any_of(function.blocks, [](const Block& block) {
        return std::ranges::contains(block.instructions, Op::NewClosure, &Instruction::op);
    });
}

bool callsItself(const Function& function) {
    return std::ranges::any_of(function.blocks, [&](const Block& block) {
        return std::ranges::any_of(block.instructions, [&](const Instruction& instruction) {
            return instruction.op == Op::Call && instruction.index == function.index;
        });
    });
}

// Whether the call may be in code that was inlined itself. A function is not put into its own code again.
bool isAllowed(const Instruction& call, const Function& function) {
    Origin origin = call.origin;
    for (size_t depth = 0; origin.inlinedCall != NotInlined; depth++) {
        const InlinedCall& outer = function.inlinedCalls[origin.inlinedCall];
        if (outer.function == call.index || depth == MaxDepth) return false;
        origin = outer.origin;
    }
    return true;
}

// Copies the code of a function into another one. The copy gets its own registers and blocks.
class BodyCopy {
public:
    BodyCopy(Function& target, const Function& body, const Instruction& call)
        : target_(target), body_(body), call_(call), firstRegister_(target.registerCount),
          firstBlock_(static_cast<BlockId>(target.blocks.size())),
          inlinedCall_(static_cast<uint32_t>(target.inlinedCalls.size())) {
        target.registerCount += body.registerCount;
        target.inlinedCalls.push_back({call.index, call.origin});
        for (const auto& [function, origin] : body.inlinedCalls) {
            target.inlinedCalls.push_back({function, originFor(origin)});
        }
        for (const Register error : body.pendingErrors) target.pendingErrors.push_back(registerFor(error));
    }

    // Puts the arguments into the parameters.
    void passArguments(std::vector<Instruction>& instructions) const {
        for (Register parameter = 0; parameter < body_.parameterCount; parameter++) {
            const Register dest = registerFor(parameter);
            if (parameter + 1 < call_.args.size()) {
                instructions.push_back({Op::Copy, dest, {call_.args[parameter + 1]}, 0, call_.origin});
            } else {
                instructions.push_back({Op::Constant, dest, {}, target_.addConstant({}), call_.origin});
            }
        }
    }

    // The blocks replace a call in the block `around`. Returning goes to the block `next`.
    std::vector<Block> blocks(const Block& around, BlockId next) const {
        std::vector<Block> copies;
        for (const Block& block : body_.blocks) {
            Block& copy = copies.emplace_back();
            for (const Instruction& instruction : block.instructions) copy.instructions.push_back(copyOf(instruction));

            const auto& [kind, args, target, otherwise, origin] = block.terminator;
            copy.terminator = {kind, args, blockFor(target), blockFor(otherwise), originFor(origin)};
            for (Register& arg : copy.terminator.args) arg = registerFor(arg);
            if (kind == TerminatorKind::Return) {
                copy.instructions.push_back({Op::Copy, call_.dest, copy.terminator.args, 0, originFor(origin)});
                copy.terminator = {TerminatorKind::Jump, {}, next, 0, originFor(origin)};
            }

            copy.handler = block.handler ? blockFor(*block.handler) : around.handler;
            copy.errorRegister = block.handler ? registerFor(block.errorRegister) : around.errorRegister;
        }
        return copies;
    }

private:
    Register registerFor(Register reg) const { return reg == NoRegister ? reg : firstRegister_ + reg; }
    BlockId blockFor(BlockId block) const { return firstBlock_ + block; }

    Origin originFor(Origin origin) const {
        const bool isOwn = origin.inlinedCall == NotInlined;
        return {origin.span, isOwn ? inlinedCall_ : inlinedCall_ + 1 + origin.inlinedCall};
    }

    Instruction copyOf(const Instruction& source) const {
        Instruction copy{source.op, registerFor(source.dest), source.args, source.index, originFor(source.origin)};
        for (Register& arg : copy.args) arg = registerFor(arg);
        switch (copy.op) {
            case Op::Constant:
            case Op::GetField:
            case Op::SetField:
            case Op::AddField:
            case Op::FindMethod: copy.index = target_.addConstant(body_.constants[source.index]); break;
            case Op::Guard: copy.index = target_.addGuard(body_.guards[source.index]); break;
            case Op::GetCapture:
                if (source.args.empty()) copy.args = {call_.args[0]};
                break;
            default: break;
        }
        return copy;
    }

    Function& target_;
    const Function& body_;
    const Instruction& call_;
    const Register firstRegister_;
    const BlockId firstBlock_;
    const uint32_t inlinedCall_; // the ones inside of the body follow it
};

void replaceCall(Function& function, BlockId blockId, size_t position, const Function& body) {
    Block& block = function.blocks[blockId];
    const Instruction call = std::move(block.instructions[position]);
    const auto afterCall = block.instructions.begin() + static_cast<ptrdiff_t>(position) + 1;
    Block rest = {{std::make_move_iterator(afterCall), std::make_move_iterator(block.instructions.end())},
                  std::move(block.terminator), block.handler, block.errorRegister};
    block.instructions.resize(position);

    const auto firstCopied = static_cast<BlockId>(function.blocks.size());
    const auto afterBody = static_cast<BlockId>(firstCopied + body.blocks.size());
    const BodyCopy copy(function, body, call);
    copy.passArguments(block.instructions);
    block.terminator = {TerminatorKind::Jump, {}, firstCopied, 0, call.origin};
    std::ranges::move(copy.blocks(block, afterBody), std::back_inserter(function.blocks));
    function.blocks.push_back(std::move(rest));
}

}

void Inliner::run(Function& function) {
    const auto remember = [&] {
        if (!function.isTopLevel && sizeOf(function) <= MaxBodySize) bodies_.insert_or_assign(function.index, function);
    };
    bodies_.erase(function.index); // left from a REPL line that failed

    simplify(function);
    remember(); // in case it grows too much now, and because a recursive function is inlined into itself, too
    size_t room = MaxGrowth;
    while (inlineCalls(function, room)) simplify(function);

    if (function.isRecursive || callsItself(function)) {
        bodies_.erase(function.index); // elsewhere this would save only the first of many calls
    } else {
        remember();
    }
}

bool Inliner::inlineCalls(Function& function, size_t& room) const {
    std::vector<bool> isClosure(function.registerCount);
    for (const Block& block : function.blocks) {
        for (const Instruction& instruction : block.instructions) {
            if (instruction.op == Op::NewClosure) isClosure[instruction.dest] = true;
        }
    }
    // The top-level code of a file runs once. Outside of its loops it only helps to inline calls that pass or return
    // functions, because then it is known which functions those are.
    std::vector<bool> isRepeated = function.findLoopBlocks();
    if (!function.isTopLevel) isRepeated.assign(function.blocks.size(), true);
    const auto isWorthIt = [&](BlockId id, const Instruction& call, const Function& body) {
        return isRepeated[id] || createsClosure(body) ||
               std::any_of(call.args.begin() + 1, call.args.end(), [&](Register arg) { return isClosure[arg]; });
    };

    bool changed = false;
    for (BlockId id = 0; id < function.blocks.size(); id++) {
        for (size_t i = 0; i < function.blocks[id].instructions.size(); i++) {
            const Instruction& call = function.blocks[id].instructions[i];
            if (call.op != Op::Call) continue;
            const auto known = bodies_.find(call.index);
            if (known == bodies_.end() || !isAllowed(call, function)) continue;
            const Function& body = known->second;
            const size_t size = sizeOf(body);
            if (size > room || !isWorthIt(id, call, body)) continue;
            // As machine code, a loop gains more from running on its own than from saving the call.
            if (body.isNative && !function.isNative && hasLoop(body)) continue;

            room -= size;
            replaceCall(function, id, i, body);
            isRepeated.resize(function.blocks.size(), isRepeated[id]);
            isClosure.resize(function.registerCount);
            changed = true;
            break; // the rest of this block is a new block now
        }
    }
    return changed;
}

}
