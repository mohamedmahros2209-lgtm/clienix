#pragma once

#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <iomanip>
#include <map>
#include <sstream>
#include <stdexcept>
#include <string>
#include <variant>
#include <vector>

namespace clienix {

struct JsonValue;
using JsonArray = std::vector<JsonValue>;
using JsonObject = std::map<std::string, JsonValue>;

struct JsonValue {
  using Variant = std::variant<std::nullptr_t, bool, int64_t, double, std::string, JsonArray, JsonObject>;
  Variant data{nullptr};

  JsonValue() = default;
  JsonValue(std::nullptr_t) : data(nullptr) {}
  JsonValue(bool b) : data(b) {}
  JsonValue(int i) : data(static_cast<int64_t>(i)) {}
  JsonValue(int64_t i) : data(i) {}
  JsonValue(double d) : data(d) {}
  JsonValue(const char* s) : data(std::string(s ? s : "")) {}
  JsonValue(std::string s) : data(std::move(s)) {}
  JsonValue(JsonArray arr) : data(std::move(arr)) {}
  JsonValue(JsonObject obj) : data(std::move(obj)) {}

  bool is_null() const { return std::holds_alternative<std::nullptr_t>(data); }
  bool is_bool() const { return std::holds_alternative<bool>(data); }
  bool is_int() const { return std::holds_alternative<int64_t>(data); }
  bool is_double() const { return std::holds_alternative<double>(data); }
  bool is_number() const { return is_int() || is_double(); }
  bool is_string() const { return std::holds_alternative<std::string>(data); }
  bool is_array() const { return std::holds_alternative<JsonArray>(data); }
  bool is_object() const { return std::holds_alternative<JsonObject>(data); }

  bool as_bool(bool def = false) const {
    if (auto* p = std::get_if<bool>(&data)) return *p;
    if (auto* p = std::get_if<int64_t>(&data)) return *p != 0;
    return def;
  }

  int64_t as_int(int64_t def = 0) const {
    if (auto* p = std::get_if<int64_t>(&data)) return *p;
    if (auto* p = std::get_if<double>(&data)) return static_cast<int64_t>(*p);
    if (auto* p = std::get_if<bool>(&data)) return *p ? 1 : 0;
    if (auto* p = std::get_if<std::string>(&data)) {
      try { return std::stoll(*p); } catch (...) { return def; }
    }
    return def;
  }

  double as_double(double def = 0.0) const {
    if (auto* p = std::get_if<double>(&data)) return *p;
    if (auto* p = std::get_if<int64_t>(&data)) return static_cast<double>(*p);
    if (auto* p = std::get_if<std::string>(&data)) {
      try { return std::stod(*p); } catch (...) { return def; }
    }
    return def;
  }

  std::string as_string(const std::string& def = "") const {
    if (auto* p = std::get_if<std::string>(&data)) return *p;
    if (auto* p = std::get_if<int64_t>(&data)) return std::to_string(*p);
    if (auto* p = std::get_if<double>(&data)) {
      std::ostringstream os;
      os << *p;
      return os.str();
    }
    if (auto* p = std::get_if<bool>(&data)) return *p ? "true" : "false";
    return def;
  }

  const JsonArray& as_array() const {
    static const JsonArray empty;
    if (auto* p = std::get_if<JsonArray>(&data)) return *p;
    return empty;
  }

  JsonArray& as_array_mut() {
    if (!is_array()) data = JsonArray{};
    return std::get<JsonArray>(data);
  }

  const JsonObject& as_object() const {
    static const JsonObject empty;
    if (auto* p = std::get_if<JsonObject>(&data)) return *p;
    return empty;
  }

  JsonObject& as_object_mut() {
    if (!is_object()) data = JsonObject{};
    return std::get<JsonObject>(data);
  }

  bool contains(const std::string& key) const {
    if (auto* p = std::get_if<JsonObject>(&data)) {
      return p->find(key) != p->end();
    }
    return false;
  }

  const JsonValue& get(const std::string& key) const {
    static const JsonValue null_val;
    if (auto* p = std::get_if<JsonObject>(&data)) {
      auto it = p->find(key);
      if (it != p->end()) return it->second;
    }
    return null_val;
  }

  JsonValue& operator[](const std::string& key) {
    return as_object_mut()[key];
  }

  static JsonValue array() { return JsonValue(JsonArray{}); }
  static JsonValue object() { return JsonValue(JsonObject{}); }

  static std::string escape_string(const std::string& s) {
    std::string out;
    out.reserve(s.size() + 8);
    out.push_back('"');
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
            char buf[8];
            std::snprintf(buf, sizeof(buf), "\\u%04x", static_cast<unsigned int>(c));
            out += buf;
          } else {
            out.push_back(static_cast<char>(c));
          }
          break;
      }
    }
    out.push_back('"');
    return out;
  }

  std::string dump(int indent = -1, int depth = 0) const {
    if (is_null()) return "null";
    if (is_bool()) return as_bool() ? "true" : "false";
    if (is_int()) return std::to_string(std::get<int64_t>(data));
    if (is_double()) {
      double d = std::get<double>(data);
      if (!std::isfinite(d)) return "null";
      std::ostringstream os;
      os << std::setprecision(15) << d;
      return os.str();
    }
    if (is_string()) return escape_string(std::get<std::string>(data));

    if (is_array()) {
      const auto& arr = std::get<JsonArray>(data);
      if (arr.empty()) return "[]";
      std::string out = "[";
      for (size_t i = 0; i < arr.size(); ++i) {
        if (i > 0) out += ',';
        if (indent >= 0) {
          out += '\n';
          out.append(static_cast<size_t>((depth + 1) * indent), ' ');
        }
        out += arr[i].dump(indent, depth + 1);
      }
      if (indent >= 0) {
        out += '\n';
        out.append(static_cast<size_t>(depth * indent), ' ');
      }
      out += ']';
      return out;
    }

    const auto& obj = std::get<JsonObject>(data);
    if (obj.empty()) return "{}";
    std::string out = "{";
    size_t idx = 0;
    for (const auto& [k, v] : obj) {
      if (idx++ > 0) out += ',';
      if (indent >= 0) {
        out += '\n';
        out.append(static_cast<size_t>((depth + 1) * indent), ' ');
      }
      out += escape_string(k);
      out += (indent >= 0 ? ": " : ":");
      out += v.dump(indent, depth + 1);
    }
    if (indent >= 0) {
      out += '\n';
      out.append(static_cast<size_t>(depth * indent), ' ');
    }
    out += '}';
    return out;
  }

  static JsonValue parse(const std::string& input, bool* ok = nullptr) {
    struct Parser {
      const std::string& s;
      size_t pos = 0;

      void skip_ws() {
        if (pos == 0 && s.size() >= 3 &&
            static_cast<unsigned char>(s[0]) == 0xEF &&
            static_cast<unsigned char>(s[1]) == 0xBB &&
            static_cast<unsigned char>(s[2]) == 0xBF) {
          pos = 3;
        }
        while (pos < s.size() && (s[pos] == ' ' || s[pos] == '\t' || s[pos] == '\n' || s[pos] == '\r')) {
          ++pos;
        }
      }

      static void append_utf8(std::string& out, uint32_t cp) {
        if (cp <= 0x7F) {
          out.push_back(static_cast<char>(cp));
        } else if (cp <= 0x7FF) {
          out.push_back(static_cast<char>(0xC0 | ((cp >> 6) & 0x1F)));
          out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        } else if (cp <= 0xFFFF) {
          out.push_back(static_cast<char>(0xE0 | ((cp >> 12) & 0x0F)));
          out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
          out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        } else {
          out.push_back(static_cast<char>(0xF0 | ((cp >> 18) & 0x07)));
          out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
          out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
          out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        }
      }

      uint32_t parse_hex4() {
        if (pos + 4 > s.size()) throw std::runtime_error("eof in unicode escape");
        uint32_t val = 0;
        for (int i = 0; i < 4; ++i) {
          char c = s[pos++];
          val <<= 4;
          if (c >= '0' && c <= '9') val |= static_cast<uint32_t>(c - '0');
          else if (c >= 'a' && c <= 'f') val |= static_cast<uint32_t>(c - 'a' + 10);
          else if (c >= 'A' && c <= 'F') val |= static_cast<uint32_t>(c - 'A' + 10);
          else throw std::runtime_error("invalid hex digit");
        }
        return val;
      }

      std::string parse_string() {
        if (pos >= s.size() || s[pos] != '"') throw std::runtime_error("expected string");
        ++pos;
        std::string out;
        while (pos < s.size()) {
          char c = s[pos++];
          if (c == '"') return out;
          if (c == '\\') {
            if (pos >= s.size()) throw std::runtime_error("eof in escape");
            char e = s[pos++];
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
                uint32_t cp = parse_hex4();
                if (cp >= 0xD800 && cp <= 0xDBFF && pos + 2 <= s.size() && s[pos] == '\\' && s[pos + 1] == 'u') {
                  pos += 2;
                  uint32_t low = parse_hex4();
                  if (low >= 0xDC00 && low <= 0xDFFF) {
                    cp = 0x10000 + (((cp - 0xD800) << 10) | (low - 0xDC00));
                  }
                }
                append_utf8(out, cp);
                break;
              }
              default:
                throw std::runtime_error("invalid escape");
            }
          } else {
            out.push_back(c);
          }
        }
        throw std::runtime_error("unterminated string");
      }

      JsonValue parse_value() {
        skip_ws();
        if (pos >= s.size()) throw std::runtime_error("unexpected eof");
        char c = s[pos];
        if (c == '"') return JsonValue(parse_string());
        if (c == '{') {
          ++pos;
          JsonObject obj;
          skip_ws();
          if (pos < s.size() && s[pos] == '}') { ++pos; return JsonValue(std::move(obj)); }
          while (true) {
            skip_ws();
            std::string key = parse_string();
            skip_ws();
            if (pos >= s.size() || s[pos] != ':') throw std::runtime_error("expected ':'");
            ++pos;
            obj[std::move(key)] = parse_value();
            skip_ws();
            if (pos < s.size() && s[pos] == ',') { ++pos; continue; }
            if (pos < s.size() && s[pos] == '}') { ++pos; break; }
            throw std::runtime_error("expected ',' or '}'");
          }
          return JsonValue(std::move(obj));
        }
        if (c == '[') {
          ++pos;
          JsonArray arr;
          skip_ws();
          if (pos < s.size() && s[pos] == ']') { ++pos; return JsonValue(std::move(arr)); }
          while (true) {
            arr.push_back(parse_value());
            skip_ws();
            if (pos < s.size() && s[pos] == ',') { ++pos; continue; }
            if (pos < s.size() && s[pos] == ']') { ++pos; break; }
            throw std::runtime_error("expected ',' or ']'");
          }
          return JsonValue(std::move(arr));
        }
        if (s.compare(pos, 4, "true") == 0) { pos += 4; return JsonValue(true); }
        if (s.compare(pos, 5, "false") == 0) { pos += 5; return JsonValue(false); }
        if (s.compare(pos, 4, "null") == 0) { pos += 4; return JsonValue(nullptr); }
        if (c == '-' || (c >= '0' && c <= '9')) {
          size_t start = pos;
          bool is_flt = false;
          if (s[pos] == '-') ++pos;
          while (pos < s.size() && std::isdigit(static_cast<unsigned char>(s[pos]))) ++pos;
          if (pos < s.size() && s[pos] == '.') {
            is_flt = true;
            ++pos;
            while (pos < s.size() && std::isdigit(static_cast<unsigned char>(s[pos]))) ++pos;
          }
          if (pos < s.size() && (s[pos] == 'e' || s[pos] == 'E')) {
            is_flt = true;
            ++pos;
            if (pos < s.size() && (s[pos] == '+' || s[pos] == '-')) ++pos;
            while (pos < s.size() && std::isdigit(static_cast<unsigned char>(s[pos]))) ++pos;
          }
          std::string num_str = s.substr(start, pos - start);
          if (is_flt) return JsonValue(std::stod(num_str));
          return JsonValue(static_cast<int64_t>(std::stoll(num_str)));
        }
        throw std::runtime_error("invalid json token");
      }
    };

    try {
      Parser p{input};
      JsonValue v = p.parse_value();
      if (ok) *ok = true;
      return v;
    } catch (...) {
      if (ok) *ok = false;
      return JsonValue(nullptr);
    }
  }
};

} // namespace clienix
