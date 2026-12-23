#include "compiler/ir/lowering.h"

#include "compiler/ir/type_guards.h"
#include "compiler/semantic/symbol.h"
#include "compiler/types/class_info.h"

#include <algorithm>
#include <functional>
#include <utility>

namespace gay::ir {

namespace {

constexpr Register Self = 0; // `나` is the first parameter

bool isInstance(const Type* shape) {
    return shape->kind == TypeKind::Instance;
}

// Whether its values can have any type, so that the VM checks what is done with them
bool isDynamic(const Type* shape) {
    return shape->kind == TypeKind::Dynamic || shape->kind == TypeKind::DynamicTable;
}

// The number of a field. Empty if it is not the same for all of these types.
std::optional<uint32_t> slotOf(const std::vector<const Type*>& shapes, std::string_view name) {
    std::optional<uint32_t> slot;
    for (const Type* shape : shapes) {
        const auto* object = typeAs<InstanceType>(shape);
        const ClassField* field = object ? object->info->findField(name) : nullptr;
        if (!field || (slot && *slot != field->slot)) return std::nullopt;
        slot = field->slot;
    }
    return slot;
}

// Moves every function behind the ones it calls, as far as that is possible, because then small ones can be inlined.
void orderByCalls(std::vector<Function>& functions, size_t first) {
    std::unordered_map<uint32_t, size_t> positions; // by the index in the program
    for (size_t i = first; i < functions.size(); i++) positions[functions[i].index] = i;
    std::vector<Function> ordered;
    std::vector<bool> isVisited(functions.size());
    const std::function<void(size_t)> visit = [&](size_t position) {
        if (isVisited[position]) return;
        isVisited[position] = true;
        const auto visitIndex = [&](uint32_t index) {
            if (const auto known = positions.find(index); known != positions.end()) visit(known->second);
        };
        const Function& function = functions[position];
        for (const Constant& constant : function.constants) {
            if (const auto* callee = std::get_if<FunctionReference>(&constant)) visitIndex(callee->index);
        }
        for (const Block& block : function.blocks) {
            for (const Instruction& instruction : block.instructions) {
                if (instruction.op == Op::NewClosure) visitIndex(instruction.index);
            }
        }
        ordered.push_back(std::move(functions[position]));
    };
    for (size_t i = first; i < functions.size(); i++) visit(i);
    std::ranges::move(ordered, functions.begin() + static_cast<ptrdiff_t>(first));
}

}

// ─── Members ──────────────────────────────────────────────

Lowering::Place Lowering::placeOf(const Expr& expression) {
    const auto* member = tryAs<MemberExpr>(&expression);
    const auto* index = tryAs<IndexExpr>(&expression);
    const Expr& owner = member ? *member->object : *index->object;
    const Register object = lowerExpression(owner);
    const Register key = index ? lowerExpression(*index->key) : NoRegister;
    const Span span = member ? member->nameSpan : index->key->span;

    const std::vector<const Type*> shapes = store_.shapesOf(owner.type);
    if (std::ranges::any_of(shapes, isInstance) && std::ranges::none_of(shapes, isDynamic)) {
        const auto* literal = index ? typeAs<StringLiteralType>(store_.expand(index->key->type)) : nullptr;
        const std::string* name = member ? &member->name : literal ? &literal->value : nullptr;
        if (const auto slot = name ? slotOf(shapes, *name) : std::nullopt) {
            return {Place::Kind::Slot, object, NoRegister, *slot, span};
        }
        return {Place::Kind::Member, object, member ? emitConstant(member->name, span) : key, 0, span};
    }
    if (member) return {Place::Kind::Field, object, NoRegister, state().function.addConstant(member->name), span};
    return {Place::Kind::Index, object, key, 0, span};
}

Register Lowering::readPlace(const Place& place) {
    const auto& [kind, object, key, index, span] = place;
    switch (kind) {
        case Place::Kind::Slot: return emit(Op::GetSlot, {object}, span, index);
        case Place::Kind::Member: return emit(Op::GetMember, {object, key}, span);
        case Place::Kind::Field: return emit(Op::GetField, {object}, span, index);
        case Place::Kind::Index: return emit(Op::GetIndex, {object, key}, span);
    }
    std::unreachable();
}

void Lowering::writePlace(const Place& place, Register value) {
    const auto& [kind, object, key, index, span] = place;
    switch (kind) {
        case Place::Kind::Slot: emitEffect(Op::SetSlot, {object, value}, span, index); return;
        case Place::Kind::Member: emitEffect(Op::SetMember, {object, key, value}, span); return;
        case Place::Kind::Field: emitEffect(Op::SetField, {object, value}, span, index); return;
        case Place::Kind::Index: emitEffect(Op::SetIndex, {object, key, value}, span); return;
    }
}

// The function that `object:name(...)` calls. Every object finds its own by a number, unless all of them have the same one.
Register Lowering::lowerMethod(Register object, const MethodCallExpr& call) {
    const Span span = call.nameSpan;
    const std::vector<const Type*> shapes = store_.shapesOf(call.object->type);
    if (!shapes.empty() && std::ranges::all_of(shapes, isInstance)) {
        const ClassMethod& method = *typeAs<InstanceType>(shapes.front())->info->findMethod(call.name);
        bool isCertain = true;
        bool hasSameSlot = method.slot.has_value();
        for (const Type* shape : shapes) {
            const ClassInfo& info = *typeAs<InstanceType>(shape)->info;
            const ClassMethod& found = *info.findMethod(call.name);
            isCertain &= &found == &method && isFinal(info, found);
            hasSameSlot &= found.slot == method.slot;
        }
        if (isCertain && method.functionIndex) return emitConstant(FunctionReference{*method.functionIndex}, span);
        if (hasSameSlot) return emit(Op::GetMethod, {object}, span, *method.slot);
    }

    const bool mayBeInstance = std::ranges::any_of(shapes, isInstance) ||
                               std::ranges::contains(shapes, TypeKind::Dynamic, &Type::kind);
    if (mayBeInstance && !call.facts.isDynamic) return emit(Op::GetMember, {object, emitConstant(call.name, span)}, span);
    return emit(mayBeInstance ? Op::FindMethod : Op::GetField, {object}, span, state().function.addConstant(call.name));
}

// ─── Declarations ────────────────────────────────────────

void Lowering::findReplacements(const std::vector<const ClassStmt*>& declarations, bool canBeContinued) {
    for (const ClassStmt* declaration : declarations) closedClasses_.insert(declaration->typeSymbol->classInfo.get());
    for (const ClassStmt* declaration : declarations) {
        const ClassInfo& info = *declaration->typeSymbol->classInfo;
        if (canBeContinued || declaration->isExported) { // then the parents get new children as well
            for (const ClassInfo* item = &info; item; item = item->parent()) closedClasses_.erase(item);
        }
        for (const ClassMethod& method : info.methods) {
            const ClassMethod* original = method.slot ? info.parent()->findMethod(method.name) : nullptr;
            for (; original; original = original->owner->parent()->findMethod(method.name)) replacements_.emplace(original, &info);
        }
    }
}

// Whether every object of this type has this very method
bool Lowering::isFinal(const ClassInfo& info, const ClassMethod& method) const {
    if (!method.slot) return true; // nobody can replace what is 내부
    if (!closedClasses_.contains(&info)) return false;
    const auto [first, last] = replacements_.equal_range(&method);
    return std::none_of(first, last, [&](const auto& item) { return item.second->extends(info); });
}

void Lowering::lowerClass(const ClassStmt& statement) {
    ClassInfo& info = *statement.typeSymbol->classInfo;
    // The methods can call each other in any order, so all of them get their position first.
    for (ClassMethod& method : info.methods) {
        if (!method.isAbstract) method.functionIndex = nextIndex_++;
    }
    const ClassMethod* constructor = info.findConstructor();
    const bool hasOwnConstructor = constructor && constructor->owner == &info;
    const bool needsImplicit = !hasOwnConstructor && !info.fields.empty();
    info.constructorIndex = hasOwnConstructor ? constructor->functionIndex
                            : needsImplicit   ? std::optional(nextIndex_++)
                                              : info.parent()->constructorIndex;
    const std::optional<uint32_t> creator = info.findUnwritten() ? std::nullopt : std::optional(nextIndex_++);
    if (creator) statement.symbol->constant = FunctionReference{*creator};

    const size_t first = functions_.size();
    if (needsImplicit) lowerImplicitConstructor(statement, info);
    for (size_t i = 0; i < info.methods.size(); i++) {
        if (const auto index = info.methods[i].functionIndex) lowerMethodDefinition(statement, statement.methods[i], info, *index);
    }
    if (creator) lowerCreator(statement, info, *creator);
    orderByCalls(functions_, first);
    classes_.push_back(std::make_unique<ClassDescriptor>(describe(info)));
}

void Lowering::lowerMethodDefinition(const ClassStmt& statement, const ClassStmt::Method& method, const ClassInfo& info,
                                     uint32_t index) {
    const FunctionNode& node = *method.function;
    beginFunction(node, index, method.isConstructor ? info.name : info.name + "." + node.name, node.parameters.size());
    addParameterGuards(*typeAs<FunctionType>(node.type));
    bindParameters(node);
    if (method.isConstructor) initializeFields(statement, info, {});
    lowerBody(node);
    endFunction();
}

// What stands for a missing constructor. It either takes the public fields one by one, or else what the one of the parent wants.
void Lowering::lowerImplicitConstructor(const ClassStmt& statement, const ClassInfo& info) {
    const ClassInfo& parent = *info.parent();
    const bool takesFields = !info.findConstructor();
    const std::vector<const ClassField*> fields = takesFields ? info.publicFields() : std::vector<const ClassField*>();
    const size_t count = takesFields ? fields.size() : typeAs<FunctionType>(info.construction)->parameters.size() - 1;
    beginFunction(statement.constructor(), *info.constructorIndex, info.name, count + 1);
    std::vector<Register> values;
    for (size_t i = 0; i < count; i++) values.push_back(Self + 1 + static_cast<Register>(i));

    GivenValues given;
    for (size_t i = 0; i < fields.size(); i++) given[fields[i]] = values[i];
    initializeFields(statement, info, given);
    if (takesFields) values.resize(parent.publicFields().size()); // those of the parent come first
    callConstructor(parent, Self, values, statement.nameSpan);
    terminate({TerminatorKind::Return, {emitConstant({}, statement.nameSpan)}, 0, 0, {statement.nameSpan}});
    endFunction();
}

// Gives the fields of this 게익체, but not those of its parent, what they were created with, or else the value in the
// declaration.
void Lowering::initializeFields(const ClassStmt& statement, const ClassInfo& info, const GivenValues& given) {
    for (size_t i = 0; i < info.fields.size(); i++) {
        const ClassField& field = info.fields[i];
        const Span span = statement.fields[i].nameSpan;
        const Expr* fallback = statement.fields[i].initializer.get();
        const auto known = given.find(&field);
        if (known == given.end() && !fallback) continue;
        const Register value = known == given.end() ? lowerExpression(*fallback)
                               : fallback           ? lowerCoalesce(known->second, *fallback, span)
                                                    : known->second;
        emitEffect(Op::SetSlot, {Self, value}, span, field.slot);
    }
}

// The name as a value: a function that creates an object
void Lowering::lowerCreator(const ClassStmt& statement, const ClassInfo& info, uint32_t index) {
    const FunctionType& type = *typeAs<FunctionType>(info.creator);
    const Span span = statement.nameSpan;
    beginFunction(statement.constructor(), index, info.name, type.parameters.size());
    state().function.hasSelf = false; // it creates the object and does not get one
    addParameterGuards(type);
    std::vector<Register> values;
    for (size_t i = 0; i < type.parameters.size(); i++) values.push_back(static_cast<Register>(i));
    const bool takesFields = !info.findConstructor() && !values.empty();
    if (takesFields) values = unpackFields(info, values.front(), store_.admitsNull(type.parameters.front()), span);
    terminate({TerminatorKind::Return, {createObject(info, std::move(values), span)}, 0, 0, {span}});
    endFunction();
}

ClassDescriptor Lowering::describe(const ClassInfo& info) {
    const InstanceType& self = *store_.ownType(info);
    std::vector<const ClassInfo*> line{&info}; // from the first parent to this one
    while (const ClassInfo* parent = line.front()->parent()) line.insert(line.begin(), parent);

    ClassDescriptor result{info.name, info.parent()->index};
    result.methods.resize(info.methodCount);
    for (const ClassInfo* owner : line) {
        for (const ClassField& field : owner->fields) {
            const Type* type = store_.memberType(self, *owner, field.type);
            result.fields.push_back({field.name, owner->name, field.isPrivate, field.isReadonly, subtyping_.isDynamicSafe(type),
                                     subtyping_.isRuntimeCheckable(type) ? std::optional(guardFor(store_, type)) : std::nullopt});
        }
        for (const ClassMethod& method : owner->methods) {
            if (!method.hasSelf || method.isConstructor) continue;
            const Type* type = subtyping_.withoutSelf(store_.memberType(self, *owner, method.type));
            MethodDescriptor descriptor{method.name, owner->name, method.functionIndex, method.isPrivate,
                                        subtyping_.isDynamicSafe(type)};
            if (method.slot) {
                result.methods[*method.slot] = std::move(descriptor);
            } else {
                result.methods.push_back(std::move(descriptor));
            }
        }
    }
    return result;
}

// ─── Creation ─────────────────────────────────────────────

// `고양이("나비")` creates the object right here. So a table that is only written to pass the fields is never created.
Register Lowering::lowerCreation(const CallExpr& call, const ClassInfo& info) {
    return createObject(info, lowerCreationArguments(info, call.arguments), call.span);
}

// `동물(나, ...)` in the constructor of a child
Register Lowering::lowerParentConstructor(const CallExpr& call) {
    const ClassInfo& parent = *call.facts.parent;
    const std::span<const ExprPtr> arguments(call.arguments);
    const Register self = lowerExpression(*arguments.front());
    callConstructor(parent, self, lowerCreationArguments(parent, arguments.subspan(1)), call.span);
    return emitConstant({}, call.span);
}

// What the constructor gets. If nobody wrote one, these are the public fields one by one.
std::vector<Register> Lowering::lowerCreationArguments(const ClassInfo& info, std::span<const ExprPtr> arguments) {
    std::vector<Register> values;
    if (info.findConstructor()) {
        for (const ExprPtr& argument : arguments) values.push_back(lowerExpression(*argument));
        return values;
    }
    if (arguments.empty()) return values; // every field is 보추 then
    const Expr& argument = *arguments.front();
    const auto* table = tryAs<TableExpr>(&argument);
    const bool hasOnlyNames = table && !argument.guard && std::ranges::all_of(table->items, [](const TableExpr::Item& item) {
        return item.kind == TableExpr::ItemKind::Named;
    });
    if (!hasOnlyNames) {
        return unpackFields(info, lowerExpression(argument), store_.admitsNull(argument.type), argument.span);
    }

    std::unordered_map<std::string_view, Register> given;
    for (const TableExpr::Item& item : table->items) given[item.name] = lowerExpression(*item.value);
    for (const ClassField* field : info.publicFields()) {
        const auto known = given.find(field->name);
        values.push_back(known == given.end() ? emitConstant({}, argument.span) : known->second);
    }
    return values;
}

// Reads the public fields from a table. If there is no table, all of them are 보추.
std::vector<Register> Lowering::unpackFields(const ClassInfo& info, Register table, bool canBeNull, Span span) {
    const std::vector<const ClassField*> fields = info.publicFields();
    const auto read = [&](const ClassField& field) {
        return emit(Op::GetField, {table}, span, state().function.addConstant(field.name));
    };
    std::vector<Register> values;
    if (!canBeNull) {
        for (const ClassField* field : fields) values.push_back(read(*field));
        return values;
    }

    const BlockId readAll = newBlock();
    const BlockId end = newBlock();
    const Register null = emitConstant({}, span);
    for (size_t i = 0; i < fields.size(); i++) {
        values.push_back(newRegister());
        emitCopy(values.back(), null, span);
    }
    terminate({TerminatorKind::BranchEqual, {table, null}, end, readAll, {span}});
    switchTo(readAll);
    for (size_t i = 0; i < fields.size(); i++) emitCopy(values[i], read(*fields[i]), span);
    jump(end, span);
    switchTo(end);
    return values;
}

Register Lowering::createObject(const ClassInfo& info, std::vector<Register> values, Span span) {
    const Register object = emit(Op::NewObject, {}, span, info.index);
    callConstructor(info, object, values, span);
    return object;
}

void Lowering::callConstructor(const ClassInfo& info, Register object, const std::vector<Register>& values, Span span) {
    if (!info.constructorIndex) return;
    std::vector<Register> args{emitConstant(FunctionReference{*info.constructorIndex}, span), object};
    args.insert(args.end(), values.begin(), values.end());
    emit(Op::Call, std::move(args), span, *info.constructorIndex);
}

}
