#include "vm/native_support.h"

#include "vm/perform.h"

#include <algorithm>
#include <new>

namespace gay {

using native::Outcome;

// Machine code cannot pass on exceptions, so the VM keeps them until it has returned.
struct NativeSupport {
    template <typename Run>
    static bool succeeds(ExecutionState& state, const Instruction* i, Run run) {
        VirtualMachine& vm = *state.vm;
        try {
            run(vm);
            return true;
        } catch (RuntimeError& error) {
            vm.nativeError_ = std::move(error);
        } catch (const std::bad_alloc&) {
            vm.nativeError_.emplace("Out of memory");
        }
        state.top->next = i + 1;
        return false;
    }

    template <Opcode Op>
    static Outcome perform(ExecutionState* state, const Instruction* i) noexcept {
        VirtualMachine::Activation here(*state->top);
        here.next = i + 1;
        if (!succeeds(*state, i, [&](VirtualMachine& vm) { vm.perform(Op, *i, here); })) return Outcome::Failed;
        return here.next == i + 1 ? Outcome::Done : Outcome::Jumped;
    }

    template <Opcode Op>
    static const void* call(ExecutionState* state, const Instruction* i) noexcept {
        const Frame* const caller = state->top;
        VirtualMachine::Activation here(*caller);
        here.next = i + 1;
        if (!succeeds(*state, i, [&](VirtualMachine& vm) { vm.perform(Op, *i, here); })) return nullptr;
        const VirtualMachine& vm = *state->vm;
        if (state->top == caller) {
            state->returned = caller->registers[i->a];
            return caller->native;
        }
        return state->top->native ? state->top->native : vm.native_->called();
    }

    static void prepareRegisters(ExecutionState* state) noexcept {
        const LoadedFunction& function = *state->top->closure->function;
        const auto parameters = static_cast<ptrdiff_t>(function.code->parameterCount);
        const auto& initial = function.initialRegisters;
        std::copy(initial.begin() + parameters, initial.end(), state->top->registers + parameters);
    }

    static void failDepth(ExecutionState* state) noexcept {
        state->top--;
        succeeds(*state, state->top->next - 1, [](VirtualMachine&) { VirtualMachine::failDepth(); });
    }

    template <size_t... Opcodes>
    static native::Helpers collect(std::index_sequence<Opcodes...>) {
        return {{perform<static_cast<Opcode>(Opcodes)>...},
                call<Opcode::Call>,
                call<Opcode::CallDynamic>,
                prepareRegisters,
                failDepth};
    }
};

const native::Helpers& nativeHelpers() {
    constexpr size_t OpcodeCount = std::tuple_size_v<decltype(native::Helpers::perform)>;
    static const native::Helpers helpers = NativeSupport::collect(std::make_index_sequence<OpcodeCount>());
    return helpers;
}

}
