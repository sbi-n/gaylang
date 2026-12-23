#pragma once

#include <array>
#include <cstddef>
#include <memory>
#include <new>
#include <vector>

namespace gay {

// The memory of all objects of a virtual machine. Programs create and drop small ones all the time, which is faster here
// than with malloc. A small block that was freed is only reused for blocks of about the same size.
class Pool {
public:
    Pool() = default;
    Pool(const Pool&) = delete;
    Pool& operator=(const Pool&) = delete;

    void* allocate(size_t size) {
        used_ += size;
        if (size > LargestBlock) return ::operator new(size);
        FreeBlock*& first = freeBlocks_[classOf(size)];
        if (!first) [[unlikely]] return allocateFromChunk(size);
        FreeBlock* block = first;
        first = block->next;
        return block;
    }

    // size must be the same as in allocate.
    void free(void* memory, size_t size) {
        used_ -= size;
        if (size > LargestBlock) {
            ::operator delete(memory);
            return;
        }
        FreeBlock*& first = freeBlocks_[classOf(size)];
        first = new (memory) FreeBlock{first};
    }

    // How much is in use
    size_t used() const { return used_; }

private:
    struct FreeBlock {
        FreeBlock* next;
    };

#if defined(__SANITIZE_ADDRESS__)
#define GAY_ADDRESS_SANITIZER
#elif defined(__has_feature)
#if __has_feature(address_sanitizer)
#define GAY_ADDRESS_SANITIZER
#endif
#endif
#ifdef GAY_ADDRESS_SANITIZER
    static constexpr size_t LargestBlock = 0; // so that the sanitizer sees every block
#else
    static constexpr size_t LargestBlock = 256;
#endif
    static constexpr size_t Alignment = 16;
    static constexpr size_t ChunkSize = 64 * 1024;

    static size_t classOf(size_t size) { return (size + Alignment - 1) / Alignment; }
    void* allocateFromChunk(size_t size);

    std::array<FreeBlock*, 256 / Alignment + 1> freeBlocks_{};
    std::vector<std::unique_ptr<std::byte[]>> chunks_;
    std::byte* chunk_ = nullptr; // the free part of the last one
    size_t chunkLeft_ = 0;
    size_t used_ = 0;
};

}
