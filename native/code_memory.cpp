#include "native/code_memory.h"

#include <cstring>

#ifdef __APPLE__
#include <TargetConditionals.h>
#endif
// The other systems of Apple do not allow programs to make machine code.
#if TARGET_OS_OSX || defined(__unix__)
#define GAY_HAS_CODE_MEMORY
#include <sys/mman.h>
#endif
#if TARGET_OS_OSX
#include <pthread.h>
#endif

namespace gay::native {

#ifdef GAY_HAS_CODE_MEMORY

namespace {

#if TARGET_OS_OSX

// macOS ends a program that is signed for distribution if it executes any other memory than this. A thread can either
// write or execute it.
void* allocate(size_t size) {
    return mmap(nullptr, size, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANON | MAP_JIT, -1, 0);
}
bool fill(void* memory, std::span<const uint8_t> code) {
    pthread_jit_write_protect_np(false);
    std::memcpy(memory, code.data(), code.size());
    pthread_jit_write_protect_np(true);
    return true;
}

#else

void* allocate(size_t size) {
    return mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
}
bool fill(void* memory, std::span<const uint8_t> code) {
    std::memcpy(memory, code.data(), code.size());
    return mprotect(memory, code.size(), PROT_READ | PROT_EXEC) == 0;
}

#endif

}

std::optional<CodeMemory> CodeMemory::create(std::span<const uint8_t> code) {
    void* const begin = allocate(code.size());
    if (begin == MAP_FAILED) return std::nullopt;
    CodeMemory memory(begin, code.size());
    if (!fill(begin, code)) return std::nullopt;
    // The processor may still have the old content.
    __builtin___clear_cache(static_cast<char*>(begin), static_cast<char*>(begin) + code.size());
    return memory;
}

CodeMemory::~CodeMemory() {
    if (begin_) munmap(begin_, size_);
}

#else

std::optional<CodeMemory> CodeMemory::create(std::span<const uint8_t>) {
    return std::nullopt;
}

CodeMemory::~CodeMemory() = default;

#endif

}
