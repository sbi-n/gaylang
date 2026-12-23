#pragma once

#include <cstdint>

namespace gay {

// The instructions of a register machine. a and b are register numbers; the meaning of c depends on the opcode.
// d is a larger number that takes the place of b and c. "list d" is a list of operands that starts at operands[d].
enum class Opcode : uint8_t {
    LoadNull,     // a = 보추
    LoadBoolean,  // a = d != 0
    LoadConstant, // a = constants[d]. Frequently used constants are already in registers, see pinnedConstants.
    Move,         // a = b

    GetGlobal,    // a = globals[d]
    SetGlobal,    // globals[d] = a
    GetCapture,   // a = captures[d]
    GetCaptureOf, // a = captures[c] of the closure b
    NewBox,       // a = box(b)
    GetBox,       // a = the content of b
    SetBox,       // the content of a = b
    NewClosure,   // a = closure, list d: function index, count, captured values...

    Add,         // a = b + c
    Subtract,
    Multiply,
    Divide,
    FloorDivide,
    Modulo,
    Power,
    Minimum,     // a = c if that is less than b, and otherwise b
    Maximum,
    Negate,      // a = -b
    Math,        // a = the builtin function globals[c] of the number b
    Not,         // a = !b
    Equal,       // a = b == c
    Less,
    LessEqual,
    Concat,      // a = joined string, list d: count, values...
    Length,      // a = len(b)

    NewTable,    // a = {}, with room for b fields and c elements of a list
    AppendItems, // append to table a, list d: first index, count, values...
    GetField,    // a = b.constants[c]
    SetField,    // a.constants[c] = b
    AddField,    // SetField for a table that was just created and does not have the field yet
    GetIndex,    // a = b[c]
    SetIndex,    // a[c] = b

    NextCursor,  // a = the position after c in table b, or 보추 at the end
    CursorKey,   // a = the key at position c of table b
    CursorValue, // a = the value at position c of table b

    // GetField, SetField, GetIndex and SetIndex only see an object if it is an `아무거나`, so then they check everything.
    NewObject,  // a = object of the 게익체 d, whose fields are all 보추
    GetSlot,    // a = field number c of object b
    SetSlot,    // field number c of object a = b
    GetMethod,  // a = method number c of object b
    GetMember,  // a = b[c]. b can be an object or a table, and the compiler knows that it has this member.
    SetMember,  // a[c] = b, for the same kind of a
    FindMethod, // a = b.constants[c], which is about to be called as a method of an `아무거나`
    IsInstance, // a = whether b is an object of the 게익체 c

    Call,         // a = call, list d: function, count, arguments...
    CallDynamic,  // Call that also checks the argument types
    Guard,        // error if a does not match guards[d]
    RequireValue, // error if a is 보추
    CheckStop,    // error if the program around the VM wants an end. Every loop has one, if that can happen.

    Jump, // skip d instructions, counted from the next one
    JumpIfTrue,
    JumpIfFalse,
    JumpIfEqual, // skip c instructions if a == b. Only here, c can be negative.
    JumpIfNotEqual,
    JumpIfLess,
    JumpIfNotLess,
    JumpIfLessEqual,
    JumpIfNotLessEqual,

    Return,  // return a
    Error,   // fail with the error a
    Rethrow, // throw the error a that was put off for a `결국`
};

struct Instruction {
    Opcode opcode;
    uint16_t a = 0;
    uint16_t b = 0;
    uint16_t c = 0;

    int32_t d() const { return static_cast<int32_t>(static_cast<uint32_t>(c) << 16 | b); }
    void setD(int32_t d) {
        b = static_cast<uint16_t>(d);
        c = static_cast<uint16_t>(static_cast<uint32_t>(d) >> 16);
    }
    int16_t signedC() const { return static_cast<int16_t>(c); }
};
static_assert(sizeof(Instruction) == 8);

const char* nameOf(Opcode opcode);
// Whether it is a jump that uses a and b, so that the distance has to fit into c
constexpr bool comparesRegisters(Opcode opcode) {
    return opcode >= Opcode::JumpIfEqual && opcode <= Opcode::JumpIfNotLessEqual;
}

}
