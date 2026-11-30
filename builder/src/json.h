#pragma once
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace cnxt {

// Minimal JSON DOM (RFC 8259). Objects keep their key order; lookups are linear, which is fine
// for glTF-sized documents. Accessors never throw: a type mismatch returns the fallback.
struct JsonValue {
    enum class Type { Null, Bool, Number, String, Array, Object };
    Type type = Type::Null;
    bool b = false;
    double num = 0;
    std::string str;
    std::vector<JsonValue> arr;
    std::vector<std::pair<std::string, JsonValue>> obj;

    bool isNull() const { return type == Type::Null; }
    bool isObject() const { return type == Type::Object; }
    bool isArray() const { return type == Type::Array; }
    bool isNumber() const { return type == Type::Number; }
    bool isString() const { return type == Type::String; }

    // Object member by key, or null-typed sentinel when absent / not an object.
    const JsonValue& get(const std::string& key) const;
    bool has(const std::string& key) const { return isObject() && !get(key).isNull(); }
    // Array element, or null-typed sentinel when out of range / not an array.
    const JsonValue& at(size_t i) const;
    size_t size() const { return type == Type::Array ? arr.size() : (type == Type::Object ? obj.size() : 0); }

    double asDouble(double fallback = 0) const { return isNumber() ? num : fallback; }
    int64_t asInt(int64_t fallback = -1) const { return isNumber() ? (int64_t)num : fallback; }
    const std::string& asString() const { return str; }
};

// Parses a single well-formed JSON value. Depth-limited; never throws.
bool parseJson(const std::string& text, JsonValue& out, std::string* err = nullptr);

// Validates that `text` is a single well-formed JSON value (RFC 8259). Depth-limited; never throws.
bool validateJson(const std::string& text, std::string* err = nullptr);

// Serializes a JsonValue back to compact JSON (doubles printed with %.17g round-trip precision).
std::string writeJson(const JsonValue& v);

} // namespace cnxt
