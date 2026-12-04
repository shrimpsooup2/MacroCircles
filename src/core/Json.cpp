#include "Json.hpp"

#include <charconv>
#include <locale>
#include <sstream>
#include <cmath>
#include <cstring>


namespace {

// std::from_chars for double is missing from some shipped libc++ versions (Android NDK, older
// Apple SDKs). Integers go through from_chars; anything with a fraction/exponent through a
// classic-locale stream so a decimal comma locale can't break it.
bool parseDouble(std::string_view text, double& out) {
    if (text.empty()) return false;
    if (text.find_first_of(".eE") == std::string_view::npos) {
        long long v = 0;
        auto res = std::from_chars(text.data(), text.data() + text.size(), v);
        if (res.ec == std::errc() && res.ptr == text.data() + text.size()) {
            out = static_cast<double>(v);
            return true;
        }
    }
    std::istringstream in{std::string(text)};
    in.imbue(std::locale::classic());
    double v = 0.0;
    in >> v;
    if (in.fail()) return false;
    in >> std::ws;
    if (!in.eof()) return false;
    out = v;
    return true;
}

} // namespace

namespace mc {

JValue const* JValue::get(std::string_view key) const {
    if (type != Type::Object) return nullptr;
    for (auto const& [k, v] : object) {
        if (k == key) return &v;
    }
    return nullptr;
}

JValue const* JValue::getAny(std::initializer_list<std::string_view> keys) const {
    for (auto key : keys) {
        if (auto v = this->get(key)) return v;
    }
    return nullptr;
}

std::optional<double> JValue::asNumber() const {
    switch (type) {
        case Type::Number: return number;
        case Type::Bool: return boolean ? 1.0 : 0.0;
        case Type::String: {
            double out = 0.0;
            auto first = string.data();
            auto last = string.data() + string.size();
            if (parseDouble(std::string_view(first, static_cast<size_t>(last - first)), out)) return out;
            return std::nullopt;
        }
        default: return std::nullopt;
    }
}

std::optional<bool> JValue::asBool() const {
    switch (type) {
        case Type::Bool: return boolean;
        case Type::Number: return number != 0.0;
        case Type::String:
            if (string == "true" || string == "1") return true;
            if (string == "false" || string == "0") return false;
            return std::nullopt;
        default: return std::nullopt;
    }
}

// ---------------------------------------------------------------- JSON

namespace {

constexpr int kMaxDepth = 256;

class JsonParser {
public:
    explicit JsonParser(std::string_view text) : m_text(text) {}

    std::optional<JValue> parseDocument(std::string* error) {
        skipWhitespace();
        // tolerate a UTF-8 BOM
        if (m_text.substr(m_pos).starts_with("\xEF\xBB\xBF")) {
            m_pos += 3;
            skipWhitespace();
        }
        JValue value;
        if (!parseValue(value, 0)) {
            if (error) *error = m_error.empty() ? "invalid JSON" : m_error;
            return std::nullopt;
        }
        skipWhitespace();
        if (m_pos != m_text.size()) {
            if (error) *error = "trailing characters after JSON value";
            return std::nullopt;
        }
        return value;
    }

private:
    std::string_view m_text;
    size_t m_pos = 0;
    std::string m_error;

    bool fail(std::string message) {
        if (m_error.empty()) {
            m_error = std::move(message) + " at offset " + std::to_string(m_pos);
        }
        return false;
    }

    void skipWhitespace() {
        while (m_pos < m_text.size()) {
            char c = m_text[m_pos];
            if (c == ' ' || c == '\t' || c == '\n' || c == '\r') ++m_pos;
            else break;
        }
    }

    bool consume(char c) {
        skipWhitespace();
        if (m_pos < m_text.size() && m_text[m_pos] == c) {
            ++m_pos;
            return true;
        }
        return false;
    }

    bool parseLiteral(std::string_view lit) {
        if (m_text.substr(m_pos, lit.size()) == lit) {
            m_pos += lit.size();
            return true;
        }
        return fail("unexpected token");
    }

    static void appendUtf8(std::string& out, uint32_t cp) {
        if (cp < 0x80) {
            out.push_back(static_cast<char>(cp));
        } else if (cp < 0x800) {
            out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        } else if (cp < 0x10000) {
            out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
            out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        } else {
            out.push_back(static_cast<char>(0xF0 | (cp >> 18)));
            out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        }
    }

    bool parseHex4(uint32_t& out) {
        if (m_pos + 4 > m_text.size()) return fail("truncated \\u escape");
        out = 0;
        for (int i = 0; i < 4; ++i) {
            char c = m_text[m_pos++];
            out <<= 4;
            if (c >= '0' && c <= '9') out |= static_cast<uint32_t>(c - '0');
            else if (c >= 'a' && c <= 'f') out |= static_cast<uint32_t>(c - 'a' + 10);
            else if (c >= 'A' && c <= 'F') out |= static_cast<uint32_t>(c - 'A' + 10);
            else return fail("invalid \\u escape");
        }
        return true;
    }

    bool parseString(std::string& out) {
        // assumes current char is '"'
        ++m_pos;
        while (true) {
            if (m_pos >= m_text.size()) return fail("unterminated string");
            char c = m_text[m_pos++];
            if (c == '"') return true;
            if (c != '\\') {
                out.push_back(c);
                continue;
            }
            if (m_pos >= m_text.size()) return fail("unterminated escape");
            char e = m_text[m_pos++];
            switch (e) {
                case '"': out.push_back('"'); break;
                case '\\': out.push_back('\\'); break;
                case '/': out.push_back('/'); break;
                case 'b': out.push_back('\b'); break;
                case 'f': out.push_back('\f'); break;
                case 'n': out.push_back('\n'); break;
                case 'r': out.push_back('\r'); break;
                case 't': out.push_back('\t'); break;
                case 'u': {
                    uint32_t cp = 0;
                    if (!parseHex4(cp)) return false;
                    if (cp >= 0xD800 && cp <= 0xDBFF) {
                        // surrogate pair
                        if (m_text.substr(m_pos, 2) == "\\u") {
                            m_pos += 2;
                            uint32_t lo = 0;
                            if (!parseHex4(lo)) return false;
                            if (lo >= 0xDC00 && lo <= 0xDFFF) {
                                cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                            } else {
                                cp = 0xFFFD;
                            }
                        } else {
                            cp = 0xFFFD;
                        }
                    }
                    appendUtf8(out, cp);
                    break;
                }
                default: return fail("invalid escape");
            }
        }
    }

    bool parseNumber(double& out) {
        size_t start = m_pos;
        if (m_pos < m_text.size() && (m_text[m_pos] == '-' || m_text[m_pos] == '+')) ++m_pos;
        while (m_pos < m_text.size()) {
            char c = m_text[m_pos];
            if ((c >= '0' && c <= '9') || c == '.' || c == 'e' || c == 'E' || c == '-' || c == '+') ++m_pos;
            else break;
        }
        auto token = m_text.substr(start, m_pos - start);
        if (!token.empty() && token.front() == '+') token.remove_prefix(1);
        if (token.empty()) return fail("expected number");
        if (!parseDouble(token, out)) return fail("invalid number");
        return true;
    }

    bool parseValue(JValue& out, int depth) {
        if (depth > kMaxDepth) return fail("nesting too deep");
        skipWhitespace();
        if (m_pos >= m_text.size()) return fail("unexpected end of input");
        char c = m_text[m_pos];
        switch (c) {
            case '{': {
                ++m_pos;
                out.type = JValue::Type::Object;
                if (consume('}')) return true;
                while (true) {
                    skipWhitespace();
                    if (m_pos >= m_text.size() || m_text[m_pos] != '"') return fail("expected object key");
                    std::string key;
                    if (!parseString(key)) return false;
                    if (!consume(':')) return fail("expected ':'");
                    JValue member;
                    if (!parseValue(member, depth + 1)) return false;
                    out.object.emplace_back(std::move(key), std::move(member));
                    if (consume(',')) continue;
                    if (consume('}')) return true;
                    return fail("expected ',' or '}'");
                }
            }
            case '[': {
                ++m_pos;
                out.type = JValue::Type::Array;
                if (consume(']')) return true;
                while (true) {
                    JValue item;
                    if (!parseValue(item, depth + 1)) return false;
                    out.array.push_back(std::move(item));
                    if (consume(',')) continue;
                    if (consume(']')) return true;
                    return fail("expected ',' or ']'");
                }
            }
            case '"':
                out.type = JValue::Type::String;
                return parseString(out.string);
            case 't':
                out.type = JValue::Type::Bool;
                out.boolean = true;
                return parseLiteral("true");
            case 'f':
                out.type = JValue::Type::Bool;
                out.boolean = false;
                return parseLiteral("false");
            case 'n':
                out.type = JValue::Type::Null;
                return parseLiteral("null");
            default:
                out.type = JValue::Type::Number;
                return parseNumber(out.number);
        }
    }
};

// ---------------------------------------------------------------- MessagePack

class MsgpackParser {
public:
    explicit MsgpackParser(std::span<uint8_t const> data) : m_data(data) {}

    std::optional<JValue> parse(std::string* error) {
        JValue value;
        if (!parseValue(value, 0)) {
            if (error) *error = m_error.empty() ? "invalid MessagePack" : m_error;
            return std::nullopt;
        }
        return value;
    }

    size_t consumed() const { return m_pos; }

private:
    std::span<uint8_t const> m_data;
    size_t m_pos = 0;
    std::string m_error;

    bool fail(std::string message) {
        if (m_error.empty()) m_error = std::move(message) + " at offset " + std::to_string(m_pos);
        return false;
    }

    bool need(size_t n) {
        if (m_pos + n > m_data.size()) return fail("truncated MessagePack data");
        return true;
    }

    uint64_t readBE(size_t n) {
        uint64_t v = 0;
        for (size_t i = 0; i < n; ++i) v = (v << 8) | m_data[m_pos + i];
        m_pos += n;
        return v;
    }

    bool readString(size_t len, JValue& out) {
        if (!need(len)) return false;
        out.type = JValue::Type::String;
        out.string.assign(reinterpret_cast<char const*>(m_data.data() + m_pos), len);
        m_pos += len;
        return true;
    }

    bool readArray(size_t count, JValue& out, int depth) {
        out.type = JValue::Type::Array;
        // each element needs at least one byte; reject absurd counts early
        if (count > m_data.size() - m_pos) return fail("array count exceeds data size");
        out.array.reserve(count);
        for (size_t i = 0; i < count; ++i) {
            JValue item;
            if (!parseValue(item, depth + 1)) return false;
            out.array.push_back(std::move(item));
        }
        return true;
    }

    bool readMap(size_t count, JValue& out, int depth) {
        out.type = JValue::Type::Object;
        if (count > (m_data.size() - m_pos) / 2) return fail("map count exceeds data size");
        out.object.reserve(count);
        for (size_t i = 0; i < count; ++i) {
            JValue key;
            if (!parseValue(key, depth + 1)) return false;
            std::string keyStr;
            if (key.isString()) keyStr = std::move(key.string);
            else if (key.isNumber()) keyStr = std::to_string(static_cast<long long>(key.number));
            else if (key.isBool()) keyStr = key.boolean ? "true" : "false";
            JValue value;
            if (!parseValue(value, depth + 1)) return false;
            out.object.emplace_back(std::move(keyStr), std::move(value));
        }
        return true;
    }

    bool skipBytes(size_t n) {
        if (!need(n)) return false;
        m_pos += n;
        return true;
    }

    bool parseValue(JValue& out, int depth) {
        if (depth > kMaxDepth) return fail("nesting too deep");
        if (!need(1)) return false;
        uint8_t b = m_data[m_pos++];

        if (b <= 0x7f) { out.type = JValue::Type::Number; out.number = b; return true; }
        if (b >= 0xe0) { out.type = JValue::Type::Number; out.number = static_cast<int8_t>(b); return true; }
        if ((b & 0xf0) == 0x80) return readMap(b & 0x0f, out, depth);
        if ((b & 0xf0) == 0x90) return readArray(b & 0x0f, out, depth);
        if ((b & 0xe0) == 0xa0) return readString(b & 0x1f, out);

        switch (b) {
            case 0xc0: out.type = JValue::Type::Null; return true;
            case 0xc2: out.type = JValue::Type::Bool; out.boolean = false; return true;
            case 0xc3: out.type = JValue::Type::Bool; out.boolean = true; return true;
            case 0xc4: case 0xc5: case 0xc6: { // bin -> string of raw bytes
                size_t n = b == 0xc4 ? 1 : b == 0xc5 ? 2 : 4;
                if (!need(n)) return false;
                return readString(static_cast<size_t>(readBE(n)), out);
            }
            case 0xc7: case 0xc8: case 0xc9: { // ext -> skipped (null)
                size_t n = b == 0xc7 ? 1 : b == 0xc8 ? 2 : 4;
                if (!need(n)) return false;
                size_t len = static_cast<size_t>(readBE(n));
                out.type = JValue::Type::Null;
                return skipBytes(len + 1);
            }
            case 0xca: {
                if (!need(4)) return false;
                uint32_t bits = static_cast<uint32_t>(readBE(4));
                float f;
                std::memcpy(&f, &bits, 4);
                out.type = JValue::Type::Number;
                out.number = f;
                return true;
            }
            case 0xcb: {
                if (!need(8)) return false;
                uint64_t bits = readBE(8);
                double d;
                std::memcpy(&d, &bits, 8);
                out.type = JValue::Type::Number;
                out.number = d;
                return true;
            }
            case 0xcc: case 0xcd: case 0xce: case 0xcf: {
                size_t n = size_t(1) << (b - 0xcc);
                if (!need(n)) return false;
                out.type = JValue::Type::Number;
                out.number = static_cast<double>(readBE(n));
                return true;
            }
            case 0xd0: case 0xd1: case 0xd2: case 0xd3: {
                size_t n = size_t(1) << (b - 0xd0);
                if (!need(n)) return false;
                uint64_t raw = readBE(n);
                int64_t v;
                switch (n) {
                    case 1: v = static_cast<int8_t>(raw); break;
                    case 2: v = static_cast<int16_t>(raw); break;
                    case 4: v = static_cast<int32_t>(raw); break;
                    default: v = static_cast<int64_t>(raw); break;
                }
                out.type = JValue::Type::Number;
                out.number = static_cast<double>(v);
                return true;
            }
            case 0xd4: case 0xd5: case 0xd6: case 0xd7: case 0xd8: { // fixext
                size_t len = size_t(1) << (b - 0xd4);
                out.type = JValue::Type::Null;
                return skipBytes(len + 1);
            }
            case 0xd9: case 0xda: case 0xdb: {
                size_t n = b == 0xd9 ? 1 : b == 0xda ? 2 : 4;
                if (!need(n)) return false;
                return readString(static_cast<size_t>(readBE(n)), out);
            }
            case 0xdc: case 0xdd: {
                size_t n = b == 0xdc ? 2 : 4;
                if (!need(n)) return false;
                return readArray(static_cast<size_t>(readBE(n)), out, depth);
            }
            case 0xde: case 0xdf: {
                size_t n = b == 0xde ? 2 : 4;
                if (!need(n)) return false;
                return readMap(static_cast<size_t>(readBE(n)), out, depth);
            }
            default:
                return fail("unknown MessagePack type byte");
        }
    }
};

} // namespace

std::optional<JValue> parseJson(std::string_view text, std::string* error) {
    return JsonParser(text).parseDocument(error);
}

std::optional<JValue> parseMsgpack(std::span<uint8_t const> data, std::string* error) {
    return MsgpackParser(data).parse(error);
}

} // namespace mc
