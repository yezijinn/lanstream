#pragma once
#ifndef ETHER_STREAM_AUTOMATION_JSON_H
#define ETHER_STREAM_AUTOMATION_JSON_H

// Minimal JSON value used by the desktop MCP client/server and tuner.
// The streamer has no third-party JSON dependency, so keep this self-contained.

#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <iomanip>
#include <limits>
#include <map>
#include <sstream>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace automation {
namespace json {

class Value {
public:
    enum class Type { Null, Bool, Number, String, Array, Object };
    using Array = std::vector<Value>;
    using Object = std::map<std::string, Value>;

    Value() = default;
    Value(std::nullptr_t) {}
    Value(bool v) : type_(Type::Bool), bool_(v) {}
    Value(int v) : type_(Type::Number), number_(v) {}
    Value(long v) : type_(Type::Number), number_(static_cast<double>(v)) {}
    Value(long long v) : type_(Type::Number), number_(static_cast<double>(v)) {}
    Value(unsigned v) : type_(Type::Number), number_(v) {}
    Value(double v) : type_(Type::Number), number_(v) {}
    Value(const char* v) : type_(Type::String), string_(v ? v : "") {}
    Value(std::string v) : type_(Type::String), string_(std::move(v)) {}
    Value(Array v) : type_(Type::Array), array_(std::move(v)) {}
    Value(Object v) : type_(Type::Object), object_(std::move(v)) {}

    static Value array() { return Value(Array{}); }
    static Value object() { return Value(Object{}); }

    Type type() const { return type_; }
    bool isNull() const { return type_ == Type::Null; }
    bool isBool() const { return type_ == Type::Bool; }
    bool isNumber() const { return type_ == Type::Number; }
    bool isString() const { return type_ == Type::String; }
    bool isArray() const { return type_ == Type::Array; }
    bool isObject() const { return type_ == Type::Object; }

    bool asBool(bool fallback = false) const {
        if (type_ == Type::Bool) return bool_;
        if (type_ == Type::Number) return number_ != 0;
        return fallback;
    }
    double asDouble(double fallback = 0) const {
        if (type_ == Type::Number) return number_;
        if (type_ == Type::Bool) return bool_ ? 1 : 0;
        return fallback;
    }
    long long asInt(long long fallback = 0) const {
        if (type_ == Type::Number) return static_cast<long long>(number_);
        if (type_ == Type::Bool) return bool_ ? 1 : 0;
        return fallback;
    }
    const std::string& asString() const { return string_; }
    std::string asString(const std::string& fallback) const {
        return type_ == Type::String ? string_ : fallback;
    }
    const Array& asArray() const { return array_; }
    Array& asArray() { return array_; }
    const Object& asObject() const { return object_; }
    Object& asObject() { return object_; }

    bool contains(const std::string& key) const { return object_.find(key) != object_.end(); }
    const Value& at(const std::string& key) const {
        static const Value empty;
        auto it = object_.find(key);
        return it == object_.end() ? empty : it->second;
    }
    Value& operator[](const std::string& key) {
        if (type_ != Type::Object) { type_ = Type::Object; object_.clear(); }
        return object_[key];
    }
    const Value& operator[](const std::string& key) const { return at(key); }
    Value& operator[](std::size_t index) { return array_.at(index); }
    const Value& operator[](std::size_t index) const { return array_.at(index); }

    std::size_t size() const {
        if (type_ == Type::Array) return array_.size();
        if (type_ == Type::Object) return object_.size();
        return 0;
    }
    bool empty() const { return size() == 0; }
    void push_back(Value v) {
        if (type_ != Type::Array) { type_ = Type::Array; array_.clear(); }
        array_.push_back(std::move(v));
    }
    void set(const std::string& key, Value v) { (*this)[key] = std::move(v); }

    std::string dump() const {
        std::string out;
        write(out);
        return out;
    }

    void write(std::string& out) const {
        switch (type_) {
        case Type::Null: out += "null"; break;
        case Type::Bool: out += bool_ ? "true" : "false"; break;
        case Type::Number: writeNumber(out); break;
        case Type::String: writeString(out, string_); break;
        case Type::Array: {
            out += '[';
            for (std::size_t i = 0; i < array_.size(); ++i) {
                if (i) out += ',';
                array_[i].write(out);
            }
            out += ']';
            break;
        }
        case Type::Object: {
            out += '{';
            bool first = true;
            for (const auto& item : object_) {
                if (!first) out += ',';
                first = false;
                writeString(out, item.first);
                out += ':';
                item.second.write(out);
            }
            out += '}';
            break;
        }
        }
    }

    static Value parse(const std::string& text, std::string* error = nullptr) {
        Parser parser(text);
        try {
            Value v = parser.parseValue();
            parser.skip();
            if (!parser.done()) throw std::runtime_error("trailing characters");
            return v;
        } catch (const std::exception& e) {
            if (error) *error = e.what();
            return Value();
        }
    }

private:
    void writeNumber(std::string& out) const {
        if (!std::isfinite(number_)) { out += "null"; return; }
        const double rounded = std::floor(number_);
        if (rounded == number_ && std::fabs(number_) < 1e15) {
            out += std::to_string(static_cast<long long>(number_));
            return;
        }
        std::ostringstream stream;
        stream.imbue(std::locale::classic());
        stream << std::setprecision(15) << number_;
        out += stream.str();
    }

    static void writeString(std::string& out, const std::string& s) {
        out += '"';
        for (unsigned char c : s) {
            switch (c) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\b': out += "\\b"; break;
            case '\f': out += "\\f"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (c < 0x20) {
                    char buf[8]{};
                    std::snprintf(buf, sizeof(buf), "\\u%04X", static_cast<unsigned>(c));
                    out += buf;
                } else {
                    out += static_cast<char>(c);
                }
            }
        }
        out += '"';
    }

    class Parser {
    public:
        explicit Parser(const std::string& text) : text_(text) {}
        void skip() {
            while (pos_ < text_.size()) {
                const char c = text_[pos_];
                if (c == ' ' || c == '\t' || c == '\r' || c == '\n') { ++pos_; continue; }
                break;
            }
        }
        bool done() const { return pos_ >= text_.size(); }

        Value parseValue() {
            skip();
            if (done()) throw std::runtime_error("unexpected end of JSON");
            const char c = text_[pos_];
            if (c == '{') return parseObject();
            if (c == '[') return parseArray();
            if (c == '"') return Value(parseString());
            if (c == 't') { expect("true"); return Value(true); }
            if (c == 'f') { expect("false"); return Value(false); }
            if (c == 'n') { expect("null"); return Value(); }
            return parseNumber();
        }

    private:
        void expect(const char* word) {
            const std::size_t n = std::char_traits<char>::length(word);
            if (text_.compare(pos_, n, word) != 0) throw std::runtime_error("invalid literal");
            pos_ += n;
        }
        Value parseObject() {
            ++pos_;
            Object object;
            skip();
            if (peek('}')) { ++pos_; return Value(std::move(object)); }
            for (;;) {
                skip();
                if (!peek('"')) throw std::runtime_error("object key expected");
                std::string key = parseString();
                skip();
                if (!peek(':')) throw std::runtime_error("':' expected");
                ++pos_;
                object[key] = parseValue();
                skip();
                if (peek(',')) { ++pos_; continue; }
                if (peek('}')) { ++pos_; break; }
                throw std::runtime_error("',' or '}' expected");
            }
            return Value(std::move(object));
        }
        Value parseArray() {
            ++pos_;
            Array array;
            skip();
            if (peek(']')) { ++pos_; return Value(std::move(array)); }
            for (;;) {
                array.push_back(parseValue());
                skip();
                if (peek(',')) { ++pos_; continue; }
                if (peek(']')) { ++pos_; break; }
                throw std::runtime_error("',' or ']' expected");
            }
            return Value(std::move(array));
        }
        std::string parseString() {
            ++pos_;
            std::string out;
            while (pos_ < text_.size()) {
                const char c = text_[pos_++];
                if (c == '"') return out;
                if (c != '\\') { out += c; continue; }
                if (pos_ >= text_.size()) throw std::runtime_error("bad escape");
                const char e = text_[pos_++];
                switch (e) {
                case '"': out += '"'; break;
                case '\\': out += '\\'; break;
                case '/': out += '/'; break;
                case 'b': out += '\b'; break;
                case 'f': out += '\f'; break;
                case 'n': out += '\n'; break;
                case 'r': out += '\r'; break;
                case 't': out += '\t'; break;
                case 'u': out += parseUnicode(); break;
                default: throw std::runtime_error("bad escape");
                }
            }
            throw std::runtime_error("unterminated string");
        }
        std::string parseUnicode() {
            unsigned code = 0;
            for (int i = 0; i < 4; ++i) {
                if (pos_ >= text_.size()) throw std::runtime_error("bad unicode escape");
                const char c = text_[pos_++];
                code <<= 4;
                if (c >= '0' && c <= '9') code |= static_cast<unsigned>(c - '0');
                else if (c >= 'a' && c <= 'f') code |= static_cast<unsigned>(c - 'a' + 10);
                else if (c >= 'A' && c <= 'F') code |= static_cast<unsigned>(c - 'A' + 10);
                else throw std::runtime_error("bad unicode escape");
            }
            std::string out;
            if (code < 0x80) {
                out += static_cast<char>(code);
            } else if (code < 0x800) {
                out += static_cast<char>(0xC0 | (code >> 6));
                out += static_cast<char>(0x80 | (code & 0x3F));
            } else {
                out += static_cast<char>(0xE0 | (code >> 12));
                out += static_cast<char>(0x80 | ((code >> 6) & 0x3F));
                out += static_cast<char>(0x80 | (code & 0x3F));
            }
            return out;
        }
        Value parseNumber() {
            const std::size_t start = pos_;
            if (pos_ < text_.size() && (text_[pos_] == '-' || text_[pos_] == '+')) ++pos_;
            while (pos_ < text_.size() && std::isdigit(static_cast<unsigned char>(text_[pos_]))) ++pos_;
            if (pos_ < text_.size() && text_[pos_] == '.') {
                ++pos_;
                while (pos_ < text_.size() && std::isdigit(static_cast<unsigned char>(text_[pos_]))) ++pos_;
            }
            if (pos_ < text_.size() && (text_[pos_] == 'e' || text_[pos_] == 'E')) {
                ++pos_;
                if (pos_ < text_.size() && (text_[pos_] == '-' || text_[pos_] == '+')) ++pos_;
                while (pos_ < text_.size() && std::isdigit(static_cast<unsigned char>(text_[pos_]))) ++pos_;
            }
            if (start == pos_) throw std::runtime_error("number expected");
            const std::string token = text_.substr(start, pos_ - start);
            return Value(std::strtod(token.c_str(), nullptr));
        }
        bool peek(char c) const { return pos_ < text_.size() && text_[pos_] == c; }

        const std::string& text_;
        std::size_t pos_ = 0;
    };

    Type type_ = Type::Null;
    bool bool_ = false;
    double number_ = 0;
    std::string string_;
    Array array_;
    Object object_;
};

} // namespace json
} // namespace automation

#endif
