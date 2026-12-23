#include "vm/object.h"

#include "support/utf8.h"

#include <algorithm>
#include <new>

namespace gay {

namespace {

constexpr size_t LandmarkDistance = 32;

// Whole words, which can be compared and hashed at once
size_t roomFor(size_t textSize) {
    return (textSize + sizeof(uint64_t) - 1) / sizeof(uint64_t) * sizeof(uint64_t);
}

}

String* String::create(Pool& pool, std::string_view first, std::string_view second) {
    const size_t size = first.size() + second.size();
    const size_t room = roomFor(size);
    void* const memory = pool.allocate(sizeof(String) + room);
    char* const text = static_cast<char*>(memory) + sizeof(String);
    if (room > 0) std::memset(text + room - sizeof(uint64_t), 0, sizeof(uint64_t));
    std::memcpy(text, first.data(), first.size());
    if (!second.empty()) std::memcpy(text + first.size(), second.data(), second.size());
    return ::new (memory) String({text, size}, nullptr);
}

void String::destroy(Pool& pool, String* string) {
    const size_t size = sizeof(String) + (string->shared_ ? 0 : roomFor(string->text.size()));
    SharedText* const shared = string->shared_;
    string->~String();
    pool.free(string, size);
    if (shared && --shared->users == 0) pool.free(shared, sizeof(SharedText) + shared->capacity);
}

uint64_t String::computeHash() const {
    uint64_t hash = text.size();
    for (size_t i = 0; i < text.size(); i += sizeof(uint64_t)) {
        uint64_t word = 0;
        std::memcpy(&word, text.data() + i, std::min(sizeof word, text.size() - i));
        hash = (hash ^ word) * 0x9E3779B97F4A7C15;
        hash ^= hash >> 32;
    }
    return hash == 0 ? 1 : hash;
}

size_t String::length() {
    if (length_ == Unknown) length_ = static_cast<uint32_t>(utf8::countCharacters(text));
    return length_;
}

const std::vector<uint32_t>& String::landmarks() {
    if (landmarks_) return *landmarks_;
    landmarks_ = std::make_unique<std::vector<uint32_t>>();
    size_t offset = 0;
    for (size_t i = 0; offset < text.size(); i++) {
        if (i % LandmarkDistance == 0) landmarks_->push_back(static_cast<uint32_t>(offset));
        offset += utf8::decode(text, offset).length;
    }
    return *landmarks_;
}

size_t String::offsetOf(size_t character) {
    if (isAscii()) return character;
    if (character >= length()) return text.size();
    size_t offset = landmarks()[character / LandmarkDistance];
    for (size_t i = 0; i < character % LandmarkDistance; i++) offset += utf8::decode(text, offset).length;
    return offset;
}

size_t String::characterAt(size_t offset) {
    if (isAscii()) return offset;
    const std::vector<uint32_t>& known = landmarks();
    const auto next = std::ranges::upper_bound(known, offset);
    if (next == known.begin()) return 0;
    size_t character = static_cast<size_t>(next - known.begin() - 1) * LandmarkDistance;
    for (size_t place = *(next - 1); place < offset; place += utf8::decode(text, place).length) character++;
    return character;
}

String* String::append(Pool& pool, std::string_view more) const {
    const size_t size = text.size() + more.size();
    String* result = nullptr;
    if (size < SmallestShared) {
        result = create(pool, text, more);
    } else {
        // If something else was already added to this string, the room behind it is taken.
        const bool endsText = shared_ && shared_->size == text.size();
        SharedText* shared = shared_;
        if (!endsText || size > shared_->capacity) {
            const size_t capacity = shared_ ? size * 2 : size; // strings that already grew will probably grow again
            shared = ::new (pool.allocate(sizeof(SharedText) + capacity)) SharedText{0, text.size(), capacity};
            std::memcpy(shared->begin(), text.data(), text.size());
        }
        std::memcpy(shared->begin() + shared->size, more.data(), more.size());
        shared->size = size;
        shared->users++;
        result = ::new (pool.allocate(sizeof(String))) String({shared->begin(), size}, shared);
    }
    // Counting again would take a pass over the whole text. A continuation byte could complete a character of this one.
    const bool startsCharacter = !more.empty() && (static_cast<unsigned char>(more.front()) & 0xC0) != 0x80;
    if (length_ != Unknown && startsCharacter) result->length_ = length_ + static_cast<uint32_t>(utf8::countCharacters(more));
    return result;
}

Closure* Closure::create(Pool& pool, const LoadedFunction* function, size_t captureCount) {
    return ::new (pool.allocate(sizeof(Closure) + captureCount * sizeof(Value))) Closure(function, captureCount);
}

void Closure::destroy(Pool& pool, Closure* closure) {
    pool.free(closure, sizeof(Closure) + closure->captureCount * sizeof(Value));
}

Buffer* Buffer::create(Pool& pool, size_t size) {
    auto* buffer = ::new (pool.allocate(sizeof(Buffer) + size)) Buffer(size);
    std::memset(buffer->begin(), 0, size);
    return buffer;
}

void Buffer::destroy(Pool& pool, Buffer* buffer) {
    pool.free(buffer, sizeof(Buffer) + buffer->size);
}

}
