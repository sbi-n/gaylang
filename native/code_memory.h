#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <utility>

namespace gay::native {

// Memory with machine code. It can be executed, and no longer be written.
class CodeMemory {
public:
    // Copies the code. Returns nullopt if the system does not allow it.
    static std::optional<CodeMemory> create(std::span<const uint8_t> code);
    ~CodeMemory();
    CodeMemory(CodeMemory&& other) noexcept
        : begin_(std::exchange(other.begin_, nullptr)), size_(std::exchange(other.size_, 0)) {}
    CodeMemory& operator=(CodeMemory&&) = delete;

    const void* at(size_t offset) const { return static_cast<const uint8_t*>(begin_) + offset; }

private:
    CodeMemory(void* begin, size_t size) : begin_(begin), size_(size) {}

    void* begin_;
    size_t size_;
};

}
