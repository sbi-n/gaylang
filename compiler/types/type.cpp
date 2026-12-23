#include "compiler/types/type.h"

#include "compiler/types/template_types.h"
#include "compiler/types/type_operators.h"

#include <algorithm>
#include <bit>
#include <cstdint>
#include <iterator>
#include <set>
#include <utility>

namespace gay {

const Field* TableType::findField(const Type* key) const {
    const auto found = std::ranges::find(fields, key, &Field::key);
    return found == fields.end() ? nullptr : &*found;
}

const ClassInfo* ClassInfo::parent() const {
    return base ? base->info : nullptr;
}

bool ClassInfo::extends(const ClassInfo& other) const {
    for (const ClassInfo* info = this; info; info = info->parent()) {
        if (info == &other) return true;
    }
    return false;
}

const ClassField* ClassInfo::findField(std::string_view name) const {
    for (const ClassInfo* info = this; info; info = info->parent()) {
        const auto found = std::ranges::find(info->fields, name, &ClassField::name);
        if (found != info->fields.end()) return &*found;
    }
    return nullptr;
}

const ClassMethod* ClassInfo::findMethod(std::string_view name) const {
    for (const ClassInfo* info = this; info; info = info->parent()) {
        for (const ClassMethod& method : info->methods) {
            if (method.name == name && !method.isConstructor) return &method;
        }
    }
    return nullptr;
}

const ClassMethod* ClassInfo::findConstructor() const {
    for (const ClassInfo* info = this; info; info = info->parent()) {
        const auto found = std::ranges::find_if(info->methods, &ClassMethod::isConstructor);
        if (found != info->methods.end()) return &*found;
    }
    return nullptr;
}

const ClassMethod* ClassInfo::findUnwritten() const {
    for (const ClassInfo* info = this; info; info = info->parent()) {
        for (const ClassMethod& method : info->methods) {
            if (method.isAbstract && findMethod(method.name) == &method) return &method;
        }
    }
    return nullptr;
}

std::vector<const ClassField*> ClassInfo::publicFields() const {
    std::vector<const ClassField*> result = base ? parent()->publicFields() : std::vector<const ClassField*>();
    for (const ClassField& field : fields) {
        if (!field.isPrivate) result.push_back(&field);
    }
    return result;
}

bool isUnit(const Type* type) {
    return type->kind == TypeKind::Null || type->kind == TypeKind::BooleanLiteral ||
           type->kind == TypeKind::NumberLiteral || type->kind == TypeKind::StringLiteral;
}

// ─── Interning ─────────────────────────────────────────────

namespace {

// Tells types with different parts apart. The parts are unique themselves, so their addresses are enough.
class InternKey {
public:
    explicit InternKey(TypeKind kind) { add(static_cast<uint64_t>(kind)); }

    void add(uint64_t number) { text_.append(reinterpret_cast<const char*>(&number), sizeof number); }
    void add(const void* part) { add(static_cast<uint64_t>(reinterpret_cast<uintptr_t>(part))); }
    void add(const std::string& text) {
        add(static_cast<uint64_t>(text.size())); // so that no character in it can cause confusion
        text_ += text;
    }
    template <typename T>
    void add(const std::vector<T>& parts) {
        add(static_cast<uint64_t>(parts.size()));
        for (const T& part : parts) add(part);
    }
    void add(const Field& field) {
        add(field.key);
        add(field.type);
        add(static_cast<uint64_t>(field.isReadonly));
    }
    void add(const TupleElement& element) {
        add(element.type);
        add(static_cast<uint64_t>(element.isSpread));
    }

    std::string text() && { return std::move(text_); }

private:
    std::string text_;
};

template <TypeKind K>
void describe(InternKey&, const TypeNode<K>&) {}

void describe(InternKey& key, const BooleanLiteralType& type) { key.add(static_cast<uint64_t>(type.value)); }
void describe(InternKey& key, const NumberLiteralType& type) { key.add(std::bit_cast<uint64_t>(type.value)); }
void describe(InternKey& key, const StringLiteralType& type) { key.add(type.value); }
void describe(InternKey& key, const UnionType& type) { key.add(type.members); }
void describe(InternKey& key, const ParameterType& type) { key.add(type.parameter); }
void describe(InternKey& key, const KeyOfType& type) { key.add(type.object); }
void describe(InternKey& key, const ReadonlyType& type) { key.add(type.type); }
void describe(InternKey& key, const IntersectionType& type) { key.add(type.members); }
void describe(InternKey& key, const TupleType& type) { key.add(type.elements); }
void describe(InternKey& key, const LengthType& type) { key.add(type.type); }

void describe(InternKey& key, const TemplateType& type) {
    key.add(type.texts);
    key.add(type.types);
}

void describe(InternKey& key, const TableType& type) {
    key.add(static_cast<uint64_t>(type.extent));
    key.add(type.fields);
    if (!type.indexer) return;
    key.add(type.indexer->key);
    key.add(type.indexer->value);
    key.add(static_cast<uint64_t>(type.indexer->isReadonly));
}

void describe(InternKey& key, const FunctionType& type) {
    key.add(type.typeParameters);
    key.add(type.parameters);
    key.add(type.rest);
    key.add(type.result);
    if (!type.predicate) return;
    key.add(static_cast<uint64_t>(type.predicate->parameter));
    key.add(type.predicate->type);
    key.add(static_cast<uint64_t>(type.predicate->isExact));
    key.add(static_cast<uint64_t>(type.predicate->isInferred));
}

void describe(InternKey& key, const InstanceType& type) {
    key.add(type.info);
    key.add(type.arguments);
    key.add(static_cast<uint64_t>(type.isReadonly));
}

void describe(InternKey& key, const AliasType& type) {
    key.add(type.alias);
    key.add(type.arguments);
}

void describe(InternKey& key, const AccessType& type) {
    key.add(type.object);
    key.add(type.key);
    key.add(static_cast<uint64_t>(type.isHeld));
}

void describe(InternKey& key, const MappedType& type) {
    for (const void* part : std::initializer_list<const void*>{type.key, type.keys, type.name, type.value, type.source,
                                                               type.member}) {
        key.add(part);
    }
    key.add(static_cast<uint64_t>(type.optional));
    key.add(static_cast<uint64_t>(type.readonly));
}

void describe(InternKey& key, const ConditionalType& type) {
    for (const void* part : std::initializer_list<const void*>{type.subject, type.pattern, type.whenTrue, type.whenFalse,
                                                               type.member}) {
        key.add(part);
    }
    key.add(type.inferred);
}

void describe(InternKey& key, const TextCaseType& type) {
    key.add(static_cast<uint64_t>(type.textCase));
    key.add(type.text);
}

// ─── Free type parameters ────────────────────────────────

using ParameterSet = std::set<const TypeParameter*>;

void collect(ParameterSet& found, const Type* type) {
    if (type) found.insert(type->freeParameters.begin(), type->freeParameters.end());
}

void collect(ParameterSet& found, const std::vector<const Type*>& types) {
    for (const Type* type : types) collect(found, type);
}

// Adds what is free in parts that see the declared parameters.
void collectInside(ParameterSet& found, std::vector<const TypeParameter*> declared, std::vector<const Type*> parts) {
    ParameterSet inside;
    for (const TypeParameter* parameter : declared) {
        if (parameter) parts.push_back(parameter->bound);
    }
    collect(inside, parts);
    for (const TypeParameter* parameter : declared) inside.erase(parameter);
    found.merge(inside);
}

std::vector<const TypeParameter*> freeParametersOf(const Type& type) {
    ParameterSet found;
    switch (type.kind) {
        case TypeKind::Parameter: found.insert(typeAs<ParameterType>(&type)->parameter); break;
        case TypeKind::Alias: collect(found, typeAs<AliasType>(&type)->arguments); break;
        case TypeKind::Instance: collect(found, typeAs<InstanceType>(&type)->arguments); break;
        case TypeKind::Union: collect(found, typeAs<UnionType>(&type)->members); break;
        case TypeKind::Intersection: collect(found, typeAs<IntersectionType>(&type)->members); break;
        case TypeKind::Template: collect(found, typeAs<TemplateType>(&type)->types); break;
        case TypeKind::KeyOf: collect(found, typeAs<KeyOfType>(&type)->object); break;
        case TypeKind::Readonly: collect(found, typeAs<ReadonlyType>(&type)->type); break;
        case TypeKind::TextCase: collect(found, typeAs<TextCaseType>(&type)->text); break;
        case TypeKind::Length: collect(found, typeAs<LengthType>(&type)->type); break;
        case TypeKind::Access:
            collect(found, typeAs<AccessType>(&type)->object);
            collect(found, typeAs<AccessType>(&type)->key);
            break;
        case TypeKind::Tuple:
            for (const TupleElement& element : typeAs<TupleType>(&type)->elements) collect(found, element.type);
            break;
        case TypeKind::Table: {
            const auto& table = *typeAs<TableType>(&type);
            for (const Field& field : table.fields) collect(found, field.type);
            if (table.indexer) collect(found, {table.indexer->key, table.indexer->value});
            break;
        }
        case TypeKind::Function: {
            const auto& function = *typeAs<FunctionType>(&type);
            std::vector<const Type*> parts = function.parameters;
            parts.push_back(function.rest);
            parts.push_back(function.result);
            if (function.predicate) parts.push_back(function.predicate->type);
            collectInside(found, function.typeParameters, std::move(parts));
            break;
        }
        case TypeKind::Mapped: {
            const auto& mapped = *typeAs<MappedType>(&type);
            collectInside(found, {mapped.key, mapped.member}, {mapped.keys, mapped.name, mapped.value});
            collect(found, mapped.source);
            break;
        }
        case TypeKind::Conditional: {
            const auto& condition = *typeAs<ConditionalType>(&type);
            std::vector<const TypeParameter*> declared = condition.inferred;
            declared.push_back(condition.member);
            collectInside(found, std::move(declared), {condition.pattern, condition.whenTrue, condition.whenFalse});
            collect(found, condition.subject);
            break;
        }
        default: break;
    }
    return {found.begin(), found.end()};
}

}

template <typename T>
const T* TypeStore::intern(T type) {
    InternKey key(T::Kind);
    describe(key, type);
    auto& slot = types_[std::move(key).text()];
    if (!slot) {
        type.freeParameters = freeParametersOf(type);
        slot = std::make_unique<T>(std::move(type));
    }
    return static_cast<const T*>(slot.get());
}

// TypeOperators creates these directly, if an operator has to wait.
template const KeyOfType* TypeStore::intern(KeyOfType);
template const AccessType* TypeStore::intern(AccessType);
template const ReadonlyType* TypeStore::intern(ReadonlyType);
template const IntersectionType* TypeStore::intern(IntersectionType);
template const TupleType* TypeStore::intern(TupleType);
template const MappedType* TypeStore::intern(MappedType);
template const ConditionalType* TypeStore::intern(ConditionalType);
template const TextCaseType* TypeStore::intern(TextCaseType);
template const LengthType* TypeStore::intern(LengthType);

// ─── Creation ─────────────────────────────────────────────

TypeStore::TypeStore() : operators_(std::make_unique<TypeOperators>(*this)) {
    error_ = intern(TypeNode<TypeKind::Error>());
    never_ = intern(TypeNode<TypeKind::Never>());
    unknown_ = intern(TypeNode<TypeKind::Unknown>());
    dynamic_ = intern(TypeNode<TypeKind::Dynamic>());
    null_ = intern(TypeNode<TypeKind::Null>());
    number_ = intern(TypeNode<TypeKind::Number>());
    string_ = intern(TypeNode<TypeKind::String>());
    buffer_ = intern(TypeNode<TypeKind::Buffer>());
    dynamicTable_ = intern(TypeNode<TypeKind::DynamicTable>());
    // 게이부울 is the union of 찐 and 구라, so that one of them can be filtered out.
    UnionType boolean;
    boolean.members = {booleanLiteral(true), booleanLiteral(false)};
    boolean_ = intern(std::move(boolean));

    TableType outline;
    outline.indexer = Indexer{dynamic_, dynamic_};
    dynamicOutline_ = intern(std::move(outline));
    anyTable_ = table({}, std::nullopt);
    unknownTable_ = table({}, Indexer{unknown_, unknown_, true});
    anyFunction_ = function({.rest = never_, .result = unknown_});
    objectClass_.name = "게익체";
    objectClass_.areMembersKnown = true;
    anyObject_ = instance(&objectClass_, {});
    nonNullMember_ = newParameter("T");
    named_ = {{"게이숫자", number_}, {"게이문자열", string_}, {"게이부울", boolean_}, {"게이버퍼", buffer_},
              {"모름", unknown_},     {"아무거나", dynamic_},  {"절대", never_}};
}

TypeStore::~TypeStore() = default;

const Type* TypeStore::booleanLiteral(bool value) {
    BooleanLiteralType type;
    type.value = value;
    return intern(std::move(type));
}

const Type* TypeStore::numberLiteral(double value) {
    if (value != value) return number_;
    NumberLiteralType type;
    type.value = value == 0 ? 0 : value; // -0 and 0 are the same value
    return intern(std::move(type));
}

const Type* TypeStore::stringLiteral(const std::string& value) {
    StringLiteralType type;
    type.value = value;
    return intern(std::move(type));
}

namespace {

// Also sees through a name, as in `유형 값 = 아무거나`.
bool isDynamic(const Type* type) {
    std::set<const Type*> visited;
    while (const auto* reference = typeAs<AliasType>(type)) {
        if (!reference->alias->body || !visited.insert(type).second) return false;
        type = reference->alias->body;
    }
    return type->kind == TypeKind::Dynamic;
}

}

const Type* TypeStore::table(std::vector<Field> fields, std::optional<Indexer> indexer, Extent extent) {
    if (indexer) {
        const bool holdsAnything = fields.empty() && isDynamic(indexer->key) && isDynamic(indexer->value);
        if (holdsAnything && !indexer->isReadonly) return dynamicTable_;
        if (extent == Extent::Closed) extent = Extent::Open; // means the same
        // Reading adds the 보추 anyway. Names stay closed here, since they may not be declared completely yet.
        if (indexer->value == null_) indexer->value = never_;
        if (const auto* value = typeAs<UnionType>(indexer->value); value && std::ranges::contains(value->members, null_)) {
            std::vector<const Type*> rest;
            std::ranges::remove_copy(value->members, std::back_inserter(rest), null_);
            indexer->value = unionOf(rest);
        }
    }
    TableType type;
    type.fields = std::move(fields);
    type.indexer = indexer;
    type.extent = extent;
    return intern(std::move(type));
}

const Type* TypeStore::list(const Type* element, bool isReadonly) {
    return table({}, Indexer{number_, element, isReadonly});
}

const Type* TypeStore::function(Signature signature) {
    // If it is known what `...P` stands for, those become normal parameters.
    if (const auto* rest = signature.rest ? typeAs<TableType>(signature.rest) : nullptr) {
        for (const Field& field : rest->fields) signature.parameters.push_back(field.type);
        if (!rest->indexer) {
            signature.rest = nullptr;
        } else if (!rest->fields.empty() || rest->indexer->isReadonly) {
            signature.rest = list(rest->indexer->value);
        }
    }
    FunctionType type;
    static_cast<Signature&>(type) = std::move(signature);
    return intern(std::move(type));
}

const InstanceType* TypeStore::instance(const ClassInfo* info, std::vector<const Type*> arguments, bool isReadonly) {
    InstanceType type;
    type.info = info;
    type.arguments = std::move(arguments);
    type.isReadonly = isReadonly && info != &objectClass_; // it has nothing that could change
    return intern(std::move(type));
}

const InstanceType* TypeStore::ownType(const ClassInfo& info) {
    std::vector<const Type*> arguments;
    for (const TypeParameter* parameter : info.parameters) arguments.push_back(this->parameter(parameter));
    return instance(&info, std::move(arguments));
}

const Type* TypeStore::parameter(const TypeParameter* parameter) {
    ParameterType type;
    type.parameter = parameter;
    return intern(std::move(type));
}

const Type* TypeStore::alias(TypeAlias* alias, std::vector<const Type*> arguments) {
    AliasType type;
    type.alias = alias;
    type.arguments = std::move(arguments);
    return intern(std::move(type));
}

TypeParameter* TypeStore::newParameter(std::string name) {
    return &parameters_.emplace_back(TypeParameter{std::move(name)});
}

TypeAlias* TypeStore::newAlias(std::string name) {
    return &aliases_.emplace_back(TypeAlias{std::move(name)});
}

namespace {

// Whether 아무거나 already includes the type
bool isPlain(const Type* type) {
    return isUnit(type) || type->kind == TypeKind::Number || type->kind == TypeKind::String ||
           type->kind == TypeKind::Template || type->kind == TypeKind::Buffer ||
           type->kind == TypeKind::DynamicTable || type->kind == TypeKind::Instance;
}

}

const Type* TypeStore::unionOf(const std::vector<const Type*>& members) {
    std::vector<const Type*> flat;
    std::unordered_set<const Type*> seen;
    const std::function<void(const Type*)> add = [&](const Type* type) {
        if (const auto* nested = typeAs<UnionType>(type)) {
            for (const Type* member : nested->members) add(member);
        } else if (type != never_ && seen.insert(type).second) {
            flat.push_back(type);
        }
    };
    for (const Type* member : members) add(member);

    if (seen.contains(error_)) return error_;
    if (seen.contains(unknown_)) return unknown_;

    const bool hasNumber = seen.contains(number_);
    const bool hasString = seen.contains(string_);
    const bool hasDynamic = seen.contains(dynamic_);
    const auto isPartOfOther = [&](const Type* type) { // `T | (T & X)` is T
        const auto* parts = typeAs<IntersectionType>(type);
        return parts && std::ranges::any_of(parts->members, [&](const Type* part) { return seen.contains(part); });
    };
    std::erase_if(flat, [&](const Type* type) {
        return isPartOfOther(type) || (hasNumber && type->kind == TypeKind::NumberLiteral) ||
               (hasString && (type->kind == TypeKind::StringLiteral || type->kind == TypeKind::Template)) ||
               (hasDynamic && isPlain(type));
    });

    if (flat.empty()) return never_;
    if (flat.size() == 1) return flat.front();
    if (flat.size() == 2 && flat[0]->kind == TypeKind::BooleanLiteral && flat[1]->kind == TypeKind::BooleanLiteral) {
        return boolean_;
    }
    UnionType type;
    type.members = std::move(flat);
    return intern(std::move(type));
}

// ─── Operators ────────────────────────────────────────────

namespace {

// Whether the outline can be seen without looking behind a name
bool isVisible(const Type* type) {
    if (const auto* unionType = typeAs<UnionType>(type)) return std::ranges::all_of(unionType->members, isVisible);
    return type->kind <= TypeKind::Parameter;
}

}

const Type* TypeStore::templateOf(std::vector<std::string> texts, std::vector<const Type*> types) {
    TemplateType type;
    type.texts = std::move(texts);
    type.types = std::move(types);
    return std::ranges::all_of(type.types, isVisible) ? templates::simplify(*this, type) : intern(std::move(type));
}

const Type* TypeStore::keep(TemplateType simplified) {
    return intern(std::move(simplified));
}

const Type* TypeStore::keyOf(const Type* object) {
    if (isVisible(object)) return operators_->keyOf(object);
    KeyOfType type;
    type.object = object;
    return intern(std::move(type));
}

const Type* TypeStore::access(const Type* object, const Type* key, bool isHeld) {
    if (isVisible(object) && isVisible(key)) return operators_->access(object, key, isHeld);
    AccessType type;
    type.object = object;
    type.key = key;
    type.isHeld = isHeld;
    return intern(std::move(type));
}

const Type* TypeStore::readonly(const Type* type) {
    if (isVisible(type)) return operators_->readonly(type);
    ReadonlyType waiting;
    waiting.type = type;
    return intern(std::move(waiting));
}

const Type* TypeStore::writable(const Type* type) {
    std::vector<const Type*> members;
    bool isChanged = false;
    for (const Type* member : membersOf(expand(type))) {
        if (const auto* waiting = typeAs<ReadonlyType>(member)) {
            member = waiting->type;
            isChanged = true;
        } else if (const auto* table = typeAs<TableType>(member)) {
            std::vector<Field> fields = table->fields;
            std::optional<Indexer> indexer = table->indexer;
            for (Field& field : fields) isChanged |= std::exchange(field.isReadonly, false);
            if (indexer) isChanged |= std::exchange(indexer->isReadonly, false);
            member = this->table(std::move(fields), indexer, table->extent);
        } else if (const auto* object = typeAs<InstanceType>(member)) {
            isChanged |= object->isReadonly;
            member = instance(object->info, object->arguments);
        }
        members.push_back(member);
    }
    return isChanged ? unionOf(members) : type;
}

const Type* TypeStore::intersection(std::vector<const Type*> members) {
    // Two tables may have the same field, whose types must be compared then. So this always waits.
    if (members.size() == 1) return members.front();
    IntersectionType type;
    type.members = std::move(members);
    return intern(std::move(type));
}

const Type* TypeStore::tuple(std::vector<TupleElement> elements) {
    TupleType type;
    type.elements = std::move(elements);
    const bool isKnown = std::ranges::all_of(type.elements, [](const TupleElement& element) {
        return !element.isSpread || isVisible(element.type);
    });
    return isKnown ? operators_->tuple(type.elements) : intern(std::move(type));
}

const Type* TypeStore::mapped(Mapping mapping) {
    MappedType type;
    static_cast<Mapping&>(type) = mapping;
    return intern(std::move(type));
}

const Type* TypeStore::conditional(Condition condition) {
    ConditionalType type;
    static_cast<Condition&>(type) = std::move(condition);
    return intern(std::move(type));
}

const Type* TypeStore::textCase(TextCase textCase, const Type* text) {
    if (isVisible(text)) return operators_->textCase(textCase, text);
    TextCaseType type;
    type.textCase = textCase;
    type.text = text;
    return intern(std::move(type));
}

const Type* TypeStore::length(const Type* type) {
    if (isVisible(type)) return operators_->length(type);
    LengthType waiting;
    waiting.type = type;
    return intern(std::move(waiting));
}

// ─── Substitution ─────────────────────────────────────────

// Replaces type parameters. Operators are only computed if that needs no name to be looked up. The branches of a
// condition must wait in any case, because the one that is not taken may lead to an endless type.
const Type* TypeStore::substitute(const Type* type, const Substitution& substitution) {
    Substitution relevant;
    for (const TypeParameter* parameter : type->freeParameters) {
        if (const auto found = substitution.find(parameter); found != substitution.end()) relevant.insert(*found);
    }
    if (relevant.empty()) return type;

    const auto apply = [&](const Type* part) { return substitute(part, relevant); };
    const auto applyAll = [](const std::vector<const Type*>& parts, const auto& applyOne) {
        std::vector<const Type*> result;
        for (const Type* part : parts) result.push_back(applyOne(part));
        return result;
    };

    switch (type->kind) {
        case TypeKind::Parameter: return relevant.begin()->second;
        case TypeKind::Alias: {
            const auto* source = typeAs<AliasType>(type);
            return alias(source->alias, applyAll(source->arguments, apply));
        }
        case TypeKind::Instance: {
            const auto* source = typeAs<InstanceType>(type);
            return instance(source->info, applyAll(source->arguments, apply), source->isReadonly);
        }
        case TypeKind::Union: return unionOf(applyAll(typeAs<UnionType>(type)->members, apply));
        case TypeKind::Intersection: return intersection(applyAll(typeAs<IntersectionType>(type)->members, apply));
        case TypeKind::Template: {
            const auto* source = typeAs<TemplateType>(type);
            return templateOf(source->texts, applyAll(source->types, apply));
        }
        case TypeKind::KeyOf: return keyOf(apply(typeAs<KeyOfType>(type)->object));
        case TypeKind::Readonly: return readonly(apply(typeAs<ReadonlyType>(type)->type));
        case TypeKind::TextCase: {
            const auto* source = typeAs<TextCaseType>(type);
            return textCase(source->textCase, apply(source->text));
        }
        case TypeKind::Length: return length(apply(typeAs<LengthType>(type)->type));
        case TypeKind::Access: {
            const auto* source = typeAs<AccessType>(type);
            return access(apply(source->object), apply(source->key), source->isHeld);
        }
        case TypeKind::Tuple: {
            std::vector<TupleElement> elements = typeAs<TupleType>(type)->elements;
            for (TupleElement& element : elements) element.type = apply(element.type);
            return tuple(std::move(elements));
        }
        case TypeKind::Table: {
            const auto* source = typeAs<TableType>(type);
            std::vector<Field> fields = source->fields;
            for (Field& field : fields) field.type = apply(field.type);
            std::optional<Indexer> indexer = source->indexer;
            if (indexer) indexer = Indexer{apply(indexer->key), apply(indexer->value), indexer->isReadonly};
            return table(std::move(fields), indexer, source->extent);
        }
        case TypeKind::Function: {
            Signature signature = *typeAs<FunctionType>(type);
            const Rebinding inner = rebind(signature.typeParameters, relevant);
            const auto applyInside = [&](const Type* part) { return part ? substitute(part, inner.substitution) : nullptr; };
            signature.typeParameters = inner.parameters;
            signature.parameters = applyAll(signature.parameters, applyInside);
            signature.rest = applyInside(signature.rest);
            signature.result = applyInside(signature.result);
            if (signature.predicate) signature.predicate->type = applyInside(signature.predicate->type);
            return function(std::move(signature));
        }
        case TypeKind::Mapped: {
            Mapping mapping = *typeAs<MappedType>(type);
            std::vector<const TypeParameter*> declared{mapping.key};
            if (mapping.member) declared.push_back(mapping.member);
            const Rebinding inner = rebind(declared, relevant);
            const auto applyInside = [&](const Type* part) { return part ? substitute(part, inner.substitution) : nullptr; };
            mapping.source = mapping.source ? apply(mapping.source) : nullptr;
            mapping.key = inner.parameters.front();
            if (mapping.member) mapping.member = inner.parameters.back();
            mapping.keys = applyInside(mapping.keys);
            mapping.name = applyInside(mapping.name);
            mapping.value = applyInside(mapping.value);
            return mapped(mapping);
        }
        case TypeKind::Conditional: {
            Condition condition = *typeAs<ConditionalType>(type);
            std::vector<const TypeParameter*> declared = condition.inferred;
            if (condition.member) declared.push_back(condition.member);
            Rebinding inner = rebind(declared, relevant);
            const auto applyInside = [&](const Type* part) { return substitute(part, inner.substitution); };
            condition.subject = apply(condition.subject);
            condition.pattern = applyInside(condition.pattern);
            condition.whenTrue = applyInside(condition.whenTrue);
            condition.whenFalse = applyInside(condition.whenFalse);
            if (condition.member) {
                condition.member = inner.parameters.back();
                inner.parameters.pop_back();
            }
            condition.inferred = std::move(inner.parameters);
            return conditional(std::move(condition));
        }
        default: return type;
    }
}

// Prepares a substitution for the inside of a type that declares parameters itself, like the U of `<U: T>(x: U) => T`.
// Such a parameter becomes a copy if its bound changes, or if it could be confused with one that is put in.
TypeStore::Rebinding TypeStore::rebind(const std::vector<const TypeParameter*>& parameters, Substitution substitution) {
    for (const TypeParameter* parameter : parameters) substitution.erase(parameter);
    if (substitution.empty()) return {parameters, {}};

    std::vector<const Type*> bounds;
    bool hasNewBound = false;
    for (const TypeParameter* parameter : parameters) {
        bounds.push_back(parameter->bound ? substitute(parameter->bound, substitution) : nullptr);
        hasNewBound |= bounds.back() != parameter->bound;
    }
    const auto isConfusing = [&](const TypeParameter* parameter) {
        return std::ranges::any_of(substitution, [&](const auto& entry) {
            return std::ranges::contains(entry.second->freeParameters, parameter);
        });
    };
    if (!hasNewBound && std::ranges::none_of(parameters, isConfusing)) return {parameters, std::move(substitution)};
    for (int round = 0;; round++) {
        Rebinding copy = copyOf(parameters, bounds, round, substitution);
        if (std::ranges::none_of(copy.parameters, isConfusing)) return copy;
    }
}

TypeStore::Rebinding TypeStore::copyOf(const std::vector<const TypeParameter*>& parameters,
                                       const std::vector<const Type*>& bounds, int round, const Substitution& substitution) {
    const auto [entry, isNew] = copies_.try_emplace(CopyKey{parameters, bounds, round});
    std::vector<TypeParameter*> created;
    if (isNew) {
        for (const TypeParameter* parameter : parameters) {
            TypeParameter* copy = created.emplace_back(newParameter(parameter->name));
            copy->original = parameter;
            entry->second.push_back(copy);
        }
    }
    Rebinding result{entry->second, substitution};
    for (size_t i = 0; i < parameters.size(); i++) {
        result.substitution[parameters[i]] = parameter(result.parameters[i]);
    }
    for (size_t i = 0; i < created.size(); i++) {
        if (parameters[i]->bound) created[i]->bound = substitute(parameters[i]->bound, result.substitution);
    }
    return result;
}

Signature TypeStore::withFreshParameters(const Signature& signature) {
    std::vector<const Type*> bounds;
    for (const TypeParameter* parameter : signature.typeParameters) bounds.push_back(parameter->bound);
    return renamed(signature, copyOf(signature.typeParameters, bounds, 0, {}));
}

Signature TypeStore::withOwnParameters(const Signature& signature) {
    std::vector<TypeParameter*> created;
    Rebinding own;
    for (const TypeParameter* parameter : signature.typeParameters) {
        created.push_back(newParameter(parameter->name));
        own.parameters.push_back(created.back());
        own.substitution[parameter] = this->parameter(created.back());
    }
    for (size_t i = 0; i < created.size(); i++) {
        if (const Type* bound = signature.typeParameters[i]->bound) created[i]->bound = substitute(bound, own.substitution);
    }
    return renamed(signature, own);
}

Signature TypeStore::renamed(Signature signature, const Rebinding& names) {
    signature.typeParameters.clear();
    Signature result = *typeAs<FunctionType>(substitute(function(std::move(signature)), names.substitution));
    result.typeParameters = names.parameters;
    return result;
}

const Type* TypeStore::openBranch(const ConditionalType& condition, const Type* branch) {
    if (!condition.member || !std::ranges::contains(branch->freeParameters, condition.member)) return branch;
    const TypeParameter*& member = openMembers_[&condition];
    if (!member) {
        TypeParameter* created = newParameter(condition.member->name);
        created->bound = condition.subject;
        member = created;
    }
    return substitute(branch, {{condition.member, parameter(member)}});
}

// ─── Objects ───────────────────────────────────────────────

namespace {

Substitution argumentsOf(const InstanceType& object) {
    Substitution known;
    for (size_t i = 0; i < object.arguments.size(); i++) known[object.info->parameters[i]] = object.arguments[i];
    return known;
}

}

const InstanceType* TypeStore::asAncestor(const InstanceType& object, const ClassInfo& ancestor) {
    const InstanceType* current = &object;
    while (current->info != &ancestor) {
        if (!current->info->base) return nullptr;
        current = typeAs<InstanceType>(substitute(current->info->base, argumentsOf(*current)));
    }
    return object.isReadonly ? instance(current->info, current->arguments, true) : current;
}

const Type* TypeStore::memberType(const InstanceType& object, const ClassInfo& owner, const Type* declared) {
    if (declared->freeParameters.empty()) return declared;
    const InstanceType* seen = asAncestor(object, owner);
    return seen ? substitute(declared, argumentsOf(*seen)) : declared;
}

const TableType* TypeStore::outlineOf(const InstanceType& object) {
    std::vector<const ClassInfo*> line; // from the oldest parent
    for (const ClassInfo* info = object.info; info; info = info->parent()) line.insert(line.begin(), info);

    std::vector<Field> fields;
    for (const ClassInfo* info : line) {
        if (!info->areMembersKnown) return nullptr;
        for (const ClassField& field : info->fields) {
            if (field.isPrivate) continue;
            if (!field.type) return nullptr;
            const bool isReadonly = field.isReadonly || object.isReadonly;
            fields.push_back({stringLiteral(field.name), memberType(object, *info, field.type), isReadonly});
        }
    }
    return typeAs<TableType>(table(std::move(fields), std::nullopt));
}

// ─── Small helpers ───────────────────────────────────────

const TableType* TypeStore::asTable(const Type* expanded) const {
    return expanded == dynamicTable_ ? dynamicOutline_ : typeAs<TableType>(expanded);
}

const Type* TypeStore::mapMembers(const Type* type, const std::function<const Type*(const Type*)>& replace) {
    const auto* unionType = typeAs<UnionType>(type);
    std::vector<const Type*> result;
    bool hasChanged = false;
    for (const Type* part : unionType ? unionType->members : std::vector{type}) {
        const std::vector<const Type*> members = membersOf(part);
        std::vector<const Type*> replaced;
        std::ranges::transform(members, std::back_inserter(replaced), replace);
        if (replaced == members) {
            result.push_back(part);
        } else {
            hasChanged = true;
            result.insert(result.end(), replaced.begin(), replaced.end());
        }
    }
    return hasChanged ? unionOf(result) : type;
}

const Type* TypeStore::filter(const Type* type, const std::function<bool(const Type*)>& keep) {
    return mapMembers(type, [&](const Type* member) { return keep(member) ? member : never_; });
}

const Type* TypeStore::narrow(const Type* type, const std::function<bool(const Type*)>& keep) {
    return mapMembers(type, [&](const Type* member) {
        if (!isOpaque(member)) return keep(member) ? member : never_;
        const std::vector<const Type*> shapes = shapesOf(member);
        std::vector<const Type*> kept;
        std::ranges::copy_if(shapes, std::back_inserter(kept), keep);
        if (kept.empty() || kept.size() == shapes.size()) return kept.empty() ? never_ : member;
        return expand(intersection({member, unionOf(kept)}));
    });
}

const Type* TypeStore::withoutNull(const Type* type) {
    return filter(type, [&](const Type* member) { return member != null_; });
}

const Type* TypeStore::nonNull(const Type* type) {
    return mapMembers(type, [&](const Type* member) {
        if (!isOpaque(member)) return member == null_ ? never_ : member;
        std::vector<const Type*> shapes = shapesOf(member);
        const bool isHidden = std::ranges::contains(shapes, unknown_);
        const bool hasNull = std::erase(shapes, null_) > 0;
        if (!isHidden && !hasNull) return member;
        if (!isHidden && shapes.size() < 2) return shapes.empty() ? never_ : expand(intersection({member, shapes.front()}));
        Condition condition;
        condition.subject = member;
        condition.pattern = null_;
        condition.whenTrue = never_;
        condition.whenFalse = parameter(nonNullMember_);
        condition.member = nonNullMember_;
        return expand(conditional(std::move(condition)));
    });
}

bool TypeStore::admitsNull(const Type* type) {
    return std::ranges::any_of(membersOf(type), [](const Type* member) {
        return member->kind == TypeKind::Null || member->kind == TypeKind::Unknown ||
               member->kind == TypeKind::Dynamic || member->kind == TypeKind::Error;
    });
}

const Type* TypeStore::widenLiterals(const Type* type) {
    switch (type->kind) {
        case TypeKind::NumberLiteral: return number_;
        case TypeKind::StringLiteral: return string_;
        case TypeKind::BooleanLiteral: return boolean_;
        case TypeKind::Union: {
            std::vector<const Type*> members;
            for (const Type* member : typeAs<UnionType>(type)->members) members.push_back(widenLiterals(member));
            return unionOf(members);
        }
        default: return type;
    }
}

const Type* TypeStore::withoutInferredPredicates(const Type* type) {
    std::vector<const Type*> members;
    bool isChanged = false;
    for (const Type* member : membersOf(type)) {
        const auto* known = typeAs<FunctionType>(member);
        if (known && known->predicate && known->predicate->isInferred) {
            Signature signature = *known;
            signature.predicate.reset();
            member = function(std::move(signature));
            isChanged = true;
        }
        members.push_back(member);
    }
    return isChanged ? unionOf(std::move(members)) : type;
}

const Type* TypeStore::withoutFreshness(const Type* type) {
    if (const auto* source = typeAs<TableType>(type); source && source->extent == Extent::Fresh) {
        const bool isTuple = !source->indexer && !source->fields.empty() && isListLike(*source);
        return table(source->fields, source->indexer, isTuple ? Extent::Closed : Extent::Open);
    }
    if (const auto* unionType = typeAs<UnionType>(type)) {
        std::vector<const Type*> members;
        for (const Type* member : unionType->members) members.push_back(withoutFreshness(member));
        return unionOf(members);
    }
    return type;
}

}
