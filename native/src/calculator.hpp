#pragma once

#include <windows.h>

#include <algorithm>
#include <array>
#include <charconv>
#include <cstdint>
#include <cmath>
#include <cstdlib>
#include <cwchar>
#include <cwctype>
#include <iterator>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace feathercast::calculator {

struct Result {
  std::wstring expression;
  std::wstring display;
  double value = 0.0;
};

inline std::wstring_view TrimView(std::wstring_view value) {
  while (!value.empty() && std::iswspace(value.front()) != 0) value.remove_prefix(1);
  while (!value.empty() && std::iswspace(value.back()) != 0) value.remove_suffix(1);
  return value;
}

inline std::wstring Trim(std::wstring value) {
  const std::wstring_view trimmed = TrimView(value);
  if (trimmed.size() == value.size()) return value;
  return std::wstring(trimmed);
}

// Formats `value` with at most `significant` significant digits and at most
// `maxDecimals` decimals, without trailing zeros, so binary rounding noise
// ("1650000.0000000002") never shows. Plain notation covers
// 1e-9 <= |value| < 1e15; beyond that scientific notation stays readable.
inline std::wstring FormatSignificant(double value, int significant,
                                      int maxDecimals = 64) {
  if (!std::isfinite(value)) return L"";
  if (value == 0.0) return L"0";

  const int clampedSignificant = std::clamp(significant, 1, 32);
  const int clampedMaxDecimals = std::clamp(maxDecimals, 0, 64);
  char buffer[160];
  const double magnitude = std::fabs(value);
  if (magnitude >= 1e15 || magnitude < 1e-9) {
    const auto result =
        std::to_chars(buffer, buffer + sizeof(buffer), value,
                      std::chars_format::general, clampedSignificant);
    if (result.ec != std::errc{}) return L"";
    const std::size_t length = static_cast<std::size_t>(result.ptr - buffer);
    std::wstring out;
    out.reserve(length);
    for (std::size_t i = 0; i < length; ++i) {
      out.push_back(static_cast<wchar_t>(static_cast<unsigned char>(buffer[i])));
    }
    return out;
  }

  const int integerDigits = static_cast<int>(std::floor(std::log10(magnitude))) + 1;
  const int decimals =
      (std::min)(clampedMaxDecimals, (std::max)(0, clampedSignificant - integerDigits));
  const auto result = std::to_chars(buffer, buffer + sizeof(buffer), value,
                                    std::chars_format::fixed, decimals);
  if (result.ec != std::errc{}) return L"";
  std::string_view formatted(buffer, static_cast<std::size_t>(result.ptr - buffer));
  if (formatted.find('.') != std::string_view::npos) {
    while (!formatted.empty() && formatted.back() == '0') formatted.remove_suffix(1);
    if (!formatted.empty() && formatted.back() == '.') formatted.remove_suffix(1);
  }
  if (formatted == "-0") return L"0";
  std::wstring out;
  out.reserve(formatted.size());
  for (const char ch : formatted) {
    out.push_back(static_cast<wchar_t>(static_cast<unsigned char>(ch)));
  }
  return out;
}

inline std::wstring FormatNumber(double value) {
  return FormatSignificant(value, 15);
}

// The user's locale decimal separator, read once. Only '.' and ',' are
// recognized; any other separator falls back to '.'.
inline wchar_t UserDecimalSeparator() {
  static const wchar_t separator = [] {
    wchar_t buffer[8]{};
    if (GetLocaleInfoEx(LOCALE_NAME_USER_DEFAULT, LOCALE_SDECIMAL, buffer,
                        static_cast<int>(std::size(buffer))) > 0 &&
        buffer[0] == L',' && buffer[1] == L'\0') {
      return L',';
    }
    return L'.';
  }();
  return separator;
}

// Reads the run of digits, '.' and ',' at text[pos] into `out` with '.' as
// its decimal point and advances `pos` past it. `decimal` (the locale's
// separator) is always the decimal point. The other separator groups
// thousands only in a well-formed grouped number: one to three digits (not
// starting with 0), then one or more separator-plus-three-digit groups, then
// an optional decimal
// part ("1,234,567.5" with '.' as the decimal). Anywhere else a single other
// separator still reads as a decimal point, so "1,5" and "1.5" work in every
// locale. Returns false for a run without digits and for malformed mixes
// ("1.000,5" with '.' as the decimal) rather than guessing.
inline bool ReadDecimal(std::wstring_view text, size_t& pos, wchar_t decimal,
                        std::wstring& out) {
  if (decimal != L',') decimal = L'.';
  const wchar_t group = decimal == L',' ? L'.' : L',';
  auto isDigit = [&](size_t index) {
    return index < text.size() && text[index] >= L'0' && text[index] <= L'9';
  };
  size_t end = pos;
  size_t digits = 0;
  size_t decimals = 0;
  size_t groups = 0;
  for (; end < text.size(); ++end) {
    const wchar_t ch = text[end];
    if (ch >= L'0' && ch <= L'9') ++digits;
    else if (ch == decimal) ++decimals;
    else if (ch == group) ++groups;
    else break;
  }
  if (digits == 0 || decimals > 1) return false;

  bool grouped = false;
  if (groups != 0) {
    // A grouped number never starts with 0: "0,500" is a half.
    size_t index = pos;
    while (isDigit(index)) ++index;
    grouped = index > pos && index - pos <= 3 && text[pos] != L'0';
    size_t groupCount = 0;
    while (grouped && index < end && text[index] == group) {
      grouped = isDigit(index + 1) && isDigit(index + 2) && isDigit(index + 3) &&
                !isDigit(index + 4);
      index += 4;
      ++groupCount;
    }
    if (grouped && index < end && text[index] == decimal) {
      ++index;
      while (isDigit(index)) ++index;
    }
    grouped = grouped && groupCount != 0 && index == end;
    if (!grouped && (groups > 1 || decimals != 0)) return false;
  }

  out.clear();
  out.reserve(end - pos);
  for (size_t i = pos; i < end; ++i) {
    const wchar_t ch = text[i];
    if (ch == group) {
      if (!grouped) out.push_back(L'.');
    } else {
      out.push_back(ch == decimal ? L'.' : ch);
    }
  }
  pos = end;
  return true;
}

// Appends an exponent ("e3", "E-12") at text[pos] to `out`. It needs digits,
// so "5e" or "5eur" leave the 'e' for whatever follows.
inline void ReadExponent(std::wstring_view text, size_t& pos, std::wstring& out) {
  if (pos >= text.size() || (text[pos] != L'e' && text[pos] != L'E')) return;
  size_t index = pos + 1;
  if (index < text.size() && (text[index] == L'+' || text[index] == L'-')) ++index;
  if (index >= text.size() || text[index] < L'0' || text[index] > L'9') return;
  while (index < text.size() && text[index] >= L'0' && text[index] <= L'9') ++index;
  out.append(text.substr(pos, index - pos));
  pos = index;
}

// Zero-allocation decimal + optional exponent parser sharing ReadDecimal's rules.
inline bool ParseDecimalDouble(std::wstring_view text, size_t& pos,
                               wchar_t decimal, bool allowSign, double& outValue) {
  if (decimal != L',') decimal = L'.';
  const wchar_t group = decimal == L',' ? L'.' : L',';
  size_t scan = pos;
  char sign = '\0';
  if (allowSign && scan < text.size() && (text[scan] == L'+' || text[scan] == L'-')) {
    sign = static_cast<char>(text[scan]);
    ++scan;
  }

  auto isDigit = [&](size_t index) {
    return index < text.size() && text[index] >= L'0' && text[index] <= L'9';
  };
  const size_t mantissaStart = scan;
  size_t end = scan;
  size_t digits = 0;
  size_t decimals = 0;
  size_t groups = 0;
  for (; end < text.size(); ++end) {
    const wchar_t ch = text[end];
    if (ch >= L'0' && ch <= L'9') ++digits;
    else if (ch == decimal) ++decimals;
    else if (ch == group) ++groups;
    else break;
  }
  if (digits == 0 || decimals > 1) return false;

  bool grouped = false;
  if (groups != 0) {
    size_t index = mantissaStart;
    while (isDigit(index)) ++index;
    grouped = index > mantissaStart && index - mantissaStart <= 3 &&
              text[mantissaStart] != L'0';
    size_t groupCount = 0;
    while (grouped && index < end && text[index] == group) {
      grouped = isDigit(index + 1) && isDigit(index + 2) && isDigit(index + 3) &&
                !isDigit(index + 4);
      index += 4;
      ++groupCount;
    }
    if (grouped && index < end && text[index] == decimal) {
      ++index;
      while (isDigit(index)) ++index;
    }
    grouped = grouped && groupCount != 0 && index == end;
    if (!grouped && (groups > 1 || decimals != 0)) return false;
  }

  size_t expEnd = end;
  if (end < text.size() && (text[end] == L'e' || text[end] == L'E')) {
    size_t index = end + 1;
    if (index < text.size() && (text[index] == L'+' || text[index] == L'-')) ++index;
    if (index < text.size() && text[index] >= L'0' && text[index] <= L'9') {
      while (index < text.size() && text[index] >= L'0' && text[index] <= L'9') ++index;
      expEnd = index;
    }
  }

  char stackBuf[128];
  std::string heapBuf;
  const size_t maxAsciiLen = (sign == '-' ? 1u : 0u) + (expEnd - mantissaStart);
  char* dst = stackBuf;
  if (maxAsciiLen >= sizeof(stackBuf)) {
    heapBuf.resize(maxAsciiLen + 1);
    dst = heapBuf.data();
  }
  size_t len = 0;
  if (sign == '-') dst[len++] = '-';
  for (size_t i = mantissaStart; i < end; ++i) {
    const wchar_t ch = text[i];
    if (ch == group) {
      if (!grouped) dst[len++] = '.';
    } else {
      dst[len++] = ch == decimal ? '.' : static_cast<char>(ch);
    }
  }
  for (size_t i = end; i < expEnd; ++i) {
    dst[len++] = static_cast<char>(text[i]);
  }
  dst[len] = '\0';

  double parsed = 0.0;
  const auto res = std::from_chars(dst, dst + len, parsed);
  if (res.ptr != dst + len) return false;
  if (res.ec == std::errc::result_out_of_range) {
    parsed = std::strtod(dst, nullptr);
  } else if (res.ec != std::errc{}) {
    return false;
  }
  if (!std::isfinite(parsed)) return false;
  outValue = parsed;
  pos = expEnd;
  return true;
}

// "10:30" is a clock time and "2024-01-15" a date, not a division or a
// subtraction worth showing above apps. "10:2" still divides.
inline bool LooksLikeTimeOrDate(std::wstring_view text) {
  auto digitRun = [&](size_t& index) {
    const size_t start = index;
    while (index < text.size() && text[index] >= L'0' && text[index] <= L'9') ++index;
    return index - start;
  };
  size_t index = 0;
  const size_t first = digitRun(index);
  if (first >= 1 && first <= 2 && index < text.size() && text[index] == L':') {
    ++index;
    if (digitRun(index) != 2) return false;
    if (index < text.size() && text[index] == L':') {
      ++index;
      if (digitRun(index) != 2) return false;
    }
    return index == text.size();
  }
  if (first == 4 && index < text.size() && text[index] == L'-') {
    ++index;
    const size_t month = digitRun(index);
    if (month < 1 || month > 2 || index >= text.size() || text[index] != L'-') return false;
    ++index;
    const size_t day = digitRun(index);
    return day >= 1 && day <= 2 && index == text.size();
  }
  return false;
}

class Parser {
 public:
  explicit Parser(std::wstring_view text, wchar_t decimal = UserDecimalSeparator())
      : text_(text), decimal_(decimal) {}

  bool Parse(double& value) {
    SkipSpaces();
    Parsed parsed;
    if (!ParseExpression(parsed)) return false;
    value = parsed.value;
    SkipSpaces();
    return pos_ == text_.size() && sawValue_ && sawCalculationSyntax_ && std::isfinite(value);
  }

 private:
  struct Parsed {
    double value = 0.0;
    bool percent = false;
  };

  // Grammar, loosest binding first:
  //   expression := term (('+' | '-') term)*
  //   term       := unary (('*' | 'x' | '/' | ':') unary)*
  //   unary      := ('+' | '-')* power
  //   power      := postfix [('^' | '**') unary]        (right associative)
  //   postfix    := primary '%'*
  //   primary    := number | hex | constant | function '(' expression ')'
  //               | '(' expression ')'
  // A sign binds looser than a power, so -2^2 is -4 while 2^-2 is 0.25 and
  // 2*-3 is -6. Function names need parentheses: "sin 30" or a bare "sqrt"
  // is not a calculation. Hex needs at least one digit after "0x". Numbers
  // follow ReadDecimal's separator rules and may carry an exponent ("1e-12").
  static constexpr double kPi = 3.14159265358979323846;
  // Bounds parentheses and power chains so pasted text cannot exhaust the
  // search worker's stack.
  static constexpr int kMaxDepth = 64;
  static constexpr size_t kMaxHexDigits = 16;
  // Larger integers no longer convert to a double exactly.
  static constexpr std::uint64_t kMaxExactInteger = std::uint64_t{1} << 53;

  class Nesting {
   public:
    explicit Nesting(int& depth) : depth_(depth) { ++depth_; }
    ~Nesting() { --depth_; }
    Nesting(const Nesting&) = delete;
    Nesting& operator=(const Nesting&) = delete;

   private:
    int& depth_;
  };

  bool ParseExpression(Parsed& value) {
    if (!ParseTerm(value)) return false;
    while (true) {
      SkipSpaces();
      if (Match(L'+')) {
        sawCalculationSyntax_ = true;
        Parsed rhs;
        if (!ParseTerm(rhs)) return false;
        const double base = value.value;
        value.value = Sum(base, rhs.percent ? base * rhs.value : rhs.value);
        value.percent = false;
        if (!std::isfinite(value.value)) return false;
      } else if (Match(L'-')) {
        sawCalculationSyntax_ = true;
        Parsed rhs;
        if (!ParseTerm(rhs)) return false;
        const double base = value.value;
        value.value = Sum(base, -(rhs.percent ? base * rhs.value : rhs.value));
        value.percent = false;
        if (!std::isfinite(value.value)) return false;
      } else {
        return true;
      }
    }
  }

  // Operands that cancel leave rounding noise ("0.1+0.2-0.3" is 5.6e-17).
  // A sum within a few ulps of its larger operand is zero.
  static double Sum(double lhs, double rhs) {
    const double sum = lhs + rhs;
    if (!std::isfinite(sum)) return sum;
    const double scale = (std::max)(std::fabs(lhs), std::fabs(rhs));
    return std::fabs(sum) <= scale * 4.0 * std::numeric_limits<double>::epsilon() ? 0.0 : sum;
  }

  bool ParseTerm(Parsed& value) {
    if (!ParseUnary(value)) return false;
    while (true) {
      SkipSpaces();
      if ((!Peek(L"**") && Match(L'*')) || Match(L'x') || Match(L'X')) {
        sawCalculationSyntax_ = true;
        Parsed rhs;
        if (!ParseUnary(rhs)) return false;
        value.value *= rhs.value;
        value.percent = false;
        if (!std::isfinite(value.value)) return false;
      } else if (Match(L'/') || Match(L':')) {
        sawCalculationSyntax_ = true;
        Parsed rhs;
        if (!ParseUnary(rhs) || rhs.value == 0.0) return false;
        value.value /= rhs.value;
        value.percent = false;
        if (!std::isfinite(value.value)) return false;
      } else {
        return true;
      }
    }
  }

  // A sign alone is not calculation syntax: "-3" and "--3" are just numbers,
  // while "1--3" is 4.
  bool ParseUnary(Parsed& value) {
    const Nesting nesting(depth_);
    if (depth_ > kMaxDepth) return false;
    bool negate = false;
    while (true) {
      SkipSpaces();
      if (Match(L'+')) continue;
      if (!Match(L'-')) break;
      negate = !negate;
    }
    if (!ParsePower(value)) return false;
    if (negate) value.value = -value.value;
    return true;
  }

  bool ParsePower(Parsed& value) {
    if (!ParsePostfix(value)) return false;
    SkipSpaces();
    if (Match(L"**") || Match(L'^')) {
      sawCalculationSyntax_ = true;
      Parsed rhs;
      if (!ParseUnary(rhs)) return false;
      value.value = std::pow(value.value, rhs.value);
      value.percent = false;
      return std::isfinite(value.value);
    }
    return true;
  }

  bool ParsePostfix(Parsed& value) {
    if (!ParsePrimary(value)) return false;
    while (true) {
      SkipSpaces();
      if (!Match(L'%')) return true;
      sawCalculationSyntax_ = true;
      value.value /= 100.0;
      value.percent = true;
    }
  }

  bool ParsePrimary(Parsed& value) {
    SkipSpaces();
    if (Match(L'(')) {
      sawCalculationSyntax_ = true;
      if (!ParseExpression(value)) return false;
      SkipSpaces();
      return Match(L')');
    }
    // Letters always name a function or constant. A number never starts with
    // one, so an unknown word fails here instead of being skipped over.
    if (pos_ < text_.size() && std::iswalpha(text_[pos_])) {
      return ParseFunctionOrConstant(value);
    }
    if (Peek(L"0x") || Peek(L"0X")) return ParseHex(value);
    return ParseNumber(value);
  }

  bool ParseFunctionOrConstant(Parsed& value) {
    const size_t start = pos_;
    while (pos_ < text_.size() && std::iswalpha(text_[pos_])) ++pos_;
    const size_t length = pos_ - start;
    if (length == 0 || length > 5) return false;

    wchar_t nameBuf[8];
    for (size_t i = 0; i < length; ++i) {
      nameBuf[i] = static_cast<wchar_t>(std::towlower(text_[start + i]));
    }
    size_t nameLen = length;
    if (std::wstring_view(nameBuf, nameLen) == L"log" && Match(L'2')) {
      nameBuf[nameLen++] = L'2';
    }
    const std::wstring_view name(nameBuf, nameLen);

    if (name == L"pi") {
      value = Parsed{kPi, false};
      sawValue_ = true;
      return true;
    }
    if (name == L"e") {
      value = Parsed{std::exp(1.0), false};
      sawValue_ = true;
      return true;
    }
    static constexpr std::array<std::wstring_view, 12> kFunctions = {
        L"sin", L"cos", L"tan", L"sqrt", L"abs", L"round",
        L"floor", L"ceil", L"ln", L"log", L"log2", L"exp"};
    if (std::none_of(kFunctions.begin(), kFunctions.end(),
                     [&](std::wstring_view known) { return name == known; })) {
      return false;
    }

    SkipSpaces();
    if (!Match(L'(')) return false;
    sawCalculationSyntax_ = true;
    Parsed argument;
    if (!ParseExpression(argument)) return false;
    SkipSpaces();
    if (!Match(L')')) return false;

    const double x = argument.value;
    value.percent = false;
    if (name == L"sin" || name == L"cos" || name == L"tan") {
      return Trigonometry(name, x, value.value);
    }
    // log is base 10; ln is natural.
    if ((name == L"sqrt" && x < 0.0) ||
        ((name == L"ln" || name == L"log" || name == L"log2") && x <= 0.0)) {
      return false;
    }
    if (name == L"sqrt") value.value = std::sqrt(x);
    else if (name == L"abs") value.value = std::fabs(x);
    else if (name == L"round") value.value = std::round(x);
    else if (name == L"floor") value.value = std::floor(x);
    else if (name == L"ceil") value.value = std::ceil(x);
    else if (name == L"ln") value.value = std::log(x);
    else if (name == L"log") value.value = std::log10(x);
    else if (name == L"log2") value.value = std::log2(x);
    else value.value = std::exp(x);
    return std::isfinite(value.value);
  }

  // Arguments are degrees. Multiples of 90 are exact, so sin(180) is 0
  // rather than 1.2e-16, and tan(90) has no value instead of 1.6e16.
  static bool Trigonometry(std::wstring_view name, double degrees, double& result) {
    degrees = std::remainder(degrees, 360.0);
    if (std::fmod(degrees, 90.0) == 0.0) {
      static constexpr double kSin[] = {0.0, 1.0, 0.0, -1.0};
      static constexpr double kCos[] = {1.0, 0.0, -1.0, 0.0};
      const int quadrant =
          (static_cast<int>(std::lround(degrees / 90.0)) % 4 + 4) & 3;
      if (name == L"tan" && kCos[quadrant] == 0.0) return false;
      result = name == L"sin" ? kSin[quadrant]
             : name == L"cos" ? kCos[quadrant]
                              : (kSin[quadrant] == 0.0
                                     ? 0.0
                                     : kSin[quadrant] / kCos[quadrant]);
      return true;
    }
    const double radians = degrees * kPi / 180.0;
    result = name == L"sin" ? std::sin(radians)
           : name == L"cos" ? std::cos(radians)
                            : std::tan(radians);
    return std::isfinite(result);
  }

  // "0xff" is 255. A bare "0x" is rejected rather than read as 0 times
  // something, and so is a digit run too long to hold exactly.
  bool ParseHex(Parsed& value) {
    pos_ += 2;
    // 16 hex digits always fit; the double conversion happens once at the end.
    std::uint64_t parsed = 0;
    size_t digits = 0;
    while (pos_ < text_.size()) {
      const wchar_t ch = text_[pos_];
      int digit = -1;
      if (ch >= L'0' && ch <= L'9') digit = ch - L'0';
      else if (ch >= L'a' && ch <= L'f') digit = ch - L'a' + 10;
      else if (ch >= L'A' && ch <= L'F') digit = ch - L'A' + 10;
      if (digit < 0) break;
      parsed = parsed * 16 + static_cast<std::uint64_t>(digit);
      ++digits;
      ++pos_;
    }
    if (digits == 0 || digits > kMaxHexDigits || parsed > kMaxExactInteger) return false;
    sawValue_ = true;
    sawCalculationSyntax_ = true;
    value = Parsed{static_cast<double>(parsed), false};
    return true;
  }

  bool ParseNumber(Parsed& value) {
    if (!ParseDecimalDouble(text_, pos_, decimal_, false, value.value)) return false;
    sawValue_ = true;
    value.percent = false;
    return true;
  }

  void SkipSpaces() {
    while (pos_ < text_.size() && std::iswspace(text_[pos_])) ++pos_;
  }

  bool Match(wchar_t expected) {
    if (pos_ >= text_.size() || text_[pos_] != expected) return false;
    ++pos_;
    return true;
  }

  bool Match(const wchar_t* expected) {
    if (!Peek(expected)) return false;
    pos_ += std::wcslen(expected);
    return true;
  }

  bool Peek(const wchar_t* expected) const {
    const size_t len = std::wcslen(expected);
    return pos_ + len <= text_.size() && text_.compare(pos_, len, expected) == 0;
  }

  std::wstring_view text_;
  wchar_t decimal_ = L'.';
  size_t pos_ = 0;
  int depth_ = 0;
  bool sawValue_ = false;
  bool sawCalculationSyntax_ = false;
};

inline bool MayBeCalculation(std::wstring_view raw) {
  std::size_t start = 0;
  while (start < raw.size() && std::iswspace(raw[start]) != 0) ++start;
  if (start >= raw.size()) return false;
  if (raw[start] == L'=') {
    ++start;
    while (start < raw.size() && std::iswspace(raw[start]) != 0) ++start;
    if (start >= raw.size()) return false;
  }
  const wchar_t first = raw[start];
  const wchar_t fl = (first >= L'A' && first <= L'Z')
                         ? static_cast<wchar_t>(first - L'A' + L'a')
                         : first;
  const bool validStart =
      (fl >= L'0' && fl <= L'9') || fl == L'.' || fl == L',' || fl == L'+' ||
      fl == L'-' || fl == L'(' || fl == L'a' || fl == L'c' || fl == L'e' ||
      fl == L'f' || fl == L'l' || fl == L'p' || fl == L'r' || fl == L's' ||
      fl == L't';
  if (!validStart) return false;
  bool hasSyntax = false;
  bool hasValue = false;
  for (std::size_t i = start; i < raw.size(); ++i) {
    const wchar_t ch = raw[i];
    if (ch >= L'0' && ch <= L'9') {
      hasValue = true;
    } else if (ch == L'+' || ch == L'-' || ch == L'*' || ch == L'/' ||
               ch == L':' || ch == L'^' || ch == L'%' || ch == L'(' ||
               ch == L'x' || ch == L'X') {
      hasSyntax = true;
    } else if (ch == L'p' || ch == L'P' || ch == L'e' || ch == L'E') {
      hasValue = true;
    }
    if (hasSyntax && hasValue) return true;
  }
  return false;
}

// `decimalSeparator` is the locale's decimal point ('.' or ','); tests pass
// it explicitly.
inline std::optional<Result> TryEvaluate(
    std::wstring_view input, wchar_t decimalSeparator = UserDecimalSeparator()) {
  if (!MayBeCalculation(input)) return std::nullopt;
  input = TrimView(input);
  if (input.empty()) return std::nullopt;
  if (input.front() == L'=') input = TrimView(input.substr(1));
  if (input.empty() || LooksLikeTimeOrDate(input)) return std::nullopt;

  double value = 0.0;
  Parser parser(input, decimalSeparator);
  if (!parser.Parse(value)) return std::nullopt;

  std::wstring display = FormatNumber(value);
  if (display.empty()) return std::nullopt;
  return Result{std::wstring(input), std::move(display), value};
}

}  // namespace feathercast::calculator
