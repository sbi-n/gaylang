#include "compiler/types/checker.h"

#include <algorithm>
#include <utility>

namespace gay {

namespace {

constexpr int MaxRounds = 10; // for the return types of methods that call each other

ClassInfo& infoOf(const ClassStmt& statement) {
    return *statement.typeSymbol->classInfo;
}

// Whether creating an object has to do something for this 게익체 or a parent of it
bool needsCreation(const ClassInfo& info) {
    if (info.findConstructor()) return true;
    for (const ClassInfo* item = &info; item; item = item->parent()) {
        if (!item->fields.empty()) return true;
    }
    return false;
}

bool hasReadonlySelf(const Signature& method) {
    const auto* self = typeAs<InstanceType>(method.parameters.front());
    return self && self->isReadonly;
}

}

// ─── Declarations ────────────────────────────────────────

// Runs while the types of a block are declared, so not every name in it has its type yet.
void TypeChecker::declareClasses(const std::vector<ClassStmt*>& statements) {
    for (const ClassStmt* statement : statements) { // first of all, how many types belong in the `<...>` of each
        ClassInfo& info = infoOf(*statement);
        info.parameters.clear();
        for (const TypeParameterNode& node : statement->typeParameters) info.parameters.push_back(node.symbol->parameter.get());
    }
    for (const ClassStmt* statement : statements) {
        typeResolver_.resolveTypeParameters(statement->typeParameters);
        const Type* base = statement->base ? typeResolver_.resolve(*statement->base) : store_.anyObject();
        const auto* parent = typeAs<InstanceType>(base);
        infoOf(*statement).base = parent ? parent : store_.anyObject(); // the problem is already reported
        infoOf(*statement).hasUnknownParent = !parent;
    }
    for (const ClassStmt* statement : statements) declareMembers(*statement);
}

void TypeChecker::declareMembers(const ClassStmt& statement) {
    ClassInfo& info = infoOf(statement);
    const ClassInfo& parent = *info.parent();
    const ClassMethod* constructor = parent.findConstructor();
    if (statement.base && constructor && constructor->isPrivate) {
        report_.error(statement.base->span, "`" + parent.name + "` cannot be extended, because its constructor is `내부`");
    }

    info.hasUnknownParent |= parent.hasUnknownParent;
    info.fields.clear();
    info.methods.clear();
    info.fieldCount = parent.fieldCount;
    info.methodCount = parent.methodCount;
    for (const ClassStmt::Field& node : statement.fields) {
        checkMemberName(info, node.name, node.nameSpan, nullptr);
        ClassField field{node.name, &info, node.isPrivate, node.isReadonly, node.initializer != nullptr};
        field.slot = info.fieldCount++;
        info.fields.push_back(std::move(field));
    }
    for (const ClassStmt::Method& node : statement.methods) {
        checkMethodForm(node);
        ClassMethod method{node.function->name, &info, node.isPrivate, node.isAbstract, node.hasSelf(), node.isConstructor};
        checkMemberName(info, method.name, node.nameSpan, &method);
        if (method.hasSelf && !method.isPrivate && !method.isConstructor) {
            const ClassMethod* original = parent.findMethod(method.name);
            method.slot = original && original->slot ? *original->slot : info.methodCount++;
        }
        info.methods.push_back(std::move(method));
    }
    info.areMembersKnown = true;

    for (size_t i = 0; i < info.fields.size(); i++) {
        const ClassStmt::Field& node = statement.fields[i];
        if (!node.annotation) continue;
        const Type* type = typeResolver_.resolve(*node.annotation);
        info.fields[i].type = node.isOptional ? store_.withNull(type) : type;
    }
    for (size_t i = 0; i < info.methods.size(); i++) declareMethodType(statement.methods[i], info, info.methods[i]);
}

// A name stands for one thing in a 게익체 and in all that extend it. Only a method can be written again.
void TypeChecker::checkMemberName(const ClassInfo& info, const std::string& name, Span span, const ClassMethod* method) {
    if (method && method->isConstructor) {
        const bool isSecond = std::ranges::any_of(info.methods, &ClassMethod::isConstructor);
        if (isSecond) report_.error(span, "A `게익체` can only have one constructor");
        return;
    }
    for (const ClassInfo* parent = info.parent(); method && parent; parent = parent->parent()) {
        if (parent->name != name) continue;
        report_.error(span, "`" + name + "` is the name of the parent, so a method cannot have it",
                      "the constructor of `" + info.name + "` is called `" + info.name + "`");
        return;
    }
    const ClassField* field = info.findField(name);
    const ClassMethod* known = info.findMethod(name);
    if (!field && !known) return;

    const ClassInfo& owner = field ? *field->owner : *known->owner;
    const bool isHidden = field ? field->isPrivate : known->isPrivate;
    if (&owner == &info) {
        report_.error(span, "`" + name + "` is already declared in this `게익체`");
    } else if (field || !method || isHidden) {
        report_.error(span,
                      "`" + owner.name + "` already has a " + (field ? "field `" : "method `") + name + "`" +
                          (isHidden ? " that is `내부`" : ""),
                      "`" + info.name + "` has the members of `" + owner.name + "` too; choose another name");
    } else if (known->hasSelf != method->hasSelf) {
        report_.error(span, "`" + name + "` " + (known->hasSelf ? "needs" : "cannot have") + " the parameter `나`, like in `" +
                                owner.name + "`");
    } else if (method->isPrivate) {
        report_.error(span, "`" + name + "` cannot be `내부`, because everyone can call it on a `" + owner.name + "`");
    }
}

void TypeChecker::checkMethodForm(const ClassStmt::Method& node) {
    const FunctionNode& function = *node.function;
    const std::string name = "`" + function.name + "`";
    if (node.hasSelf() && function.parameters.front().isOptional) {
        report_.error(function.parameters.front().span, "`나` cannot be left out");
    }
    if (node.isConstructor) {
        if (!node.hasSelf()) {
            report_.error(node.nameSpan, "The first parameter of a constructor must be `나`",
                          "write `" + function.name + "(나, ...)`");
        }
        if (node.isAbstract) report_.error(node.nameSpan, "A constructor needs a body");
        if (function.returnAnnotation) {
            report_.error(function.returnAnnotation->span, "A constructor returns nothing", "remove the type");
        }
        if (!function.typeParameters.empty()) {
            report_.error(node.nameSpan, "A constructor cannot have type parameters", "write them after the name of the `게익체`");
        }
    } else if (node.isAbstract && !node.hasSelf()) {
        report_.error(node.nameSpan, name + " needs a body",
                      "only a method with `나` can be left to the `게익체` that extends this one");
    } else if (node.isAbstract && node.isPrivate) {
        report_.error(node.nameSpan, name + " needs a body, because no other `게익체` can write what is `내부`");
    }
}

// Fills in the type of a method if it is clear without looking at the body. Then even the code above can use it.
void TypeChecker::declareMethodType(const ClassStmt::Method& node, const ClassInfo& info, ClassMethod& method) {
    const FunctionType* inherited = inheritedType(info, method);
    const size_t knownCount = inherited ? inherited->parameters.size() : node.hasSelf() ? 1 : 0;
    const std::vector<FunctionNode::Parameter>& parameters = node.function->parameters;
    for (size_t i = knownCount; i < parameters.size(); i++) {
        if (!parameters[i].annotation) return;
    }
    const bool isResultKnown = node.function->returnAnnotation || inherited || node.isConstructor;
    if (isResultKnown) method.type = store_.function(headerOfMethod(node, info, method).signature);
}

// The type of the method that this one replaces, for an object of this 게익체. Empty if there is none.
const FunctionType* TypeChecker::inheritedType(const ClassInfo& info, const ClassMethod& method) {
    const ClassMethod* original = method.slot ? info.parent()->findMethod(method.name) : nullptr;
    if (!original || !original->slot || !original->type) return nullptr;
    const InstanceType* self = store_.ownType(info);
    Signature signature = *typeAs<FunctionType>(store_.memberType(*self, *original->owner, original->type));
    signature.parameters.front() = hasReadonlySelf(signature) ? store_.readonly(self) : self;
    return typeAs<FunctionType>(store_.function(std::move(signature)));
}

// The type of `나`. It can only say whether the method also works for an object that is 리드온리.
const Type* TypeChecker::selfTypeOf(const ClassStmt::Method& node, const ClassInfo& info, const FunctionType* inherited) {
    const InstanceType* self = store_.ownType(info);
    const FunctionNode::Parameter& parameter = node.function->parameters.front();
    if (!parameter.annotation) return inherited ? inherited->parameters.front() : self;
    const Type* written = typeResolver_.resolve(*parameter.annotation);
    if (written == self || written == store_.error()) return self;
    if (written == store_.readonly(self) && !node.isConstructor) return written;
    report_.error(parameter.annotation->span, "`나` is always " + quoted(self) + " here",
                  node.isConstructor ? "" : "if the method changes nothing, it can be " + quoted(store_.readonly(self)));
    return self;
}

TypeChecker::Header TypeChecker::headerOfMethod(const ClassStmt::Method& node, const ClassInfo& info, const ClassMethod& method) {
    const FunctionType* inherited = inheritedType(info, method);
    const Type* self = node.hasSelf() ? selfTypeOf(node, info, inherited) : nullptr;
    Header header = headerOf(*node.function, inherited, self);
    if (self) header.signature.parameters.front() = self;
    if (node.isConstructor) {
        header.signature.result = store_.null();
        header.signature.predicate.reset();
    }
    return header;
}

// ─── Creation ─────────────────────────────────────────────

// Finds out what an object is created from: what the nearest constructor wants, or else a table with the fields.
void TypeChecker::declareCreation(ClassInfo& info) {
    const InstanceType* self = store_.ownType(info);
    Signature signature;
    if (const ClassMethod* constructor = info.findConstructor()) {
        if (!constructor->type) return;
        signature = *typeAs<FunctionType>(store_.memberType(*self, *constructor->owner, constructor->type));
        if (!constructor->hasSelf) signature.parameters.insert(signature.parameters.begin(), self); // already reported
        signature.parameters.front() = self;
    } else if (info.hasUnknownParent) {
        info.creator = info.construction = store_.error();
        return;
    } else {
        const TableType* fields = fieldsToPass(info);
        if (!fields) return;
        const bool canBeEmpty = std::ranges::all_of(fields->fields, [&](const Field& field) {
            return store_.admitsNull(field.type);
        });
        signature.parameters.push_back(self);
        if (!fields->fields.empty()) signature.parameters.push_back(canBeEmpty ? store_.withNull(fields) : fields);
    }
    signature.result = store_.null();
    info.construction = store_.function(signature);

    signature.typeParameters = info.parameters;
    signature.parameters.erase(signature.parameters.begin());
    signature.result = self;
    info.creator = store_.function(std::move(signature));
}

// The table that an object is created from if nobody wrote a constructor. Empty if a type in it is not known yet.
const TableType* TypeChecker::fieldsToPass(const ClassInfo& info) {
    const TableType* outline = store_.outlineOf(*store_.ownType(info));
    if (!outline) return nullptr;
    std::vector<Field> fields = outline->fields;
    for (Field& field : fields) {
        field.isReadonly = true; // the table is only read
        if (info.findField(nameOfKey(field.key))->hasDefault) field.type = store_.withNull(field.type);
    }
    return typeAs<TableType>(store_.table(std::move(fields), std::nullopt));
}

// ─── The code inside ──────────────────────────────────────

void TypeChecker::checkClass(ClassStmt& statement) {
    if (statement.needsValues) declareTypes({}, {&statement});
    ClassInfo& info = infoOf(statement);

    // For the code inside, this is like a function around it.
    FunctionContext context;
    context.typeParameters = context_->typeParameters;
    context.typeParameters.insert(context.typeParameters.end(), info.parameters.begin(), info.parameters.end());
    context.flow = flow().forClosure();
    context.environment = environmentCount_++;
    FunctionContext* outer = std::exchange(context_, &context);
    const ClassInfo* outerClass = std::exchange(currentClass_, &info);

    declareCreation(info); // before the fields too, because their first values may create an object
    checkFields(statement, info);
    declareCreation(info);
    statement.symbol->type = info.creator;
    checkMethods(statement, info);
    for (size_t i = 0; i < info.methods.size(); i++) checkReplacement(statement.methods[i], info, info.methods[i]);

    currentClass_ = outerClass;
    context_ = outer;
    if (context_->typeParameters.empty() && speculationDepth_ == 0) checkUnfinishedCalls();
}

void TypeChecker::checkFields(ClassStmt& statement, ClassInfo& info) {
    const ClassMethod* constructor = info.findConstructor();
    const bool isSetByOwn = constructor && constructor->owner == &info;
    FunctionContext context = *context_; // the values are computed when an object is created, and not here
    FunctionContext* outer = std::exchange(context_, &context);
    for (size_t i = 0; i < info.fields.size(); i++) {
        ClassStmt::Field& node = statement.fields[i];
        ClassField& field = info.fields[i];
        if (node.initializer && field.type) {
            checkAgainst(*node.initializer, field.type);
        } else if (node.initializer) {
            const Type* type = checkExpression(*node.initializer);
            if (!tellsContent(*node.initializer, node.name, node.nameSpan, node.isReadonly, "")) {
                type = store_.error();
            } else {
                type = node.isReadonly ? subtyping_.settle(type) : storedType(*node.initializer, type);
            }
            field.type = node.isOptional ? store_.withNull(type) : type;
        } else if (!isSetByOwn && !store_.admitsNull(field.type) && (constructor || node.isPrivate)) {
            report_.error(node.nameSpan,
                          "`" + node.name + "` needs a value, because " +
                              (constructor ? "the constructor of `" + constructor->owner->name + "` does not know it"
                                           : "a table for `" + info.name + "({ ... })` cannot have a field that is `내부`"),
                          "add `= value`, or write a constructor `" + info.name + "(나, ...)`");
        }
    }
    context_ = outer;
}

// The return type of a method can depend on other methods, and even on itself. This starts with 절대, as if the calls
// never came back, and checks the methods again until the types stay the same.
void TypeChecker::checkMethods(ClassStmt& statement, ClassInfo& info) {
    Diagnostics& diagnostics = report_.diagnostics();
    const size_t mark = diagnostics.mark();
    const auto callsBefore = static_cast<ptrdiff_t>(unfinishedCalls_.size());
    const size_t count = info.methods.size();
    for (size_t i = 0; i < count; i++) {
        if (info.methods[i].type) continue;
        Signature signature = headerOfMethod(statement.methods[i], info, info.methods[i]).signature;
        if (!signature.result) signature.result = store_.never();
        info.methods[i].type = store_.function(std::move(signature));
        openMethods_[&info.methods[i]] = false;
    }

    std::vector<size_t> unsettled;
    for (int round = 0; round < MaxRounds; round++) {
        diagnostics.rollback(mark);
        unfinishedCalls_.erase(unfinishedCalls_.begin() + callsBefore, unfinishedCalls_.end());
        context_->environment = environmentCount_++; // the methods may have new types, so earlier answers are invalid
        for (auto& [method, isUsed] : openMethods_) isUsed = false;
        unsettled.clear();
        const bool isBackwards = round % 2 == 1; // because methods often use the ones below them
        for (size_t step = 0; step < count; step++) {
            const size_t i = isBackwards ? count - 1 - step : step;
            const Type* type = checkMethod(statement.methods[i], info, info.methods[i]);
            const Type* assumed = std::exchange(info.methods[i].type, type);
            const auto open = openMethods_.find(&info.methods[i]);
            const bool isUsed = open != openMethods_.end() && open->second;
            if (isUsed && !store_.isSameShape(type, assumed)) unsettled.push_back(i);
        }
        const bool areInOrder = !isBackwards || diagnostics.mark() == mark;
        if (unsettled.empty() && areInOrder) break;
    }
    openMethods_.clear();
    for (const size_t i : unsettled) {
        report_.error(statement.methods[i].nameSpan, "Cannot infer the return type of `" + info.methods[i].name + "`",
                      "it depends on itself, and every call returns a new type; add a return type");
    }
}

const Type* TypeChecker::checkMethod(const ClassStmt::Method& node, const ClassInfo& info, const ClassMethod& method) {
    auto [signature, resultPattern] = headerOfMethod(node, info, method);
    FunctionNode& function = *node.function;
    if (!node.isAbstract) {
        const Symbol* created = node.isConstructor && node.hasSelf() ? function.parameters.front().symbol : nullptr;
        const Symbol* outer = std::exchange(created_, created);
        checkFunctionBody(function, signature, resultPattern, &flow());
        created_ = outer;
    } else if (!signature.result) {
        signature.result = store_.error();
        const bool canHaveNoBody = node.hasSelf() && !node.isPrivate;
        if (canHaveNoBody) {
            report_.error(node.nameSpan, "`" + function.name + "` needs a return type, because it has no body",
                          "write `" + function.name + "(나, ...): Type`");
        }
    }
    function.type = store_.function(std::move(signature));
    return function.type;
}

// Whoever has a 동물 may have a 고양이, so its methods must work in the same way.
void TypeChecker::checkReplacement(const ClassStmt::Method& node, const ClassInfo& info, const ClassMethod& method) {
    const ClassMethod* original = method.slot ? info.parent()->findMethod(method.name) : nullptr;
    if (!original || !original->slot || !original->type) return;
    const InstanceType* self = store_.ownType(info);
    const Type* seen = store_.memberType(*self, *original->owner, original->type);
    const std::string& parent = original->owner->name;
    if (hasReadonlySelf(*typeAs<FunctionType>(seen)) && !hasReadonlySelf(*typeAs<FunctionType>(method.type))) {
        report_.error(node.nameSpan,
                      "`" + method.name + "` must also work for " + quoted(store_.readonly(self)) + ", like in `" + parent + "`",
                      "leave out the type of `나`");
        return;
    }
    const Type* wanted = subtyping_.withoutSelf(seen);
    const Type* actual = subtyping_.withoutSelf(method.type);
    if (subtyping_.isSubtype(actual, wanted)) return;
    report_.error(node.nameSpan, "`" + method.name + "` does not fit the one of `" + parent + "`: expected " + quoted(wanted) +
                                     ", got " + quoted(actual),
                  subtyping_.explain(actual, wanted));
}

// ─── Inside of a constructor ─────────────────────────────

// Other code must never see an object whose fields have no value. So a constructor first sets the fields of its own 게익체,
// then calls the one of the parent, and only then `나` is complete.
void TypeChecker::beginCreation(const FunctionNode& function, FunctionContext& context) {
    if (!created_ || function.parameters.empty() || function.parameters.front().symbol != created_) return;
    context.created = created_;
    for (const ClassField& field : currentClass_->fields) {
        if (!field.hasDefault && !store_.admitsNull(field.type)) context.flow.missingFields.insert(&field);
    }
    context.flow.isParentMissing = needsCreation(*currentClass_->parent());
}

// Reports that something happens too early, which the text describes.
void TypeChecker::requireFields(Span span, const std::string& action) {
    std::string names;
    for (const ClassField& field : currentClass_->fields) {
        if (flow().missingFields.contains(&field)) names += (names.empty() ? "`" : ", `") + field.name + "`";
    }
    if (names.empty() || !flow().isReachable) return;
    report_.error(span, action + " before these fields have a value: " + names);
}

void TypeChecker::requireComplete(Span span, const std::string& action) {
    requireFields(span, action);
    if (flow().missingFields.empty() && flow().isParentMissing && flow().isReachable) {
        const std::string& parent = currentClass_->parent()->name;
        report_.error(span, action + " before `" + parent + "(나, ...)`",
                      context_->createsParent ? "without `나`, `" + parent + "(...)` creates another object" : "");
    }
}

// The object in `object.name`. The fields of an incomplete `나` can be used as soon as they have a value.
const Type* TypeChecker::checkMemberObject(MemberExpr& member, bool isWritten) {
    auto* self = tryAs<NameExpr>(member.object.get());
    const bool isIncomplete = self && self->symbol && self->symbol == context_->created && !flow().isSelfComplete();
    const ClassField* field = isIncomplete ? currentClass_->findField(member.name) : nullptr;
    if (!field) return checkExpression(*member.object);

    if (field->owner != currentClass_) {
        report_.error(member.nameSpan, "`" + member.name + "` belongs to `" + field->owner->name +
                                           "`, so it has no value before `" + currentClass_->parent()->name + "(나, ...)`");
    } else if (!isWritten && flow().missingFields.contains(field) && flow().isReachable) {
        report_.error(member.nameSpan, "`" + member.name + "` has no value yet");
    }
    self->guard = nullptr;
    self->type = self->symbol->type;
    return self->type;
}

const ClassField* TypeChecker::ownFieldOf(const Expr& expression) {
    const auto* member = tryAs<MemberExpr>(&expression);
    const auto* self = member ? tryAs<NameExpr>(member->object.get()) : nullptr;
    if (!self || !self->symbol || self->symbol != context_->created) return nullptr;
    const ClassField* field = currentClass_->findField(member->name);
    return field && field->owner == currentClass_ ? field : nullptr;
}

// The 동물 in `동물(나, ...)`, if the object is a child of it. In the constructor, the call does not create another object, but
// fills in the fields of 동물 in this one. Anywhere else this is a mistake, unless a 동물 can be created from its child.
const ClassInfo* TypeChecker::parentFilledBy(const CallExpr& call) {
    const ClassInfo* info = currentClass_ ? classNamedBy(*call.callee) : nullptr;
    if (!info || info == currentClass_ || !currentClass_->extends(*info)) return nullptr;
    const bool isDirect = info == currentClass_->parent();
    const auto* name = call.arguments.empty() ? nullptr : tryAs<NameExpr>(call.arguments.front().get());
    const Symbol* self = name && name->name == SelfName ? name->symbol : nullptr;
    if (context_->created) {
        if (self == context_->created && (isDirect || flow().isParentMissing)) return info;
        context_->createsParent |= isDirect;
        return nullptr;
    }
    const auto* object = self ? typeAs<InstanceType>(self->type) : nullptr;
    const auto* creator = info->creator ? typeAs<FunctionType>(info->creator) : nullptr;
    if (!object || object->info != currentClass_ || !creator || !creator->typeParameters.empty()) return nullptr;
    const std::vector<const Type*>& parameters = creator->parameters;
    return !parameters.empty() && subtyping_.isSubtype(object, parameters.front()) ? nullptr : info;
}

const Type* TypeChecker::checkParentConstructor(CallExpr& call, const ClassInfo& parent) {
    call.facts = {};
    if (!context_->created) {
        report_.error(call.span, "`" + parent.name + "(나, ...)` only works directly inside of the constructor `" +
                                     currentClass_->name + "(나, ...)`");
        return store_.error();
    }
    const bool wasCalled = !flow().isParentMissing;
    flow().isParentMissing = false; // also after a mistake, which would otherwise lead to more messages
    if (currentClass_->parent() != &parent) {
        report_.error(call.span, "`" + currentClass_->name + "` does not directly extend `" + parent.name + "`",
                      "call `" + currentClass_->parent()->name + "(나, ...)`");
        return store_.error();
    }

    requireFields(call.span, "`" + parent.name + "(나, ...)` cannot be called");
    if (needsCreation(parent) && wasCalled && flow().isReachable) {
        report_.error(call.span, "`" + parent.name + "(나, ...)` was already called");
    }
    const Type* construction = parent.construction ? parent.construction : store_.error();
    const Type* callee = store_.memberType(*store_.ownType(*currentClass_), parent, construction);
    const Expr* outer = std::exchange(passedSelf_, call.arguments.front().get());
    const Type* result = checkCallee(callee, {call.span, call.callee->span, nullptr, call.arguments, call.typeArguments, nullptr,
                                              call.facts});
    passedSelf_ = outer;
    call.facts.parent = &parent;
    call.callee->type = callee;
    return result;
}

// ─── The name of a 게익체 ────────────────────────────────

const ClassInfo* TypeChecker::classNamedBy(const Expr& expression) {
    const auto* name = tryAs<NameExpr>(&expression);
    return name && name->symbol && name->symbol->kind == SymbolKind::Class ? name->symbol->classInfo : nullptr;
}

// As a value, `고양이` is a function that creates one.
const Type* TypeChecker::checkClassName(const NameExpr& expression) {
    const ClassInfo& info = *expression.symbol->classInfo;
    if (const ClassMethod* method = info.findUnwritten()) {
        report_.error(expression.span,
                      "A `" + info.name + "` cannot be created, because its method `" + method->name + "` has no body",
                      "create an object of a `게익체` that extends it and writes `" + method->name + "(나, ...) { ... }`");
        return store_.error();
    }
    const ClassMethod* constructor = info.findConstructor();
    const bool isOwn = constructor && constructor->owner == &info; // a parent with a private one is already reported
    if (isOwn && constructor->isPrivate && currentClass_ != &info) {
        report_.error(expression.span,
                      "The constructor of `" + info.name + "` is `내부`, so only the code inside of `" + info.name + "` can use it");
        return store_.error();
    }
    if (info.creator) return info.creator;
    report_.error(expression.span, "`" + info.name + "` is used while its own type is being inferred", "add a type to its fields");
    return store_.error();
}

// `고양이.소리` is a function. If it is a method, the object is its first argument.
const Type* TypeChecker::checkClassFunction(MemberExpr& member, const ClassInfo& info) {
    member.method = nullptr;
    const ClassMethod* method = info.findMethod(member.name);
    if (!method) {
        const bool isField = info.findField(member.name);
        if (!isField && info.hasUnknownParent) return store_.error();
        report_.error(member.nameSpan, isField ? "`" + member.name + "` is a field, so only an object has it"
                                               : "`" + info.name + "` has no function `" + member.name + "`",
                      isField                    ? "create an object with `" + info.name + "(...)`"
                      : member.name == info.name ? "`" + info.name + "` itself is the function that creates an object"
                                                 : "");
        return store_.error();
    }
    if (!mayUse(*method->owner, method->isPrivate, method->name, member.nameSpan)) return store_.error();
    if (method->isAbstract) {
        report_.error(member.nameSpan, "`" + member.name + "` of `" + method->owner->name + "` has no body");
        return store_.error();
    }
    const Type* type = typeOfMethod(*method, member.nameSpan);
    member.method = method;
    if (!method->hasSelf || type == store_.error()) return type;
    Signature signature = *typeAs<FunctionType>(store_.memberType(*store_.ownType(info), *method->owner, type));
    signature.typeParameters.insert(signature.typeParameters.begin(), info.parameters.begin(), info.parameters.end());
    return store_.function(std::move(signature));
}

// ─── Members of an object ────────────────────────────────

std::optional<TypeChecker::Access> TypeChecker::accessObject(const InstanceType& object, const std::string& name, Span span,
                                                             Usage usage) {
    const ClassField* field = object.info->findField(name);
    const ClassMethod* method = field ? nullptr : object.info->findMethod(name);
    if (!field && !(method && method->hasSelf)) {
        reportMissingMember(object, name, span);
        return std::nullopt;
    }
    if (field && usage == Usage::Method) {
        report_.error(span, "`" + name + "` is a field and not a method", "to call what it holds, write `.` instead of `:`");
        return std::nullopt;
    }
    if (method && usage == Usage::Field) {
        report_.error(span, "`" + name + "` is a method, so it can only be called",
                      "write `:` instead of `.`: `:" + name + "(...)`");
        return std::nullopt;
    }
    const ClassInfo& owner = field ? *field->owner : *method->owner;
    if (!mayUse(owner, field ? field->isPrivate : method->isPrivate, name, span)) return std::nullopt;

    if (method) {
        const Type* type = store_.memberType(object, owner, typeOfMethod(*method, span));
        if (object.isReadonly && type != store_.error() && !hasReadonlySelf(*typeAs<FunctionType>(type))) {
            report_.error(span, "`" + name + "` may change the object, which is `리드온리` here",
                          "if it changes nothing, write `" + name + "(나: 리드온리 " + owner.name + ", ...)`");
            return std::nullopt;
        }
        return Access{.read = type, .writes = {type}};
    }
    if (!field->type) {
        report_.error(span, "The type of `" + name + "` is not known yet", "add it: `" + name + ": Type`");
        return std::nullopt;
    }
    const Type* type = store_.memberType(object, owner, field->type);
    Access access{.read = type, .writes = {type}};
    if (field->isReadonly) {
        access.obstacle = "`" + name + "` is `리드온리`, so only the constructor of `" + owner.name + "` can set it";
    } else if (object.isReadonly) {
        access.obstacle = "This is `리드온리`, so it cannot be changed";
    }
    return access;
}

// Whether the code here can use a member. Reports it if not.
bool TypeChecker::mayUse(const ClassInfo& owner, bool isPrivate, const std::string& name, Span span) {
    if (!isPrivate || currentClass_ == &owner) return true;
    report_.error(span, "`" + name + "` is `내부`, so only the code inside of `" + owner.name + "` can use it");
    return false;
}

void TypeChecker::reportMissingMember(const InstanceType& object, const std::string& name, Span span) {
    if (const ClassMethod* function = object.info->findMethod(name)) {
        return report_.error(span, "`" + name + "` has no `나`, so it does not belong to an object",
                             "write `" + function->owner->name + "." + name + "(...)`");
    }
    if (name == object.info->name) {
        return report_.error(span, "The constructor of an object already ran when it was created",
                             "to create another one, write `" + name + "(...)`");
    }
    if (object.info->hasUnknownParent) return;
    std::string names;
    const auto add = [&](const std::string& item) { names += (names.empty() ? "available: `" : ", `") + item + "`"; };
    for (const ClassInfo* info = object.info; info; info = info->parent()) {
        for (const ClassField& field : info->fields) {
            if (!field.isPrivate || currentClass_ == info) add(field.name);
        }
        for (const ClassMethod& method : info->methods) {
            const bool isUsable = method.hasSelf && (!method.isPrivate || currentClass_ == info);
            if (isUsable && object.info->findMethod(method.name) == &method) add(method.name + "(...)");
        }
    }
    report_.error(span, "`" + name + "` does not exist on " + quoted(&object), names);
}

const Type* TypeChecker::typeOfMethod(const ClassMethod& method, Span span) {
    if (const auto open = openMethods_.find(&method); open != openMethods_.end()) open->second = true;
    if (method.type) return method.type;
    report_.error(span, "The return type of `" + method.name + "` is not known yet",
                  "add one: `" + method.name + "(...): Type`");
    return store_.error();
}

// What `x:name(...)` calls in one variant of a union. Empty if there is no such method.
const Type* TypeChecker::methodOf(const Type* expanded, const std::string& name) {
    const auto* object = typeAs<InstanceType>(expanded);
    if (!object) return fieldTypeOf(expanded, store_.stringLiteral(name));
    const ClassMethod* method = object->info->findMethod(name);
    return method && method->type ? store_.memberType(*object, *method->owner, method->type) : nullptr;
}

// ─── Objects whose type arguments are not known ────────

const InstanceType& TypeChecker::openedType(const InstanceCheckExpr& check) {
    const InstanceType*& known = openedTypes_[&check];
    if (known) return *known;
    const ClassInfo& info = *check.symbol->classInfo;
    const Signature own = store_.withOwnParameters({.typeParameters = info.parameters, .result = store_.ownType(info)});
    openedParameters_.insert(own.typeParameters.begin(), own.typeParameters.end());
    known = typeAs<InstanceType>(own.result);
    return *known;
}

// Such a T only means something inside of the function. Two calls could return objects with different ones.
const Type* TypeChecker::withoutOpened(const Type* type) {
    const auto isOpened = [&](const Type* part) {
        return std::ranges::any_of(part->freeParameters, [&](const TypeParameter* parameter) {
            return openedParameters_.contains(parameter);
        });
    };
    if (!isOpened(type)) return type;
    return store_.mapMembers(type, [&](const Type* member) -> const Type* {
        if (!isOpened(member)) return member;
        const auto* object = typeAs<InstanceType>(member);
        while (object && isOpened(object)) object = store_.asAncestor(*object, *object->info->parent());
        return object ? object : store_.unknown();
    });
}

}
