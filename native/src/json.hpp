#pragma once

// Minimal recursive-descent JSON parser for small config files (settings,
// currency cache). Parses the full document instead of substring-scanning, so
// key names inside string values can never be mistaken for keys.

#include <charconv>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

namespace feathercast::json {

struct Member;

struct Value {
  enum class Type { Null, Bool, Number, String, Array, Object };
  Type type = Type::Null;
  union {
    bool boolean;
    double number;
    std::string str;
    std::vector<Value> array;
    std::vector<Member> object;
  };

  Value() noexcept : type(Type::Null), boolean(false) {}
  Value(const Value& other);
  Value(Value&& other) noexcept;
  Value& operator=(const Value& other);
  Value& operator=(Value&& other) noexcept;
  ~Value();

  void Reset() noexcept;
  void SetNull() noexcept { Reset(); }
  void SetBool(bool value) noexcept {
    Reset();
    boolean = value;
    type = Type::Bool;
  }
  void SetNumber(double value) noexcept {
    Reset();
    number = value;
    type = Type::Number;
  }
  std::string& EmplaceString();
  std::vector<Value>& EmplaceArray();
  std::vector<Member>& EmplaceObject();

  const Value* Find(std::string_view key) const;

 private:
  void CopyFrom(const Value& other);
  void MoveFrom(Value&& other) noexcept;
};

struct Member {
  std::string key;
  Value value;
};

static_assert(sizeof(Value) <= sizeof(std::string) + 8,
              "json::Value must remain compact");

inline void Value::Reset() noexcept {
  switch (type) {
    case Type::String:
      std::destroy_at(&str);
      break;
    case Type::Array:
      std::destroy_at(&array);
      break;
    case Type::Object:
      std::destroy_at(&object);
      break;
    case Type::Null:
    case Type::Bool:
    case Type::Number:
      break;
  }
  type = Type::Null;
  boolean = false;
}

inline void Value::CopyFrom(const Value& other) {
  switch (other.type) {
    case Type::Null:
      type = Type::Null;
      boolean = false;
      break;
    case Type::Bool:
      boolean = other.boolean;
      type = Type::Bool;
      break;
    case Type::Number:
      number = other.number;
      type = Type::Number;
      break;
    case Type::String:
      std::construct_at(&str, other.str);
      type = Type::String;
      break;
    case Type::Array:
      std::construct_at(&array, other.array);
      type = Type::Array;
      break;
    case Type::Object:
      std::construct_at(&object, other.object);
      type = Type::Object;
      break;
  }
}

inline void Value::MoveFrom(Value&& other) noexcept {
  switch (other.type) {
    case Type::Null:
      type = Type::Null;
      boolean = false;
      break;
    case Type::Bool:
      boolean = other.boolean;
      type = Type::Bool;
      break;
    case Type::Number:
      number = other.number;
      type = Type::Number;
      break;
    case Type::String:
      std::construct_at(&str, std::move(other.str));
      type = Type::String;
      break;
    case Type::Array:
      std::construct_at(&array, std::move(other.array));
      type = Type::Array;
      break;
    case Type::Object:
      std::construct_at(&object, std::move(other.object));
      type = Type::Object;
      break;
  }
}

inline Value::Value(const Value& other) : type(Type::Null), boolean(false) {
  CopyFrom(other);
}

inline Value::Value(Value&& other) noexcept : type(Type::Null), boolean(false) {
  MoveFrom(std::move(other));
}

inline Value& Value::operator=(const Value& other) {
  if (this != &other) {
    Reset();
    CopyFrom(other);
  }
  return *this;
}

inline Value& Value::operator=(Value&& other) noexcept {
  if (this != &other) {
    Reset();
    MoveFrom(std::move(other));
  }
  return *this;
}

inline Value::~Value() { Reset(); }

inline std::string& Value::EmplaceString() {
  Reset();
  std::construct_at(&str);
  type = Type::String;
  return str;
}

inline std::vector<Value>& Value::EmplaceArray() {
  Reset();
  std::construct_at(&array);
  type = Type::Array;
  return array;
}

inline std::vector<Member>& Value::EmplaceObject() {
  Reset();
  std::construct_at(&object);
  type = Type::Object;
  return object;
}

inline const Value* Value::Find(std::string_view key) const {
  if (type != Type::Object) return nullptr;
  for (const auto& member : object) {
    if (member.key == key) return &member.value;
  }
  return nullptr;
}

namespace detail {

struct Parser {
  std::string_view text;
  size_t pos = 0;
  int depth = 0;
  static constexpr int kMaxDepth = 64;

  void SkipWs() {
    while (pos < text.size()) {
      const char ch = text[pos];
      if (ch != ' ' && ch != '\t' && ch != '\r' && ch != '\n') break;
      ++pos;
    }
  }

  bool Literal(std::string_view word) {
    if (text.compare(pos, word.size(), word) != 0) return false;
    pos += word.size();
    return true;
  }

  static void AppendUtf8(std::string& out, uint32_t cp) {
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

  bool ParseHex4(uint32_t& out) {
    if (pos + 4 > text.size()) return false;
    out = 0;
    for (int i = 0; i < 4; ++i) {
      const char ch = text[pos++];
      out <<= 4;
      if (ch >= '0' && ch <= '9') out |= static_cast<uint32_t>(ch - '0');
      else if (ch >= 'a' && ch <= 'f') out |= static_cast<uint32_t>(ch - 'a' + 10);
      else if (ch >= 'A' && ch <= 'F') out |= static_cast<uint32_t>(ch - 'A' + 10);
      else return false;
    }
    return true;
  }

  bool ScanString(std::string* out) {
    if (pos >= text.size() || text[pos] != '"') return false;
    ++pos;
    size_t spanStart = pos;
    auto flushSpan = [&] {
      if (out && pos > spanStart) {
        out->append(text.data() + spanStart, pos - spanStart);
      }
    };
    while (pos < text.size()) {
      const unsigned char ch = static_cast<unsigned char>(text[pos]);
      if (ch == '"') {
        flushSpan();
        ++pos;
        return true;
      }
      if (ch == '\\') {
        flushSpan();
        ++pos;
        if (pos >= text.size()) return false;
        const char esc = text[pos++];
        switch (esc) {
          case '"': if (out) out->push_back('"'); break;
          case '\\': if (out) out->push_back('\\'); break;
          case '/': if (out) out->push_back('/'); break;
          case 'b': if (out) out->push_back('\b'); break;
          case 'f': if (out) out->push_back('\f'); break;
          case 'n': if (out) out->push_back('\n'); break;
          case 'r': if (out) out->push_back('\r'); break;
          case 't': if (out) out->push_back('\t'); break;
          case 'u': {
            uint32_t cp = 0;
            if (!ParseHex4(cp)) return false;
            if (cp >= 0xD800 && cp <= 0xDBFF) {  // high surrogate: expect a low one
              if (pos + 1 >= text.size() || text[pos] != '\\' || text[pos + 1] != 'u') return false;
              pos += 2;
              uint32_t low = 0;
              if (!ParseHex4(low) || low < 0xDC00 || low > 0xDFFF) return false;
              cp = 0x10000 + ((cp - 0xD800) << 10) + (low - 0xDC00);
            } else if (cp >= 0xDC00 && cp <= 0xDFFF) {
              return false;  // lone low surrogate
            }
            if (out) AppendUtf8(*out, cp);
            break;
          }
          default:
            return false;
        }
        spanStart = pos;
        continue;
      }
      if (ch < 0x20) return false;  // raw control char
      if (ch < 0x80) {
        ++pos;
        continue;
      }
      // Enforce valid UTF-8 sequences (RFC 8259 Section 8.1 / RFC 3629).
      if (ch >= 0xC2 && ch <= 0xDF) {
        if (pos + 1 >= text.size()) return false;
        const unsigned char b1 = static_cast<unsigned char>(text[pos + 1]);
        if ((b1 & 0xC0) != 0x80) return false;
        pos += 2;
      } else if (ch >= 0xE0 && ch <= 0xEF) {
        if (pos + 2 >= text.size()) return false;
        const unsigned char b1 = static_cast<unsigned char>(text[pos + 1]);
        const unsigned char b2 = static_cast<unsigned char>(text[pos + 2]);
        if ((b1 & 0xC0) != 0x80 || (b2 & 0xC0) != 0x80) return false;
        if (ch == 0xE0 && b1 < 0xA0) return false;  // overlong
        if (ch == 0xED && b1 > 0x9F) return false;  // UTF-16 surrogate
        pos += 3;
      } else if (ch >= 0xF0 && ch <= 0xF4) {
        if (pos + 3 >= text.size()) return false;
        const unsigned char b1 = static_cast<unsigned char>(text[pos + 1]);
        const unsigned char b2 = static_cast<unsigned char>(text[pos + 2]);
        const unsigned char b3 = static_cast<unsigned char>(text[pos + 3]);
        if ((b1 & 0xC0) != 0x80 || (b2 & 0xC0) != 0x80 || (b3 & 0xC0) != 0x80) return false;
        if (ch == 0xF0 && b1 < 0x90) return false;  // overlong
        if (ch == 0xF4 && b1 > 0x8F) return false;  // > U+10FFFF
        pos += 4;
      } else {
        return false;
      }
    }
    return false;  // unterminated
  }

  bool ParseString(std::string& out) { return ScanString(&out); }

  // Strict RFC 8259 Section 6 number grammar:
  //   -?(0|[1-9][0-9]*)(\.[0-9]+)?([eE][+-]?[0-9]+)?
  bool ScanNumber(double* outValue) {
    size_t p = pos;
    if (p < text.size() && text[p] == '-') ++p;
    if (p >= text.size()) return false;
    if (text[p] == '0') {
      ++p;
      if (p < text.size() && text[p] >= '0' && text[p] <= '9') {
        pos = p;
        return false;
      }
    } else if (text[p] >= '1' && text[p] <= '9') {
      ++p;
      while (p < text.size() && text[p] >= '0' && text[p] <= '9') ++p;
    } else {
      return false;
    }
    if (p < text.size() && text[p] == '.') {
      ++p;
      if (p >= text.size() || text[p] < '0' || text[p] > '9') {
        pos = p;
        return false;
      }
      while (p < text.size() && text[p] >= '0' && text[p] <= '9') ++p;
    }
    if (p < text.size() && (text[p] == 'e' || text[p] == 'E')) {
      ++p;
      if (p < text.size() && (text[p] == '+' || text[p] == '-')) ++p;
      if (p >= text.size() || text[p] < '0' || text[p] > '9') {
        pos = p;
        return false;
      }
      while (p < text.size() && text[p] >= '0' && text[p] <= '9') ++p;
    }
    double parsed = 0;
    const auto result = std::from_chars(text.data() + pos, text.data() + p, parsed);
    if (result.ptr != text.data() + p) return false;
    if (result.ec == std::errc::result_out_of_range) {
      // Too small to represent ("1e-400") reads as zero. Too large ("1e400")
      // has no finite value, so the document is rejected rather than handing
      // infinity to callers that cast numbers to integers.
      char stackBuf[128];
      const size_t len = p - pos;
      if (len < sizeof(stackBuf)) {
        std::memcpy(stackBuf, text.data() + pos, len);
        stackBuf[len] = '\0';
        parsed = std::strtod(stackBuf, nullptr);
      } else {
        const std::string literal(text.data() + pos, len);
        parsed = std::strtod(literal.c_str(), nullptr);
      }
      if (!std::isfinite(parsed)) return false;
    } else if (result.ec != std::errc{}) {
      return false;
    }
    pos = p;
    if (outValue) *outValue = parsed;
    return true;
  }

  bool ParseNumber(Value& out) {
    double parsed = 0.0;
    if (!ScanNumber(&parsed)) return false;
    out.SetNumber(parsed);
    return true;
  }

  bool ParseValue(Value& out) {
    if (++depth > kMaxDepth) return false;
    SkipWs();
    if (pos >= text.size()) return false;
    bool ok = false;
    const char ch = text[pos];
    if (ch == '"') {
      ok = ParseString(out.EmplaceString());
    } else if (ch == '{') {
      ++pos;
      ok = ParseMembers(out.EmplaceObject());
    } else if (ch == '[') {
      ++pos;
      ok = ParseElements(out.EmplaceArray());
    } else if (ch == 't') {
      out.SetBool(true);
      ok = Literal("true");
    } else if (ch == 'f') {
      out.SetBool(false);
      ok = Literal("false");
    } else if (ch == 'n') {
      out.SetNull();
      ok = Literal("null");
    } else {
      ok = ParseNumber(out);
    }
    --depth;
    return ok;
  }

  bool ValidateValue() {
    if (++depth > kMaxDepth) return false;
    SkipWs();
    if (pos >= text.size()) return false;
    bool ok = false;
    const char ch = text[pos];
    if (ch == '"') {
      ok = ScanString(nullptr);
    } else if (ch == '{') {
      ++pos;
      ok = ValidateMembers();
    } else if (ch == '[') {
      ++pos;
      ok = ValidateElements();
    } else if (ch == 't') {
      ok = Literal("true");
    } else if (ch == 'f') {
      ok = Literal("false");
    } else if (ch == 'n') {
      ok = Literal("null");
    } else {
      ok = ScanNumber(nullptr);
    }
    --depth;
    return ok;
  }

  bool ValidateMembers() {
    SkipWs();
    if (pos < text.size() && text[pos] == '}') {
      ++pos;
      return true;
    }
    while (pos < text.size()) {
      SkipWs();
      if (!ScanString(nullptr)) return false;
      SkipWs();
      if (pos >= text.size() || text[pos] != ':') return false;
      ++pos;
      if (!ValidateValue()) return false;
      SkipWs();
      if (pos >= text.size()) return false;
      if (text[pos] == ',') {
        ++pos;
        continue;
      }
      if (text[pos] == '}') {
        ++pos;
        return true;
      }
      return false;
    }
    return false;
  }

  bool ValidateElements() {
    SkipWs();
    if (pos < text.size() && text[pos] == ']') {
      ++pos;
      return true;
    }
    while (pos < text.size()) {
      if (!ValidateValue()) return false;
      SkipWs();
      if (pos >= text.size()) return false;
      if (text[pos] == ',') {
        ++pos;
        continue;
      }
      if (text[pos] == ']') {
        ++pos;
        return true;
      }
      return false;
    }
    return false;
  }

  bool ParseMembers(std::vector<Member>& out) {
    SkipWs();
    if (pos < text.size() && text[pos] == '}') {
      ++pos;
      return true;
    }
    while (pos < text.size()) {
      SkipWs();
      Member member;
      if (!ParseString(member.key)) return false;
      SkipWs();
      if (pos >= text.size() || text[pos] != ':') return false;
      ++pos;
      if (!ParseValue(member.value)) return false;
      out.push_back(std::move(member));
      SkipWs();
      if (pos >= text.size()) return false;
      if (text[pos] == ',') {
        ++pos;
        continue;
      }
      if (text[pos] == '}') {
        ++pos;
        return true;
      }
      return false;
    }
    return false;
  }

  bool ParseElements(std::vector<Value>& out) {
    SkipWs();
    if (pos < text.size() && text[pos] == ']') {
      ++pos;
      return true;
    }
    while (pos < text.size()) {
      Value element;
      if (!ParseValue(element)) return false;
      out.push_back(std::move(element));
      SkipWs();
      if (pos >= text.size()) return false;
      if (text[pos] == ',') {
        ++pos;
        continue;
      }
      if (text[pos] == ']') {
        ++pos;
        return true;
      }
      return false;
    }
    return false;
  }
};

}  // namespace detail

// Converts a number to an integer type only when it fits. A plain range check
// against static_cast<double>(max) is not enough: for 64-bit types that bound
// rounds up to 2^63, and casting 2^63 back is undefined behavior.
template <typename Integer>
inline std::optional<Integer> ToInteger(double number) {
  static_assert(std::is_integral_v<Integer> && std::is_signed_v<Integer>);
  if (!std::isfinite(number)) return std::nullopt;
  // -2^(N-1) and 2^(N-1) are exact powers of two for every signed type.
  const double limit = -static_cast<double>(std::numeric_limits<Integer>::min());
  if (number < -limit || number >= limit) return std::nullopt;
  return static_cast<Integer>(number);
}

inline bool Validate(std::string_view text, size_t* errorOffset = nullptr) {
  detail::Parser parser{text};
  bool valid = parser.ValidateValue();
  if (valid) {
    parser.SkipWs();
    valid = parser.pos == text.size();
  }
  if (!valid && errorOffset) *errorOffset = parser.pos;
  return valid;
}

inline std::optional<Value> Parse(std::string_view text) {
  // Editors on Windows like to save a UTF-8 byte order mark; it is not JSON.
  if (text.starts_with("\xEF\xBB\xBF")) text.remove_prefix(3);
  detail::Parser parser{text};
  Value value;
  if (!parser.ParseValue(value)) return std::nullopt;
  parser.SkipWs();
  if (parser.pos != text.size()) return std::nullopt;  // trailing garbage
  return value;
}

}  // namespace feathercast::json
