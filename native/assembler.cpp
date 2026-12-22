#include "native/assembler.h"

namespace gay::native {

std::unique_ptr<Assembler> createAssembler() {
#if defined(__aarch64__)
    return createArm64Assembler();
#elif defined(__x86_64__) && !defined(_WIN32) // Windows passes arguments in other registers
    // From 2008 on, every processor can do this.
    return __builtin_cpu_supports("sse4.1") ? createX64Assembler() : nullptr;
#else
    return nullptr;
#endif
}

Label Assembler::newLabel() {
    labels_.push_back(-1);
    return {static_cast<uint32_t>(labels_.size() - 1)};
}

void Assembler::bind(Label label) {
    labels_[label.number] = static_cast<int64_t>(code_.size());
}

Label Assembler::constant(uint64_t bits) {
    const auto [known, isNew] = constants_.try_emplace(bits);
    if (isNew) known->second = newLabel();
    return known->second;
}

bool Assembler::finish() {
    code_.resize((code_.size() + 7) / 8 * 8);
    for (const auto& [bits, label] : constants_) {
        bind(label);
        append(bits);
    }
    for (const Reference& reference : references_) {
        const int64_t distance = labels_[reference.label.number] - static_cast<int64_t>(reference.position);
        if (!resolve(reference, distance)) return false;
    }
    return true;
}

}
