#include "vm/object.h"

#include "support/utf8.h"

#include <algorithm>

namespace gay {

namespace {

constexpr size_t LandmarkDistance = 32;

}

size_t String::length() {
    if (!length_) length_ = utf8::countCharacters(text);
    return *length_;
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

String* String::append(std::string_view more) const {
    const size_t size = text.size() + more.size();
    String* result = nullptr;
    if (size < SmallestShared) {
        std::string joined;
        joined.reserve(size);
        joined.append(text).append(more);
        result = new String(std::move(joined));
    } else {
        // If something else was already added to this string, the room behind it is taken.
        const bool endsBuffer = shared_ && shared_->size() == text.size();
        std::shared_ptr<std::string> buffer = shared_;
        if (!endsBuffer || size > shared_->capacity()) {
            buffer = std::make_shared<std::string>();
            buffer->reserve(shared_ ? size * 2 : size); // strings that already grew will probably grow again
            buffer->append(text);
        }
        buffer->append(more);
        result = new String(std::move(buffer));
    }
    // Counting again would take a pass over the whole text. A continuation byte could complete a character of this one.
    const bool startsCharacter = !more.empty() && (static_cast<unsigned char>(more.front()) & 0xC0) != 0x80;
    if (length_ && startsCharacter) result->length_ = *length_ + utf8::countCharacters(more);
    return result;
}

size_t String::byteSize() const {
    const size_t shared = shared_ ? shared_->capacity() / static_cast<size_t>(shared_.use_count()) : 0;
    return sizeof(String) + own_.capacity() + shared;
}

}
