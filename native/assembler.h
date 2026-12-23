#pragma once

#include "vm/value.h"

#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <unordered_map>
#include <vector>

namespace gay::native {

// A register for integers, addresses and values
struct Gp {
    uint8_t number;
    bool operator==(const Gp&) const = default;
};

// A register for doubles. It can also hold any other value, as its bits.
struct Fp {
    uint8_t number;
    bool operator==(const Fp&) const = default;
};

struct Address {
    Gp base;
    int32_t offset;
};

// A place in the code that jumps can go to, also before it is known
struct Label {
    uint32_t number;
};

// The outcome of comparing two doubles. Comparing with NaN is Unordered, and then only the conditions with Not are true.
enum class Comparison { Equal, NotEqual, Less, NotLess, LessEqual, NotLessEqual, Unordered };

// What the registers of a processor are used for
struct RegisterRoles {
    // These always have the same meaning, and survive calls to C++.
    Gp state;   // the ExecutionState
    Gp frame;   // the top Frame
    Gp values;  // the registers of the running function
    Gp globals;
    Gp null;    // 보추

    // Free to use. A call to C++ destroys them.
    std::array<Gp, 6> free;
    std::array<Fp, 3> freeDoubles;

    // How C++ functions get two arguments and return a result. These are also free, or among the free ones.
    std::array<Gp, 2> arguments;
    Gp result;
    // Tells a function that is called how many arguments it got
    Gp argumentCount;

    // Hold the registers of the running function that are used the most. Only the first ones survive calls to C++.
    std::vector<Fp> homes;
    size_t savedHomes;
};

// Writes machine code. This interface hides the differences between the processors, so everything else is the same for all.
// The first operand is where the result goes, and it can be the same register as another operand.
class Assembler {
public:
    virtual ~Assembler() = default;

    virtual const RegisterRoles& roles() const = 0;

    // ─── Moving values ───

    virtual void move(Gp to, Gp from) = 0;
    virtual void move(Fp to, Fp from) = 0;
    virtual void set(Gp to, uint64_t bits) = 0;
    virtual void set(Fp to, uint64_t bits) = 0;
    void set(Gp to, Value value) { set(to, std::bit_cast<uint64_t>(value)); }
    void set(Fp to, Value value) { set(to, std::bit_cast<uint64_t>(value)); }
    void setAddress(Gp to, const void* address) { set(to, reinterpret_cast<uintptr_t>(address)); }
    virtual void load(Gp to, Address from) = 0;
    virtual void load(Fp to, Address from) = 0;
    virtual void load32(Gp to, Address from) = 0;
    virtual void load8(Gp to, Address from) = 0;
    virtual void loadPair(Gp first, Gp second, Address from) = 0;
    virtual void store(Gp from, Address to) = 0;
    virtual void store(Fp from, Address to) = 0;
    virtual void storePair(Gp first, Gp second, Address to) = 0;
    // The value number index after an address
    virtual void loadElement(Gp to, Gp base, Gp index) = 0;
    virtual void loadElement(Fp to, Gp base, Gp index) = 0;
    virtual void storeElement(Gp from, Gp base, Gp index) = 0;
    virtual void storeElement(Fp from, Gp base, Gp index) = 0;

    // ─── Integers ───

    virtual void add(Gp to, Gp left, int32_t right) = 0;
    virtual void add(Gp to, Gp left, Gp right) = 0;
    virtual void subtract(Gp to, Gp left, Gp right) = 0;
    virtual void combine(Gp to, Gp left, Gp right) = 0; // bitwise or
    virtual void shiftLeft(Gp to, Gp from, int count) = 0;
    virtual void shiftRight(Gp to, Gp from, int count) = 0;
    virtual void lowBits(Gp to, Gp from, int count) = 0;
    // The remainder of two numbers from 1 to 2^63 - 1
    virtual void remainder(Gp to, Gp left, Gp right) = 0;

    // ─── Doubles ───

    virtual void add(Fp to, Fp left, Fp right) = 0;
    virtual void subtract(Fp to, Fp left, Fp right) = 0;
    virtual void multiply(Fp to, Fp left, Fp right) = 0;
    virtual void divide(Fp to, Fp left, Fp right) = 0;
    virtual void negate(Fp to, Fp from) = 0;
    virtual void absolute(Fp to, Fp from) = 0;
    virtual void squareRoot(Fp to, Fp from) = 0;
    virtual void floor(Fp to, Fp from) = 0;
    virtual void ceiling(Fp to, Fp from) = 0;
    virtual void truncate(Fp to, Fp from) = 0;
    // The second number if it is less or greater, and otherwise the first one. None of them is NaN.
    virtual void minimum(Fp to, Fp first, Fp second) = 0;
    virtual void maximum(Fp to, Fp first, Fp second) = 0;
    virtual void toDouble(Fp to, Gp from) = 0; // from an integer with a sign
    // Goes to otherwise if it is not a whole number that fits. A negative one either does so too, or becomes a huge one
    // without a sign. A number that is too large can also become a huge one. -0 becomes 0.
    virtual void toInteger(Gp to, Fp from, Label otherwise) = 0;
    // Must be followed by the instructions that use the outcome.
    virtual void compare(Fp left, Fp right) = 0;
    virtual void jumpIf(Comparison comparison, Label target) = 0;
    virtual void setBooleanIf(Gp to, Comparison comparison) = 0; // the value 찐 or 구라

    // ─── Values ───

    // The address of the object in a value. Goes to otherwise if the value has another type.
    virtual void unbox(Gp to, Gp value, ValueType type, Label otherwise) = 0;
    // The same for a value that certainly has the type
    virtual void unbox(Gp to, Gp value, ValueType type) = 0;
    virtual void jumpIfTrue(Gp value, Label target) = 0; // anything but 구라 and 보추
    virtual void jumpIfFalse(Gp value, Label target) = 0;
    virtual void setBooleanIfFalse(Gp to, Gp value) = 0;
    virtual void setBooleanIfEqual(Gp to, Gp left, Gp right) = 0;

    // ─── Jumps and calls ───

    Label newLabel();
    void bind(Label label);
    virtual void jump(Label target) = 0;
    virtual void jumpTo(Gp address) = 0;
    virtual void jumpIfEqual(Gp left, Gp right, Label target) = 0;
    virtual void jumpIfNotEqual(Gp left, Gp right, Label target) = 0;
    virtual void jumpIfEqual(Gp left, uint16_t right, Label target) = 0;
    virtual void jumpIfNotEqual(Gp left, uint16_t right, Label target) = 0;
    virtual void jumpIfBelow(Gp left, Gp right, Label target) = 0; // without a sign
    virtual void jumpIfNotBelow(Gp left, Gp right, Label target) = 0;
    virtual void jumpIfBelow(Gp left, uint16_t right, Label target) = 0;
    virtual void addressOf(Gp to, Label label) = 0;
    virtual void callCpp(const void* function) = 0;

    // The frame of one C++ function around all native code. begin leaves the two arguments of it where they are and sets
    // the registers that always have the same meaning, except those that depend on the first argument.
    virtual void beginEntry() = 0;
    virtual void endEntry() = 0;

    // ─── The result ───

    // Fills in the jumps and adds the constants. Returns false if a jump is too far for the processor.
    bool finish();
    const std::vector<uint8_t>& code() const { return code_; }
    size_t offsetOf(Label label) const { return static_cast<size_t>(labels_[label.number]); }

protected:
    // A place in the code that depends on where a label is
    struct Reference {
        size_t position;
        Label label;
        int kind; // means something else on every processor
    };

    // Changes the instruction at a reference. Returns false if the distance is too large.
    virtual bool resolve(const Reference& reference, int64_t distance) = 0;
    // A label for 8 bytes with these bits, which come after the code
    Label constant(uint64_t bits);
    void refer(Label label, int kind) { references_.push_back({code_.size(), label, kind}); }
    template <typename T>
    void append(T bytes) {
        for (size_t i = 0; i < sizeof(T); i++) code_.push_back(static_cast<uint8_t>(bytes >> 8 * i));
    }

    std::vector<uint8_t> code_;

private:
    std::vector<int64_t> labels_; // the offset in the code, or -1
    std::vector<Reference> references_;
    std::unordered_map<uint64_t, Label> constants_;
};

// For the processor that this program runs on. Returns nullptr if there is none.
std::unique_ptr<Assembler> createAssembler();
std::unique_ptr<Assembler> createArm64Assembler();
std::unique_ptr<Assembler> createX64Assembler();

}
