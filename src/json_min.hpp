// json_min.hpp — minimal, dependency-free JSON parser/serializer for the
// bench and HTTP service.  Supports objects, arrays, strings (common escapes),
// numbers, true/false/null and preserves object insertion order.
#pragma once

#include <cctype>
#include <cmath>
#include <cstdio>
#include <sstream>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace jsonmin {

struct Value {
    enum Type { Null, Bool, Number, String, Array, Object } type = Null;
    bool boolean = false;
    double number = 0.0;
    std::string string;
    std::vector<Value> array;
    std::vector<std::pair<std::string, Value>> object;

    bool is(const std::string& t) const {
        return (t == "null" && type == Null) || (t == "bool" && type == Bool) ||
               (t == "number" && type == Number) || (t == "string" && type == String) ||
               (t == "array" && type == Array) || (t == "object" && type == Object);
    }
    const Value* find(const std::string& key) const {
        if (type != Object) return nullptr;
        for (const auto& kv : object)
            if (kv.first == key) return &kv.second;
        return nullptr;
    }
    Value* find_mut(const std::string& key) {
        if (type != Object) return nullptr;
        for (auto& kv : object)
            if (kv.first == key) return &kv.second;
        return nullptr;
    }
    std::string as_string(const std::string& def = "") const {
        return type == String ? string : def;
    }
    double as_number(double def = 0.0) const { return type == Number ? number : def; }
    int as_int(int def = 0) const {
        if (type == Number) return static_cast<int>(std::lround(number));
        return def;
    }
    bool as_bool(bool def = false) const { return type == Bool ? boolean : def; }
};

class Parser {
public:
    explicit Parser(const std::string& s) : s_(s) {}

    Value parse() {
        skip_ws();
        Value v = parse_value();
        skip_ws();
        if (pos_ != s_.size()) fail("trailing characters");
        return v;
    }

private:
    const std::string& s_;
    size_t pos_ = 0;

    [[noreturn]] void fail(const std::string& msg) {
        throw std::runtime_error("JSON parse error at " + std::to_string(pos_) + ": " + msg);
    }
    char peek() const { return pos_ < s_.size() ? s_[pos_] : '\0'; }
    char get() { return pos_ < s_.size() ? s_[pos_++] : '\0'; }
    void skip_ws() {
        while (pos_ < s_.size() && std::isspace(static_cast<unsigned char>(s_[pos_]))) ++pos_;
    }
    void expect(char c) {
        skip_ws();
        if (peek() != c) fail(std::string("expected '") + c + "'");
        ++pos_;
    }

    Value parse_value() {
        skip_ws();
        char c = peek();
        if (c == '{') return parse_object();
        if (c == '[') return parse_array();
        if (c == '"') { Value v; v.type = Value::String; v.string = parse_string(); return v; }
        if (c == 't' || c == 'f') return parse_bool();
        if (c == 'n') return parse_null();
        if (c == '-' || (c >= '0' && c <= '9')) return parse_number();
        fail("unexpected character");
    }

    Value parse_object() {
        Value v; v.type = Value::Object;
        ++pos_;  // {
        skip_ws();
        if (peek() == '}') { ++pos_; return v; }
        while (true) {
            skip_ws();
            if (peek() != '"') fail("expected string key");
            std::string key = parse_string();
            expect(':');
            Value val = parse_value();
            v.object.push_back({std::move(key), std::move(val)});
            skip_ws();
            char c = get();
            if (c == ',') continue;
            if (c == '}') break;
            fail("expected ',' or '}'");
        }
        return v;
    }

    Value parse_array() {
        Value v; v.type = Value::Array;
        ++pos_;  // [
        skip_ws();
        if (peek() == ']') { ++pos_; return v; }
        while (true) {
            v.array.push_back(parse_value());
            skip_ws();
            char c = get();
            if (c == ',') continue;
            if (c == ']') break;
            fail("expected ',' or ']'");
        }
        return v;
    }

    std::string parse_string() {
        ++pos_;  // opening quote
        std::string out;
        while (pos_ < s_.size()) {
            char c = get();
            if (c == '"') return out;
            if (c == '\\') {
                char e = get();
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
                        if (pos_ + 4 > s_.size()) fail("bad \\u");
                        unsigned code = 0;
                        for (int k = 0; k < 4; ++k) {
                            char h = get();
                            code <<= 4;
                            if (h >= '0' && h <= '9') code |= static_cast<unsigned>(h - '0');
                            else if (h >= 'a' && h <= 'f') code |= static_cast<unsigned>(h - 'a' + 10);
                            else if (h >= 'A' && h <= 'F') code |= static_cast<unsigned>(h - 'A' + 10);
                            else fail("bad hex");
                        }
                        if (code < 0x80) out.push_back(static_cast<char>(code));
                        else if (code < 0x800) {
                            out.push_back(static_cast<char>(0xC0 | (code >> 6)));
                            out.push_back(static_cast<char>(0x80 | (code & 0x3F)));
                        } else {
                            out.push_back(static_cast<char>(0xE0 | (code >> 12)));
                            out.push_back(static_cast<char>(0x80 | ((code >> 6) & 0x3F)));
                            out.push_back(static_cast<char>(0x80 | (code & 0x3F)));
                        }
                        break;
                    }
                    default: out.push_back(e); break;
                }
            } else {
                out.push_back(c);
            }
        }
        fail("unterminated string");
    }

    Value parse_bool() {
        if (s_.compare(pos_, 4, "true") == 0) { pos_ += 4; Value v; v.type = Value::Bool; v.boolean = true; return v; }
        if (s_.compare(pos_, 5, "false") == 0) { pos_ += 5; Value v; v.type = Value::Bool; v.boolean = false; return v; }
        fail("bad literal");
    }
    Value parse_null() {
        if (s_.compare(pos_, 4, "null") == 0) { pos_ += 4; return Value{}; }
        fail("bad literal");
    }
    Value parse_number() {
        size_t start = pos_;
        if (peek() == '-') ++pos_;
        while (pos_ < s_.size()) {
            char c = s_[pos_];
            if ((c >= '0' && c <= '9') || c == '.' || c == 'e' || c == 'E' || c == '+' || c == '-') ++pos_;
            else break;
        }
        Value v; v.type = Value::Number;
        v.number = std::stod(s_.substr(start, pos_ - start));
        return v;
    }
};

inline Value parse(const std::string& text, std::string* err = nullptr) {
    try {
        Parser p(text);
        return p.parse();
    } catch (const std::exception& e) {
        if (err) *err = e.what();
        return Value{};
    }
}

inline void dump_into(const Value& v, std::string& out, bool pretty, int depth) {
    auto indent = [&](int d) { if (pretty) out.append(static_cast<size_t>(d) * 2, ' '); };
    switch (v.type) {
        case Value::Null: out += "null"; break;
        case Value::Bool: out += v.boolean ? "true" : "false"; break;
        case Value::Number: {
            std::ostringstream os;
            os.precision(12);
            if (std::isfinite(v.number)) os << v.number;
            else os << "0";
            out += os.str();
            break;
        }
        case Value::String: {
            out.push_back('"');
            for (char c : v.string) {
                switch (c) {
                    case '"': out += "\\\""; break;
                    case '\\': out += "\\\\"; break;
                    case '\b': out += "\\b"; break;
                    case '\f': out += "\\f"; break;
                    case '\n': out += "\\n"; break;
                    case '\r': out += "\\r"; break;
                    case '\t': out += "\\t"; break;
                    default:
                        if (static_cast<unsigned char>(c) < 0x20) {
                            char buf[8];
                            std::snprintf(buf, sizeof(buf), "\\u%04x", static_cast<unsigned char>(c));
                            out += buf;
                        } else out.push_back(c);
                }
            }
            out.push_back('"');
            break;
        }
        case Value::Array: {
            out.push_back('[');
            for (size_t i = 0; i < v.array.size(); ++i) {
                if (i) out.push_back(',');
                if (pretty) { out.push_back('\n'); indent(depth + 1); }
                dump_into(v.array[i], out, pretty, depth + 1);
            }
            if (pretty && !v.array.empty()) { out.push_back('\n'); indent(depth); }
            out.push_back(']');
            break;
        }
        case Value::Object: {
            out.push_back('{');
            for (size_t i = 0; i < v.object.size(); ++i) {
                if (i) out.push_back(',');
                if (pretty) { out.push_back('\n'); indent(depth + 1); }
                out.push_back('"');
                for (char c : v.object[i].first) {
                    if (c == '"' || c == '\\') { out.push_back('\\'); out.push_back(c); }
                    else out.push_back(c);
                }
                out.push_back('"');
                out.push_back(':');
                if (pretty) out.push_back(' ');
                dump_into(v.object[i].second, out, pretty, depth + 1);
            }
            if (pretty && !v.object.empty()) { out.push_back('\n'); indent(depth); }
            out.push_back('}');
            break;
        }
    }
}

inline std::string dump(const Value& v, bool pretty = false) {
    std::string out;
    dump_into(v, out, pretty, 0);
    return out;
}

inline Value obj(std::initializer_list<std::pair<std::string, Value>> items) {
    Value v; v.type = Value::Object;
    for (auto& kv : items) v.object.push_back({kv.first, kv.second});
    return v;
}
inline Value arr(std::initializer_list<Value> items) {
    Value v; v.type = Value::Array;
    for (auto& x : items) v.array.push_back(x);
    return v;
}
inline Value num(double x) { Value v; v.type = Value::Number; v.number = x; return v; }
inline Value str(const std::string& s) { Value v; v.type = Value::String; v.string = s; return v; }
inline Value boolean(bool b) { Value v; v.type = Value::Bool; v.boolean = b; return v; }

}  // namespace jsonmin
