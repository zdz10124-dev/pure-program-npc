#pragma once

#include <map>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace npc::json {

class Value {
public:
    using Array = std::vector<Value>;
    using Object = std::map<std::string, Value>;

    Value();
    Value(bool value);
    Value(int value);
    Value(double value);
    Value(std::string value);
    Value(const char* value);
    Value(Array value);
    Value(Object value);

    static Value parse(std::string_view text);

    bool is_null() const;
    bool is_bool() const;
    bool is_number() const;
    bool is_string() const;
    bool is_array() const;
    bool is_object() const;

    bool as_bool() const;
    double as_number() const;
    const std::string& as_string() const;
    const Array& as_array() const;
    const Object& as_object() const;
    Array& as_array();
    Object& as_object();

    const Value* find(std::string_view key) const;
    std::string dump() const;

private:
    std::variant<std::nullptr_t, bool, double, std::string, Array, Object> data_;
};

} // namespace npc::json
