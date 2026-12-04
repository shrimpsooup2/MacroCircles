#pragma once

// Minimal JSON + MessagePack reader used by the macro parsers.
// Kept free of Geode so the core can be unit-tested on any desktop compiler.

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace mc {

struct JValue {
    enum class Type : uint8_t { Null, Bool, Number, String, Array, Object };

    Type type = Type::Null;
    bool boolean = false;
    double number = 0.0;
    std::string string;
    std::vector<JValue> array;
    std::vector<std::pair<std::string, JValue>> object;

    bool isNull() const { return type == Type::Null; }
    bool isBool() const { return type == Type::Bool; }
    bool isNumber() const { return type == Type::Number; }
    bool isString() const { return type == Type::String; }
    bool isArray() const { return type == Type::Array; }
    bool isObject() const { return type == Type::Object; }

    /// Object member lookup (nullptr when missing or not an object).
    JValue const* get(std::string_view key) const;

    /// First member present among `keys`.
    JValue const* getAny(std::initializer_list<std::string_view> keys) const;

    /// Numbers as-is, bools as 0/1, numeric strings parsed; otherwise nullopt.
    std::optional<double> asNumber() const;

    /// Bools as-is, numbers != 0, "true"/"false" strings; otherwise nullopt.
    std::optional<bool> asBool() const;
};

/// Parse JSON text. Returns nullopt and fills `error` on failure.
std::optional<JValue> parseJson(std::string_view text, std::string* error = nullptr);

/// Parse a single MessagePack value. Returns nullopt and fills `error` on failure.
std::optional<JValue> parseMsgpack(std::span<uint8_t const> data, std::string* error = nullptr);

} // namespace mc
