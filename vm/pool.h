#pragma once

#include <array>
#include <cstddef>
#include <new>
#include <type_traits>
#include <vector>

namespace gay {

// Memory for small objects, which programs create and drop all the time. This is faster than malloc.
// A freed block is only reused for blocks of about the same size, and never goes back to the system.
class Pool {
public:
    static void* allocate(size_t size) {
        if (size > LargestBlock) return ::operator new(size);
        FreeBlock*& first = freeBlocks_[classOf(size)];
        if (!first) [[unlikely]] return allocateFromChunk(size);
        FreeBlock* block = first;
        first = block->next;
        return block;
    }

    // size must be the same as in allocate.
    static void free(void* memory, size_t size) {
        if (size > LargestBlock) {
            ::operator delete(memory);
            return;
        }
        FreeBlock*& first = freeBlocks_[classOf(size)];
        first = new (memory) FreeBlock{first};
    }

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
    static void* allocateFromChunk(size_t size);

    static inline std::array<FreeBlock*, 256 / Alignment + 1> freeBlocks_{};
    static inline std::byte* chunk_ = nullptr;
    static inline size_t chunkLeft_ = 0;
};

// Lets a std::vector take its memory from the pool.
template <typename T>
struct PoolAllocator {
    using value_type = T;

    PoolAllocator() = default;
    template <typename U>
    PoolAllocator(const PoolAllocator<U>&) {}

    T* allocate(size_t count) { return static_cast<T*>(Pool::allocate(count * sizeof(T))); }
    void deallocate(T* memory, size_t count) { Pool::free(memory, count * sizeof(T)); }
    bool operator==(const PoolAllocator&) const = default;
};

}

#if defined(GAY_ADDRESS_SANITIZER) && defined(_LIBCPP_VERSION)
// Machine code adds elements to vectors without telling the sanitizer, which would then complain about them.
template <typename T>
struct std::__asan_annotate_container_with_allocator<gay::PoolAllocator<T>> : std::false_type {};
#endif
