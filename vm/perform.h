#pragma once

#include "support/numeric.h"
#include "vm/type_guard.h"
#include "vm/vm.h"

#include <algorithm>
#include <cmath>
#include <functional>
#include <span>
#include <utility>

// What every instruction does. The interpreter runs this, and machine code calls it for the rare cases.
namespace gay {

inline void VirtualMachine::pushFrame(Closure* closure, Value* registers, uint16_t result) {
    const LoadedFunction& function = *closure->function;
    const size_t size = function.initialRegisters.size();
    const Value* const end = state_.stackEnd.load(std::memory_order_relaxed);
    if (state_.top == state_.lastFrame || registers + size > end) [[unlikely]] failCall();
    const Value* initial = function.initialRegisters.data();
    for (size_t i = 0; i < size; i += RegisterBlock) {
        const Value first = initial[i];
        const Value second = initial[i + 1];
        const Value third = initial[i + 2];
        const Value fourth = initial[i + 3];
        registers[i] = first;
        registers[i + 1] = second;
        registers[i + 2] = third;
        registers[i + 3] = fourth;
    }
    *++state_.top = {closure, registers, function.code->instructions.data(), function.nativeBody, result};
}

inline VirtualMachine::Activation::Activation(const Frame& frame) : next(frame.next), registers(frame.registers) {
    const LoadedFunction& function = *frame.closure->function;
    code = function.code;
    constants = function.constants.data();
    fieldHints = function.fieldHints.data();
}

#ifdef _MSC_VER
[[msvc::forceinline]]
#else
[[gnu::always_inline]]
#endif
inline bool VirtualMachine::perform(Opcode op, const Instruction& i, Activation& here) {
    Value* const r = here.registers;
    const Value* const constants = here.constants;
    uint32_t* const fieldHints = here.fieldHints;
    const auto arithmetic = [&](const char* symbol, auto compute) {
        const Value left = r[i.b];
        const Value right = r[i.c];
        if (!left.isNumber() || !right.isNumber()) [[unlikely]] failArithmetic(left, right, symbol);
        r[i.a] = Value(compute(left.number(), right.number()));
    };

    switch (op) {
        case Opcode::LoadNull: r[i.a] = Value(); break;
        case Opcode::LoadBoolean: r[i.a] = Value(i.d() != 0); break;
        case Opcode::LoadConstant: r[i.a] = constants[i.d()]; break;
        case Opcode::Move: r[i.a] = r[i.b]; break;

        case Opcode::GetGlobal: r[i.a] = globals_[i.d()]; break;
        case Opcode::SetGlobal: globals_[i.d()] = r[i.a]; break;
        case Opcode::GetCapture: r[i.a] = state_.top->closure->captures()[i.d()]; break;
        case Opcode::GetCaptureOf: r[i.a] = static_cast<Closure*>(r[i.b].object())->captures()[i.c]; break;
        case Opcode::NewBox:
            r[i.a] = Value(ValueType::Box, heap_.newBox(r[i.b]));
            collectIfNeeded();
            break;
        case Opcode::GetBox: r[i.a] = static_cast<Box*>(r[i.b].object())->value; break;
        case Opcode::SetBox: static_cast<Box*>(r[i.a].object())->value = r[i.b]; break;
        case Opcode::NewClosure: {
            const uint32_t* list = &here.code->operands[i.d()];
            Closure* closure = heap_.newClosure(&functions_[list[0]], list[1]);
            for (uint32_t k = 0; k < list[1]; k++) closure->captures()[k] = r[list[2 + k]];
            r[i.a] = Value(ValueType::Function, closure);
            collectIfNeeded();
            break;
        }

        case Opcode::Add: {
            const Value left = r[i.b];
            const Value right = r[i.c];
            if (left.isNumber() && right.isNumber()) [[likely]] {
                r[i.a] = Value(left.number() + right.number());
            } else {
                r[i.a] = add(left, right);
                collectIfNeeded();
            }
            break;
        }
        case Opcode::Subtract: arithmetic("-", std::minus<double>()); break;
        case Opcode::Multiply: arithmetic("*", std::multiplies<double>()); break;
        case Opcode::Divide: arithmetic("/", std::divides<double>()); break;
        case Opcode::FloorDivide: arithmetic("~/", numeric::floorDivide); break;
        case Opcode::Modulo: arithmetic("%", numeric::floorModulo); break;
        case Opcode::Power: arithmetic("**", [](double x, double y) { return std::pow(x, y); }); break;
        case Opcode::Minimum:
            arithmetic("수학.최소", [](double x, double y) { return y < x || std::isnan(y) ? y : x; });
            break;
        case Opcode::Maximum:
            arithmetic("수학.최대", [](double x, double y) { return y > x || std::isnan(y) ? y : x; });
            break;
        case Opcode::Math:
            if (r[i.b].isNumber()) [[likely]] {
                r[i.a] = Value(numberFunctions_[i.c](r[i.b].number()));
            } else {
                r[i.a] = callBuiltin(globals_[i.c], &r[i.b], 1); // fails
            }
            break;
        case Opcode::Negate:
            if (!r[i.b].isNumber()) failArithmetic(r[i.b], r[i.b], "-");
            r[i.a] = Value(-r[i.b].number());
            break;
        case Opcode::Not: r[i.a] = Value(!r[i.b].isTruthy()); break;
        case Opcode::Equal: r[i.a] = Value(isEqual(r[i.b], r[i.c])); break;
        case Opcode::Less: r[i.a] = Value(isLess(r[i.b], r[i.c])); break;
        case Opcode::LessEqual: r[i.a] = Value(isLessOrEqual(r[i.b], r[i.c])); break;
        case Opcode::Concat: {
            const uint32_t* list = &here.code->operands[i.d()];
            r[i.a] = join(r, {list + 1, list[0]});
            collectIfNeeded();
            break;
        }
        case Opcode::Length: r[i.a] = lengthOf(r[i.b]); break;

        case Opcode::NewTable:
            r[i.a] = Value(ValueType::Table, heap_.newTable(i.b, i.c));
            collectIfNeeded();
            break;
        case Opcode::AppendItems: {
            const uint32_t* list = &here.code->operands[i.d()];
            Table& table = *r[i.a].table();
            for (uint32_t k = 0; k < list[1]; k++) {
                const Value value = r[list[2 + k]];
                if (!table.addElement(list[0] + k, value)) table.set(heap_.pool(), Value(static_cast<double>(list[0] + k)), value);
            }
            collectIfNeeded();
            break;
        }
        case Opcode::GetField:
            if (r[i.b].isTable()) [[likely]] {
                r[i.a] = r[i.b].table()->getField(constants[i.c], fieldHints[i.c]);
            } else {
                r[i.a] = getIndex(r[i.b], constants[i.c]);
            }
            break;
        case Opcode::SetField:
            if (r[i.a].isTable() && r[i.a].table()->replaceField(constants[i.c], r[i.b], fieldHints[i.c])) break;
            setIndex(r[i.a], constants[i.c], r[i.b]);
            collectIfNeeded();
            break;
        case Opcode::AddField:
            if (r[i.a].table()->addField(constants[i.c], r[i.b])) break;
            r[i.a].table()->set(heap_.pool(), constants[i.c], r[i.b]);
            collectIfNeeded();
            break;
        case Opcode::GetIndex:
            if (r[i.b].isTable()) [[likely]] {
                r[i.a] = r[i.b].table()->get(r[i.c]);
            } else {
                r[i.a] = getIndex(r[i.b], r[i.c]);
                collectIfNeeded();
            }
            break;
        case Opcode::SetIndex:
            if (r[i.a].isTable() && r[i.a].table()->replace(r[i.c], r[i.b])) break;
            setIndex(r[i.a], r[i.c], r[i.b]);
            collectIfNeeded();
            break;

        case Opcode::NextCursor:
            if (r[i.b].isTable() && r[i.b].table()->isCursorValid(r[i.c])) [[likely]] {
                r[i.a] = r[i.b].table()->nextCursor(r[i.c]);
            } else {
                r[i.a] = nextCursor(r[i.b], r[i.c]);
            }
            break;
        case Opcode::CursorKey: r[i.a] = r[i.b].isTable() ? r[i.b].table()->keyAt(r[i.c]) : r[i.c]; break;
        case Opcode::CursorValue:
            if (r[i.b].isTable()) {
                r[i.a] = r[i.b].table()->valueAt(r[i.c]);
            } else {
                r[i.a] = characterAt(*r[i.b].string(), r[i.c].number());
                collectIfNeeded();
            }
            break;

        case Opcode::NewObject:
            r[i.a] = Value(ValueType::Instance, heap_.newInstance(*classes_[i.d()]));
            collectIfNeeded();
            break;
        case Opcode::GetSlot: r[i.a] = instanceIn(r[i.b]).fields()[i.c]; break;
        case Opcode::SetSlot: instanceIn(r[i.a]).fields()[i.c] = r[i.b]; break;
        case Opcode::GetMethod: r[i.a] = instanceIn(r[i.b]).type->methods[i.c]; break;
        case Opcode::GetMember:
            if (r[i.b].isInstance()) {
                r[i.a] = r[i.b].instance()->member(r[i.c]);
            } else {
                r[i.a] = getIndex(r[i.b], r[i.c]);
                collectIfNeeded();
            }
            break;
        case Opcode::SetMember:
            if (r[i.a].isInstance()) {
                r[i.a].instance()->setMember(r[i.c], r[i.b]);
            } else {
                setIndex(r[i.a], r[i.c], r[i.b]);
                collectIfNeeded();
            }
            break;
        case Opcode::FindMethod:
            if (r[i.b].isTable()) [[likely]] {
                r[i.a] = r[i.b].table()->getField(constants[i.c], fieldHints[i.c]);
            } else if (r[i.b].isInstance()) {
                r[i.a] = r[i.b].instance()->findMethodChecked(constants[i.c]);
            } else {
                r[i.a] = getIndex(r[i.b], constants[i.c]);
            }
            break;
        case Opcode::IsInstance: r[i.a] = Value(r[i.b].isInstance() && r[i.b].instance()->type->extends(i.c)); break;

        case Opcode::Guard: {
            const TypeGuard& guard = here.code->guards[i.d()];
            if (!matches(guard, r[i.a])) [[unlikely]] failGuard(guard, r[i.a], "Type mismatch");
            break;
        }
        case Opcode::RequireValue:
            if (r[i.a].isNull()) [[unlikely]] return fail(RuntimeError("`!` used on a value that is `보추`"), here.next);
            break;
        case Opcode::CheckStop:
            if (isStopping()) [[unlikely]] failCall();
            break;

        case Opcode::Call:
        case Opcode::CallDynamic: {
            const uint32_t* list = &here.code->operands[i.d()];
            const Value callee = r[list[0]];
            const std::span arguments(list + 2, list[1]);
            Closure* closure = asClosure(callee);
            state_.top->next = here.next;
            if (!closure) [[unlikely]] {
                Value* values = r + here.code->registerCount;
                requireRoom(values, arguments.size());
                for (size_t k = 0; k < arguments.size(); k++) values[k] = r[arguments[k]];
                r[i.a] = callBuiltin(callee, values, arguments.size());
                collectIfNeeded();
                break;
            }
            pushFrame(closure, r + here.code->registerCount, i.a);
            Value* target = state_.top->registers;
            const size_t passed = std::min<size_t>(arguments.size(), closure->function->code->parameterCount);
            for (size_t k = 0; k < passed; k++) target[k] = r[arguments[k]];
            if (op == Opcode::CallDynamic) checkArguments();
            if (state_.top->native) return false;
            here = Activation(*state_.top);
            break;
        }

        case Opcode::Jump: here.next += i.d(); break;
        case Opcode::JumpIfTrue: here.next += r[i.a].isTruthy() ? i.d() : 0; break;
        case Opcode::JumpIfFalse: here.next += r[i.a].isTruthy() ? 0 : i.d(); break;
        case Opcode::JumpIfEqual: here.next += isEqual(r[i.a], r[i.b]) ? i.signedC() : 0; break;
        case Opcode::JumpIfNotEqual: here.next += isEqual(r[i.a], r[i.b]) ? 0 : i.signedC(); break;
        case Opcode::JumpIfLess: here.next += isLess(r[i.a], r[i.b]) ? i.signedC() : 0; break;
        case Opcode::JumpIfNotLess: here.next += isLess(r[i.a], r[i.b]) ? 0 : i.signedC(); break;
        case Opcode::JumpIfLessEqual: here.next += isLessOrEqual(r[i.a], r[i.b]) ? i.signedC() : 0; break;
        case Opcode::JumpIfNotLessEqual: here.next += isLessOrEqual(r[i.a], r[i.b]) ? 0 : i.signedC(); break;

        case Opcode::Return: {
            const Value returned = r[i.a];
            const uint16_t result = state_.top->result;
            state_.top--;
            if (state_.top->native) {
                state_.returned = returned;
                return false;
            }
            here = Activation(*state_.top);
            here.registers[result] = returned;
            break;
        }
        case Opcode::Error: return fail(RuntimeError(r[i.a]), here.next);
        case Opcode::Rethrow: return fail(std::move(static_cast<PendingError*>(r[i.a].object())->error), here.next);
    }
    return true;
}

}
