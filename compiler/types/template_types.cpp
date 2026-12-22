#include "compiler/types/template_types.h"

#include "support/numeric.h"
#include "support/utf8.h"

#include <algorithm>

namespace gay::templates {

namespace {

constexpr size_t MaxVariants = 100'000;

bool isString(const Type* type) {
    return type->kind == TypeKind::String || type->kind == TypeKind::Unknown || type->kind == TypeKind::Dynamic;
}

// The text that a value of a unit type becomes in a string
std::optional<std::string> textOf(const Type* type) {
    if (const auto* text = typeAs<StringLiteralType>(type)) return text->value;
    if (const auto* number = typeAs<NumberLiteralType>(type)) return numeric::format(number->value);
    if (const auto* boolean = typeAs<BooleanLiteralType>(type)) return boolean->value ? "찐" : "구라";
    if (type->kind == TypeKind::Null) return "보추";
    return std::nullopt;
}

std::optional<double> numberOf(const std::string& text) {
    const std::optional<double> value = numeric::parse(text);
    return value && numeric::format(*value) == text ? value : std::nullopt;
}

// Every text type in the form of a template
TemplateType partsOf(TypeStore& store, const Type* text) {
    if (const auto* parts = typeAs<TemplateType>(text)) return *parts;
    TemplateType parts;
    if (const auto* literal = typeAs<StringLiteralType>(text)) {
        parts.texts = {literal->value};
    } else {
        parts.texts = {"", ""};
        parts.types = {store.string()};
    }
    return parts;
}

}

const Type* simplify(TypeStore& store, const TemplateType& type) {
    size_t variantCount = 1;
    for (const Type* placeholder : type.types) {
        const auto* choices = typeAs<UnionType>(placeholder);
        if (choices) variantCount *= choices->members.size();
        if (variantCount > MaxVariants) {
            store.reportTooLarge(store.string());
            return store.string();
        }
    }
    for (size_t i = 0; i < type.types.size(); i++) {
        const auto* choices = typeAs<UnionType>(type.types[i]);
        if (!choices) continue;
        std::vector<const Type*> variants;
        for (const Type* choice : choices->members) {
            TemplateType variant = type;
            variant.types[i] = choice;
            variants.push_back(simplify(store, variant));
        }
        return store.unionOf(variants);
    }

    TemplateType result;
    result.texts = {type.texts.front()};
    for (size_t i = 0; i < type.types.size(); i++) {
        const Type* placeholder = type.types[i];
        const std::string& following = type.texts[i + 1];
        if (placeholder == store.never() || placeholder == store.error()) return placeholder;
        if (const auto text = textOf(placeholder)) {
            result.texts.back() += *text + following;
        } else if (const auto* nested = typeAs<TemplateType>(placeholder)) {
            result.texts.back() += nested->texts.front();
            result.texts.insert(result.texts.end(), nested->texts.begin() + 1, nested->texts.end());
            result.types.insert(result.types.end(), nested->types.begin(), nested->types.end());
            result.texts.back() += following;
        } else {
            const bool isKnown = placeholder->kind == TypeKind::Number || TypeStore::isOpaque(placeholder);
            const Type* kept = isKnown ? placeholder : store.string();
            const bool repeatsString = kept == store.string() && !result.types.empty() &&
                                       result.types.back() == kept && result.texts.back().empty();
            if (repeatsString) {
                result.texts.back() = following;
            } else {
                result.types.push_back(kept);
                result.texts.push_back(following);
            }
        }
    }
    if (result.types.empty()) return store.stringLiteral(result.texts.front());
    const bool isPlain = result.types.size() == 1 && result.texts.front().empty() && result.texts.back().empty();
    if (isPlain && result.types.front() == store.string()) return store.string();
    return store.keep(std::move(result));
}

// ─── Upper and lower case ───────────────────────────────

namespace {

std::string changed(TextCase textCase, std::string text) {
    const bool isUpper = textCase == TextCase::Upper || textCase == TextCase::UpperFirst;
    const bool isFirstOnly = textCase == TextCase::UpperFirst || textCase == TextCase::LowerFirst;
    for (char& c : text) {
        if (isUpper && c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
        if (!isUpper && c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
        if (isFirstOnly) break;
    }
    return text;
}

}

const Type* changeCase(TypeStore& store, TextCase textCase, const Type* text) {
    if (const auto* literal = typeAs<StringLiteralType>(text)) return store.stringLiteral(changed(textCase, literal->value));
    const auto* source = typeAs<TemplateType>(text);
    if (!source) return store.string();

    TemplateType result = *source;
    if (textCase == TextCase::UpperFirst || textCase == TextCase::LowerFirst) {
        // If a placeholder comes first, it may be empty, and then the change would be in the text behind it.
        if (result.texts.front().empty()) return store.string();
        result.texts.front() = changed(textCase, std::move(result.texts.front()));
        return simplify(store, result);
    }
    for (std::string& part : result.texts) part = changed(textCase, std::move(part));
    for (const Type*& placeholder : result.types) {
        placeholder = TypeStore::isOpaque(placeholder) ? store.textCase(textCase, placeholder) : store.string();
    }
    return simplify(store, result);
}

// ─── Matching ───────────────────────────────────────────────

std::optional<std::vector<const Type*>> match(TypeStore& store, const Type* text, const TemplateType& pattern) {
    TemplateType source = partsOf(store, text);
    const std::string& prefix = pattern.texts.front();
    const std::string& suffix = pattern.texts.back();
    const bool isLiteral = source.texts.size() == 1;
    if (isLiteral && source.texts.front().size() < prefix.size() + suffix.size()) return std::nullopt;
    if (!source.texts.front().starts_with(prefix) || !source.texts.back().ends_with(suffix)) return std::nullopt;
    source.texts.back().resize(source.texts.back().size() - suffix.size());

    std::vector<const Type*> matches;
    size_t part = 0; // the position in the source: a text and an offset in it
    size_t offset = prefix.size();
    const auto takeUntil = [&](size_t endPart, size_t endOffset) {
        TemplateType taken;
        for (size_t i = part; i <= endPart; i++) {
            const size_t begin = i == part ? offset : 0;
            const size_t end = i == endPart ? endOffset : source.texts[i].size();
            taken.texts.push_back(source.texts[i].substr(begin, end - begin));
            if (i < endPart) taken.types.push_back(source.types[i]);
        }
        matches.push_back(simplify(store, taken));
        part = endPart;
        offset = endOffset;
    };
    for (size_t i = 1; i + 1 < pattern.texts.size(); i++) {
        const std::string& separator = pattern.texts[i];
        if (!separator.empty()) {
            size_t endPart = part;
            size_t found = source.texts[endPart].find(separator, offset);
            while (found == std::string::npos) {
                if (++endPart == source.texts.size()) return std::nullopt;
                found = source.texts[endPart].find(separator);
            }
            takeUntil(endPart, found);
            offset += separator.size();
        } else if (offset < source.texts[part].size()) {
            takeUntil(part, offset + utf8::decode(source.texts[part], offset).length);
        } else if (part + 1 < source.texts.size()) {
            takeUntil(part + 1, 0);
        } else {
            return std::nullopt;
        }
    }
    takeUntil(source.texts.size() - 1, source.texts.back().size());
    return matches;
}

bool isSubtype(TypeStore& store, const Type* text, const TemplateType& pattern) {
    const auto matches = match(store, text, pattern);
    if (!matches) return false;
    for (size_t i = 0; i < matches->size(); i++) {
        const Type* placeholder = pattern.types[i];
        const Type* found = (*matches)[i];
        if (isString(placeholder)) continue;
        const auto* literal = typeAs<StringLiteralType>(found);
        const auto* nested = typeAs<TemplateType>(found);
        const bool isSame = nested && nested->types.size() == 1 && nested->types.front() == placeholder &&
                            nested->texts.front().empty() && nested->texts.back().empty();
        const bool isNumber = placeholder->kind == TypeKind::Number && literal && numberOf(literal->value);
        if (!isSame && !isNumber) return false;
    }
    return true;
}

const Type* readAs(TypeStore& store, const Type* text, const Type* bound) {
    if (!bound) return text;
    const std::vector<const Type*> shapes = store.shapesOf(bound);
    const auto accepts = [&](auto predicate) { return std::ranges::any_of(shapes, predicate); };
    if (accepts(isString)) return text;

    const auto* literal = typeAs<StringLiteralType>(text);
    if (literal) {
        for (const Type* shape : shapes) {
            if (shape == text) return text;
            if (textOf(shape) == literal->value) return shape;
        }
        const auto number = numberOf(literal->value);
        if (number && accepts([](const Type* shape) { return shape->kind == TypeKind::Number; })) {
            return store.numberLiteral(*number);
        }
    }
    const auto* nested = typeAs<TemplateType>(text);
    const bool isWhole = nested && nested->types.size() == 1 && nested->texts.front().empty() && nested->texts.back().empty();
    return isWhole ? nested->types.front() : text; // `${게이숫자}` is any 게이숫자
}

}
