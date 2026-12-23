#include "vm/inspect.h"

#include "source/diagnostic.h"
#include "support/numeric.h"
#include "support/utf8.h"
#include "vm/instance.h"
#include "vm/object.h"
#include "vm/table.h"

#include <algorithm>
#include <cstddef>
#include <span>
#include <vector>

namespace gay {

namespace {

class Inspector {
public:
    std::string run(Value value) {
        switch (value.type()) {
            case ValueType::Null: return "보추";
            case ValueType::Boolean: return value.boolean() ? "찐" : "구라";
            case ValueType::Number: return numeric::format(value.number());
            case ValueType::String: return describe(std::string(value.string()->text));
            case ValueType::Table: return inspectTable(*value.table());
            case ValueType::Function: return inspectFunction(value.object());
            case ValueType::Box: return "<box>";
            case ValueType::Instance: return inspectInstance(*value.instance());
            case ValueType::Buffer: return inspectBuffer(*value.buffer());
        }
        return "?";
    }

private:
    static constexpr size_t MaxDepth = 8;
    // Tables and objects that share others look much larger than they are. After this many entries, inner ones are cut off.
    static constexpr size_t MaxEntries = 100'000;

    static bool isIdentifier(std::string_view text) {
        if (text.empty() || !utf8::isIdentifierStart(utf8::decode(text, 0).codepoint)) return false;
        for (size_t offset = 0; offset < text.size();) {
            const utf8::Decoded decoded = utf8::decode(text, offset);
            if (!utf8::isIdentifierPart(decoded.codepoint)) return false;
            offset += decoded.length;
        }
        return true;
    }

    std::string inspectKey(Value key) {
        if (!key.isString()) return "[" + run(key) + "]";
        return isIdentifier(key.string()->text) ? std::string(key.string()->text) : run(key);
    }

    static std::string inspectFunction(const Object* object) {
        const std::string& name = object->kind == ObjectKind::Builtin
                                      ? static_cast<const BuiltinFunction*>(object)->name
                                      : static_cast<const Closure*>(object)->function->code->name;
        return "<게이함수 " + name + ">";
    }

    // The first bytes, in hexadecimal
    static std::string inspectBuffer(const Buffer& buffer) {
        constexpr size_t MaxBytes = 32;
        constexpr std::string_view Digits = "0123456789abcdef";
        std::string out = "<게이버퍼";
        for (const std::byte byte : std::span(buffer.begin(), std::min(buffer.size, MaxBytes))) {
            const auto number = std::to_integer<size_t>(byte);
            out += {' ', Digits[number / 16], Digits[number % 16]};
        }
        if (buffer.size > MaxBytes) out += " ... " + std::to_string(buffer.size - MaxBytes) + " more";
        return out + ">";
    }

    // What contains itself would never end, so it is cut off.
    bool isCutOff(const Object& object) const {
        if (std::ranges::contains(open_, &object) || open_.size() >= MaxDepth) return true;
        return !open_.empty() && entries_ > MaxEntries;
    }

    // Shows only what everyone can use.
    std::string inspectInstance(const Instance& instance) {
        const ClassDescriptor& type = instance.type->descriptor;
        if (isCutOff(instance)) return type.name + " {...}";
        open_.push_back(&instance);
        std::string fields;
        for (size_t i = 0; i < type.fields.size(); i++) {
            if (type.fields[i].isPrivate) continue;
            entries_++;
            fields += (fields.empty() ? "" : ", ") + type.fields[i].name + ": " + run(instance.fields()[i]);
        }
        open_.pop_back();
        return type.name + (fields.empty() ? " {}" : " { " + fields + " }");
    }

    std::string inspectTable(const Table& table) {
        if (isCutOff(table)) return "{...}";
        open_.push_back(&table);

        const bool isSequence = table.isSequence() && table.length() > 0;
        std::string items;
        for (Value cursor = table.nextCursor({}); !cursor.isNull(); cursor = table.nextCursor(cursor)) {
            if (!items.empty()) items += ", ";
            if (!isSequence) items += inspectKey(table.keyAt(cursor)) + ": ";
            entries_++;
            items += run(table.valueAt(cursor));
        }

        open_.pop_back();
        if (items.empty()) return "{}";
        return isSequence ? "[" + items + "]" : "{ " + items + " }";
    }

    std::vector<const Object*> open_;
    size_t entries_ = 0;
};

}

void appendDisplay(std::string& out, Value value) {
    if (value.isString()) {
        out += value.string()->text;
    } else if (value.isNumber()) {
        numeric::append(out, value.number());
    } else {
        out += inspect(value);
    }
}

std::string inspect(Value value) {
    return Inspector().run(value);
}

std::string summarize(Value value) {
    constexpr size_t MaxCharacters = 80;
    const std::string text = inspect(value);
    size_t end = 0;
    for (size_t i = 0; i < MaxCharacters && end < text.size(); i++) end += utf8::decode(text, end).length;
    return end == text.size() ? text : text.substr(0, end) + "...";
}

std::string render(const RuntimeError& error) {
    constexpr size_t MaxEntries = 10;
    std::string out = "error: " + error.message;
    if (error.thrown) appendDisplay(out, *error.thrown);
    out += "\n";
    if (error.trace.empty()) return out;

    out += renderSnippet(*error.trace.front().source, error.trace.front().span);
    for (size_t i = 1; i < error.trace.size() && i < MaxEntries; i++) {
        const TraceEntry& entry = error.trace[i];
        const uint32_t line = entry.source->locate(entry.span.begin).line;
        out += "  called from " + entry.source->name() + ":" + std::to_string(line) + " (" + entry.functionName + ")\n";
    }
    if (error.trace.size() > MaxEntries) out += "  ... " + std::to_string(error.trace.size() - MaxEntries) + " more\n";
    return out;
}

}
