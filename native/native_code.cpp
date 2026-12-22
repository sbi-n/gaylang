#include "native/native_code.h"

#include "native/assembler.h"
#include "native/function_compiler.h"
#include "native/layout.h"

#include <cstddef>

namespace gay::native {

namespace {

// Where the parts of SharedCode are in the code
struct SharedOffsets {
    size_t called;
    size_t returned;
    size_t failed;
};

// Exit enter(ExecutionState*, const void* where), and the ways back
SharedOffsets compileShared(Assembler& assembler) {
    const RegisterRoles& roles = assembler.roles();
    const auto [state, where] = roles.arguments;
    const Fp result = roles.freeDoubles[0];
    assembler.beginEntry();
    assembler.move(roles.state, state);
    assembler.load(roles.frame, {roles.state, offsetof(ExecutionState, top)});
    assembler.load(roles.values, {roles.frame, offsetof(Frame, registers)});
    assembler.load(roles.globals, {roles.state, offsetof(ExecutionState, globals)});
    assembler.load(result, {roles.state, offsetof(ExecutionState, returned)});
    assembler.jumpTo(where);

    const Label leave = assembler.newLabel();
    const Label called = assembler.newLabel();
    const Label returned = assembler.newLabel();
    const Label failed = assembler.newLabel();
    assembler.bind(called);
    assembler.set(roles.result, std::to_underlying(Exit::Called));
    assembler.jump(leave);
    assembler.bind(failed);
    assembler.set(roles.result, std::to_underlying(Exit::Failed));
    assembler.jump(leave);
    assembler.bind(returned);
    assembler.store(result, {roles.state, offsetof(ExecutionState, returned)});
    assembler.store(roles.frame, {roles.state, offsetof(ExecutionState, top)});
    assembler.set(roles.result, std::to_underlying(Exit::Returned));
    assembler.bind(leave);
    assembler.endEntry();
    assembler.finish();
    return {assembler.offsetOf(called), assembler.offsetOf(returned), assembler.offsetOf(failed)};
}

}

std::unique_ptr<NativeCode> NativeCode::create(const Helpers& helpers) {
    const std::unique_ptr<Assembler> assembler = createAssembler();
    const std::optional<Layout> layout = Layout::find();
    if (!assembler || !layout) return nullptr;
    const SharedOffsets offsets = compileShared(*assembler);
    std::optional<CodeMemory> memory = CodeMemory::create(assembler->code());
    if (!memory) return nullptr;

    std::unique_ptr<NativeCode> native(new NativeCode(helpers, *layout));
    native->shared_ = {memory->at(0), memory->at(offsets.called), memory->at(offsets.returned), memory->at(offsets.failed)};
    native->memory_.push_back(std::move(*memory));
    return native;
}

void NativeCode::compile(std::span<LoadedFunction* const> functions) {
    struct Compiled {
        LoadedFunction* function;
        FunctionCompiler::Result result;
        size_t start; // in the code of all functions
    };
    std::vector<Compiled> compiled;
    std::vector<uint8_t> code;
    constexpr size_t Alignment = 64; // the size of a cache line on most processors
    for (LoadedFunction* function : functions) {
        std::optional<FunctionCompiler::Result> result = FunctionCompiler(*function, helpers_, shared_, layout_).run();
        if (!result) continue;
        code.resize((code.size() + Alignment - 1) / Alignment * Alignment);
        const size_t start = code.size();
        code.insert(code.end(), result->code.begin(), result->code.end());
        compiled.push_back({function, std::move(*result), start});
    }
    if (compiled.empty()) return;
    std::optional<CodeMemory> memory = CodeMemory::create(code);
    if (!memory) return;
    for (const auto& [function, result, start] : compiled) {
        function->nativeEntry = memory->at(start);
        function->nativeBody = memory->at(start + result.body);
        for (const size_t handler : result.handlers) function->nativeHandlers.push_back(memory->at(start + handler));
    }
    memory_.push_back(std::move(*memory));
}

Exit NativeCode::enter(ExecutionState& state) const {
    const auto enter = reinterpret_cast<Exit (*)(ExecutionState*, const void*)>(const_cast<void*>(shared_.enter));
    return enter(&state, state.top->native);
}

}
