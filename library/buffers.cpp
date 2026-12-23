// 버퍼, which does the same as buffer in Luau

#include "library/helpers.h"

#include <bit>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <type_traits>

namespace gay {

namespace {

// ─── Bytes ─────────────────────────────────────────────────

// Up to 8 bytes as one number. The lowest byte comes first, on every processor.
uint64_t load(const std::byte* from, size_t size) {
    uint64_t bits = 0;
    for (size_t i = 0; i < size; i++) bits |= std::to_integer<uint64_t>(from[i]) << 8 * i;
    return bits;
}

void store(std::byte* to, size_t size, uint64_t bits) {
    for (size_t i = 0; i < size; i++) to[i] = static_cast<std::byte>(bits >> 8 * i);
}

[[noreturn]] void failOutside(const Arguments& arguments, size_t size, const char* unit, size_t position,
                              const char* what, size_t end) {
    throw RuntimeError("`" + arguments.callee().name + "` needs " + std::to_string(size) + " " + unit +
                       (size == 1 ? "" : "s") + " at " + std::to_string(position) + ", but the " + what +
                       " has only " + std::to_string(end));
}

// A buffer that is an argument, and a position in it
class Place {
public:
    Place(const Arguments& arguments, size_t i, size_t position, const char* what = "buffer")
        : arguments_(arguments), buffer_(arguments.buffer(i)), position_(position), what_(what) {}

    // How many bytes follow
    size_t rest() const { return position_ < buffer_.size ? buffer_.size - position_ : 0; }

    // Where they start, if there are that many
    std::byte* bytes(size_t size) const {
        if (position_ > buffer_.size || size > rest()) [[unlikely]] {
            failOutside(arguments_, size, "byte", position_, what_, buffer_.size);
        }
        return buffer_.begin() + position_;
    }

private:
    const Arguments& arguments_;
    Buffer& buffer_;
    size_t position_;
    const char* what_;
};

// ─── Creation ──────────────────────────────────────────────

Value create(VirtualMachine& vm, const Arguments& arguments) {
    const size_t size = arguments.count(0);
    if (size > Buffer::MaxSize) arguments.fail(0, "at most " + std::to_string(Buffer::MaxSize) + " bytes");
    return {ValueType::Buffer, vm.heap().newBuffer(size)};
}

Value fromString(VirtualMachine& vm, const Arguments& arguments) {
    const std::string_view text = arguments.string(0).text;
    Buffer* const buffer = vm.heap().newBuffer(text.size());
    std::memcpy(buffer->begin(), text.data(), text.size());
    return {ValueType::Buffer, buffer};
}

// ─── Numbers ───────────────────────────────────────────────

// There are many NaN, and some of them would look like another value.
double withUsualNaN(double number) {
    return number == number ? number : std::numeric_limits<double>::quiet_NaN();
}

template <std::floating_point T>
using BitsOf = std::conditional_t<sizeof(T) == sizeof(uint32_t), uint32_t, uint64_t>;

template <typename T>
Value read(VirtualMachine&, const Arguments& arguments) {
    const uint64_t bits = load(Place(arguments, 0, arguments.count(1)).bytes(sizeof(T)), sizeof(T));
    if constexpr (std::floating_point<T>) {
        return Value(withUsualNaN(std::bit_cast<T>(static_cast<BitsOf<T>>(bits))));
    } else {
        return Value(static_cast<double>(static_cast<T>(bits)));
    }
}

// Only the lowest bits of a whole number are kept, if there is no place for all.
template <typename T>
Value write(VirtualMachine&, const Arguments& arguments) {
    std::byte* const to = Place(arguments, 0, arguments.count(1)).bytes(sizeof(T));
    const double number = arguments.number(2);
    if constexpr (std::floating_point<T>) {
        store(to, sizeof(T), std::bit_cast<BitsOf<T>>(static_cast<T>(withUsualNaN(number))));
    } else {
        store(to, sizeof(T), toBits(number));
    }
    return {};
}

// ─── Text ──────────────────────────────────────────────────

Value textOf(VirtualMachine& vm, const std::byte* begin, size_t size) {
    vm.requireStringSize(size);
    return vm.heap().newString({reinterpret_cast<const char*>(begin), size});
}

Value toString(VirtualMachine& vm, const Arguments& arguments) {
    const Buffer& buffer = arguments.buffer(0);
    return textOf(vm, buffer.begin(), buffer.size);
}

Value readString(VirtualMachine& vm, const Arguments& arguments) {
    const size_t size = arguments.count(2);
    return textOf(vm, Place(arguments, 0, arguments.count(1)).bytes(size), size);
}

Value writeString(VirtualMachine&, const Arguments& arguments) {
    const std::string_view text = arguments.string(2).text;
    const size_t size = arguments.has(3) ? arguments.count(3) : text.size();
    if (size > text.size()) arguments.fail(3, "at most the " + std::to_string(text.size()) + " bytes of the string");
    std::memcpy(Place(arguments, 0, arguments.count(1)).bytes(size), text.data(), size);
    return {};
}

// ─── Bits ──────────────────────────────────────────────────

// Up to 32 bits next to each other. The lowest bit of a byte comes first.
class BitField {
public:
    explicit BitField(const Arguments& arguments) {
        constexpr size_t MaxCount = 32;
        const Buffer& buffer = arguments.buffer(0);
        const size_t position = arguments.count(1);
        const size_t count = arguments.count(2);
        if (count > MaxCount) arguments.fail(2, "a number from 0 to " + std::to_string(MaxCount));
        const size_t end = buffer.size * 8;
        if (position > end || count > end - position) failOutside(arguments, count, "bit", position, "buffer", end);
        firstByte_ = position / 8;
        shift_ = position % 8;
        size_ = (shift_ + count + 7) / 8;
        mask_ = (uint64_t{1} << count) - 1;
    }

    uint64_t read(const Buffer& buffer) const { return load(buffer.begin() + firstByte_, size_) >> shift_ & mask_; }
    void write(Buffer& buffer, uint64_t bits) const {
        std::byte* const bytes = buffer.begin() + firstByte_;
        const uint64_t others = load(bytes, size_) & ~(mask_ << shift_);
        store(bytes, size_, others | (bits & mask_) << shift_);
    }

private:
    size_t firstByte_;
    size_t size_; // how many bytes have some of the bits
    size_t shift_;
    uint64_t mask_;
};

Value readBits(VirtualMachine&, const Arguments& arguments) {
    return toValue(BitField(arguments).read(arguments.buffer(0)));
}

Value writeBits(VirtualMachine&, const Arguments& arguments) {
    BitField(arguments).write(arguments.buffer(0), toBits(arguments.number(3)));
    return {};
}

// ─── Many bytes at once ────────────────────────────────────

// The two parts can overlap.
Value copy(VirtualMachine&, const Arguments& arguments) {
    const Place target(arguments, 0, arguments.count(1), "target");
    const Place source(arguments, 2, arguments.has(3) ? arguments.count(3) : 0, "source");
    const size_t size = arguments.has(4) ? arguments.count(4) : source.rest();
    const std::byte* const from = source.bytes(size);
    std::memmove(target.bytes(size), from, size);
    return {};
}

Value fill(VirtualMachine&, const Arguments& arguments) {
    const Place place(arguments, 0, arguments.count(1));
    const auto byte = static_cast<uint8_t>(toBits(arguments.number(2)));
    const size_t size = arguments.has(3) ? arguments.count(3) : place.rest();
    std::memset(place.bytes(size), byte, size);
    return {};
}

constexpr const char* Read = "(버퍼: 게이버퍼, 위치: 게이숫자) => 게이숫자";
constexpr const char* Write = "(버퍼: 게이버퍼, 위치: 게이숫자, 값: 게이숫자) => 보추";

constexpr BuiltinDefinition Members[] = {
    {"만들기", "(크기: 게이숫자) => 게이버퍼", create},
    {"문자열에서", "(글: 게이문자열) => 게이버퍼", fromString},
    {"문자열로", "(버퍼: 게이버퍼) => 게이문자열", toString},

    {"i8읽기", Read, read<int8_t>},
    {"u8읽기", Read, read<uint8_t>},
    {"i16읽기", Read, read<int16_t>},
    {"u16읽기", Read, read<uint16_t>},
    {"i32읽기", Read, read<int32_t>},
    {"u32읽기", Read, read<uint32_t>},
    {"f32읽기", Read, read<float>},
    {"f64읽기", Read, read<double>},

    {"i8쓰기", Write, write<int8_t>},
    {"u8쓰기", Write, write<uint8_t>},
    {"i16쓰기", Write, write<int16_t>},
    {"u16쓰기", Write, write<uint16_t>},
    {"i32쓰기", Write, write<int32_t>},
    {"u32쓰기", Write, write<uint32_t>},
    {"f32쓰기", Write, write<float>},
    {"f64쓰기", Write, write<double>},

    {"문자열읽기", "(버퍼: 게이버퍼, 위치: 게이숫자, 크기: 게이숫자) => 게이문자열", readString},
    {"문자열쓰기", "(버퍼: 게이버퍼, 위치: 게이숫자, 글: 게이문자열, 크기?: 게이숫자) => 보추", writeString},
    {"비트읽기", "(버퍼: 게이버퍼, 위치: 게이숫자, 개수: 게이숫자) => 게이숫자", readBits},
    {"비트쓰기", "(버퍼: 게이버퍼, 위치: 게이숫자, 개수: 게이숫자, 값: 게이숫자) => 보추", writeBits},

    {"복사", "(대상: 게이버퍼, 대상위치: 게이숫자, 원본: 게이버퍼, 원본위치?: 게이숫자, 크기?: 게이숫자) => 보추", copy},
    {"채우기", "(버퍼: 게이버퍼, 위치: 게이숫자, 값: 게이숫자, 크기?: 게이숫자) => 보추", fill},
};

}

extern const std::span<const BuiltinDefinition> BufferLibrary = Members;

}
