#include "npc/json.hpp"

#include <charconv>
#include <cmath>
#include <cstdlib>
#include <iomanip>
#include <limits>
#include <sstream>
#include <stdexcept>

namespace npc::json {
namespace {

void append_utf8(std::string& output, unsigned codepoint) {
    if (codepoint <= 0x7f) {
        output.push_back(static_cast<char>(codepoint));
    } else if (codepoint <= 0x7ff) {
        output.push_back(static_cast<char>(0xc0 | (codepoint >> 6)));
        output.push_back(static_cast<char>(0x80 | (codepoint & 0x3f)));
    } else if (codepoint <= 0xffff) {
        output.push_back(static_cast<char>(0xe0 | (codepoint >> 12)));
        output.push_back(static_cast<char>(0x80 | ((codepoint >> 6) & 0x3f)));
        output.push_back(static_cast<char>(0x80 | (codepoint & 0x3f)));
    } else {
        output.push_back(static_cast<char>(0xf0 | (codepoint >> 18)));
        output.push_back(static_cast<char>(0x80 | ((codepoint >> 12) & 0x3f)));
        output.push_back(static_cast<char>(0x80 | ((codepoint >> 6) & 0x3f)));
        output.push_back(static_cast<char>(0x80 | (codepoint & 0x3f)));
    }
}

std::string escape(const std::string& input) {
    std::string output;
    output.reserve(input.size() + 2);
    output.push_back('"');
    for (const unsigned char ch : input) {
        switch (ch) {
            case '"': output += "\\\""; break;
            case '\\': output += "\\\\"; break;
            case '\b': output += "\\b"; break;
            case '\f': output += "\\f"; break;
            case '\n': output += "\\n"; break;
            case '\r': output += "\\r"; break;
            case '\t': output += "\\t"; break;
            default:
                if (ch < 0x20) {
                    constexpr char digits[] = "0123456789abcdef";
                    output += "\\u00";
                    output.push_back(digits[ch >> 4]);
                    output.push_back(digits[ch & 0x0f]);
                } else {
                    output.push_back(static_cast<char>(ch));
                }
        }
    }
    output.push_back('"');
    return output;
}

std::string dump_value(const Value& value) {
    if (value.is_null()) return "null";
    if (value.is_bool()) return value.as_bool() ? "true" : "false";
    if (value.is_number()) {
        const double number = value.as_number();
        if (!std::isfinite(number)) throw std::runtime_error("cannot serialize a non-finite JSON number");
        if (std::floor(number) == number && std::abs(number) <= 9007199254740991.0) {
            return std::to_string(static_cast<long long>(number));
        }
        std::ostringstream output;
        output << std::setprecision(15) << number;
        return output.str();
    }
    if (value.is_string()) return escape(value.as_string());
    if (value.is_array()) {
        std::string output = "[";
        bool first = true;
        for (const auto& item : value.as_array()) {
            if (!first) output.push_back(',');
            first = false;
            output += dump_value(item);
        }
        output.push_back(']');
        return output;
    }
    std::string output = "{";
    bool first = true;
    for (const auto& [key, item] : value.as_object()) {
        if (!first) output.push_back(',');
        first = false;
        output += escape(key);
        output.push_back(':');
        output += dump_value(item);
    }
    output.push_back('}');
    return output;
}

class Parser {
public:
    explicit Parser(std::string_view text) : text_(text) {}

    Value run() {
        skip_space();
        Value result = parse_value(0);
        skip_space();
        if (position_ != text_.size()) fail("unexpected trailing input");
        return result;
    }

private:
    std::string_view text_;
    std::size_t position_ = 0;

    [[noreturn]] void fail(const std::string& message) const {
        throw std::runtime_error("JSON error at byte " + std::to_string(position_) + ": " + message);
    }

    void skip_space() {
        while (position_ < text_.size()) {
            const char ch = text_[position_];
            if (ch != ' ' && ch != '\n' && ch != '\r' && ch != '\t') break;
            ++position_;
        }
    }

    bool consume(char ch) {
        if (position_ < text_.size() && text_[position_] == ch) {
            ++position_;
            return true;
        }
        return false;
    }

    void expect(char ch) {
        if (!consume(ch)) fail(std::string("expected '") + ch + "'");
    }

    Value parse_value(int depth) {
        if (depth > 128) fail("nesting is too deep");
        if (position_ >= text_.size()) fail("expected a value");
        switch (text_[position_]) {
            case 'n': return parse_literal("null", Value());
            case 't': return parse_literal("true", Value(true));
            case 'f': return parse_literal("false", Value(false));
            case '"': return Value(parse_string());
            case '[': return parse_array(depth + 1);
            case '{': return parse_object(depth + 1);
            default: return parse_number();
        }
    }

    Value parse_literal(std::string_view literal, Value value) {
        if (text_.substr(position_, literal.size()) != literal) fail("invalid literal");
        position_ += literal.size();
        return value;
    }

    unsigned parse_hex4() {
        if (position_ + 4 > text_.size()) fail("incomplete Unicode escape");
        unsigned value = 0;
        for (int i = 0; i < 4; ++i) {
            const char ch = text_[position_++];
            value <<= 4;
            if (ch >= '0' && ch <= '9') value |= static_cast<unsigned>(ch - '0');
            else if (ch >= 'a' && ch <= 'f') value |= static_cast<unsigned>(ch - 'a' + 10);
            else if (ch >= 'A' && ch <= 'F') value |= static_cast<unsigned>(ch - 'A' + 10);
            else fail("invalid Unicode escape");
        }
        return value;
    }

    std::string parse_string() {
        expect('"');
        std::string output;
        while (position_ < text_.size()) {
            const unsigned char ch = static_cast<unsigned char>(text_[position_++]);
            if (ch == '"') return output;
            if (ch < 0x20) fail("unescaped control character in string");
            if (ch != '\\') {
                output.push_back(static_cast<char>(ch));
                continue;
            }
            if (position_ >= text_.size()) fail("incomplete escape");
            const char escaped = text_[position_++];
            switch (escaped) {
                case '"': output.push_back('"'); break;
                case '\\': output.push_back('\\'); break;
                case '/': output.push_back('/'); break;
                case 'b': output.push_back('\b'); break;
                case 'f': output.push_back('\f'); break;
                case 'n': output.push_back('\n'); break;
                case 'r': output.push_back('\r'); break;
                case 't': output.push_back('\t'); break;
                case 'u': {
                    unsigned codepoint = parse_hex4();
                    if (codepoint >= 0xd800 && codepoint <= 0xdbff) {
                        if (position_ + 2 > text_.size() || text_[position_] != '\\' || text_[position_ + 1] != 'u') {
                            fail("missing low surrogate");
                        }
                        position_ += 2;
                        const unsigned low = parse_hex4();
                        if (low < 0xdc00 || low > 0xdfff) fail("invalid low surrogate");
                        codepoint = 0x10000 + ((codepoint - 0xd800) << 10) + (low - 0xdc00);
                    } else if (codepoint >= 0xdc00 && codepoint <= 0xdfff) {
                        fail("unexpected low surrogate");
                    }
                    append_utf8(output, codepoint);
                    break;
                }
                default: fail("unknown escape");
            }
        }
        fail("unterminated string");
    }

    Value parse_array(int depth) {
        expect('[');
        Value::Array output;
        skip_space();
        if (consume(']')) return Value(std::move(output));
        while (true) {
            skip_space();
            output.push_back(parse_value(depth));
            skip_space();
            if (consume(']')) return Value(std::move(output));
            expect(',');
        }
    }

    Value parse_object(int depth) {
        expect('{');
        Value::Object output;
        skip_space();
        if (consume('}')) return Value(std::move(output));
        while (true) {
            skip_space();
            if (position_ >= text_.size() || text_[position_] != '"') fail("expected an object key");
            std::string key = parse_string();
            skip_space();
            expect(':');
            skip_space();
            Value value = parse_value(depth);
            if (!output.emplace(std::move(key), std::move(value)).second) fail("duplicate object key");
            skip_space();
            if (consume('}')) return Value(std::move(output));
            expect(',');
        }
    }

    Value parse_number() {
        const std::size_t start = position_;
        if (consume('-') && position_ >= text_.size()) fail("incomplete number");
        if (consume('0')) {
            if (position_ < text_.size() && text_[position_] >= '0' && text_[position_] <= '9') fail("leading zero");
        } else {
            if (position_ >= text_.size() || text_[position_] < '1' || text_[position_] > '9') fail("expected a number");
            while (position_ < text_.size() && text_[position_] >= '0' && text_[position_] <= '9') ++position_;
        }
        if (consume('.')) {
            const std::size_t digits = position_;
            while (position_ < text_.size() && text_[position_] >= '0' && text_[position_] <= '9') ++position_;
            if (digits == position_) fail("missing fractional digits");
        }
        if (position_ < text_.size() && (text_[position_] == 'e' || text_[position_] == 'E')) {
            ++position_;
            if (position_ < text_.size() && (text_[position_] == '+' || text_[position_] == '-')) ++position_;
            const std::size_t digits = position_;
            while (position_ < text_.size() && text_[position_] >= '0' && text_[position_] <= '9') ++position_;
            if (digits == position_) fail("missing exponent digits");
        }
        const std::string token(text_.substr(start, position_ - start));
        char* end = nullptr;
        const double value = std::strtod(token.c_str(), &end);
        if (end != token.c_str() + token.size() || !std::isfinite(value)) fail("invalid number");
        return Value(value);
    }
};

} // namespace

Value::Value() : data_(nullptr) {}
Value::Value(bool value) : data_(value) {}
Value::Value(int value) : data_(static_cast<double>(value)) {}
Value::Value(double value) : data_(value) {}
Value::Value(std::string value) : data_(std::move(value)) {}
Value::Value(const char* value) : data_(std::string(value)) {}
Value::Value(Array value) : data_(std::move(value)) {}
Value::Value(Object value) : data_(std::move(value)) {}

Value Value::parse(std::string_view text) { return Parser(text).run(); }

bool Value::is_null() const { return std::holds_alternative<std::nullptr_t>(data_); }
bool Value::is_bool() const { return std::holds_alternative<bool>(data_); }
bool Value::is_number() const { return std::holds_alternative<double>(data_); }
bool Value::is_string() const { return std::holds_alternative<std::string>(data_); }
bool Value::is_array() const { return std::holds_alternative<Array>(data_); }
bool Value::is_object() const { return std::holds_alternative<Object>(data_); }

bool Value::as_bool() const {
    if (!is_bool()) throw std::runtime_error("JSON value is not a boolean");
    return std::get<bool>(data_);
}

double Value::as_number() const {
    if (!is_number()) throw std::runtime_error("JSON value is not a number");
    return std::get<double>(data_);
}

const std::string& Value::as_string() const {
    if (!is_string()) throw std::runtime_error("JSON value is not a string");
    return std::get<std::string>(data_);
}

const Value::Array& Value::as_array() const {
    if (!is_array()) throw std::runtime_error("JSON value is not an array");
    return std::get<Array>(data_);
}

const Value::Object& Value::as_object() const {
    if (!is_object()) throw std::runtime_error("JSON value is not an object");
    return std::get<Object>(data_);
}

Value::Array& Value::as_array() {
    if (!is_array()) throw std::runtime_error("JSON value is not an array");
    return std::get<Array>(data_);
}

Value::Object& Value::as_object() {
    if (!is_object()) throw std::runtime_error("JSON value is not an object");
    return std::get<Object>(data_);
}

const Value* Value::find(std::string_view key) const {
    if (!is_object()) return nullptr;
    const auto& object = std::get<Object>(data_);
    const auto found = object.find(std::string(key));
    return found == object.end() ? nullptr : &found->second;
}

std::string Value::dump() const { return dump_value(*this); }

} // namespace npc::json
