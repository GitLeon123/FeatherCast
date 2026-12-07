#pragma once

#include "extension_protocol.hpp"
#include "json.hpp"

#include <algorithm>
#include <cwctype>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace feathercast::snippets {

struct Snippet {
  std::wstring keyword;
  std::wstring name;
  std::wstring text;
};

inline std::wstring Trim(std::wstring value) {
  auto first = std::find_if_not(value.begin(), value.end(), [](wchar_t ch) { return std::iswspace(ch) != 0; });
  auto last = std::find_if_not(value.rbegin(), value.rend(), [](wchar_t ch) { return std::iswspace(ch) != 0; }).base();
  if (first >= last) return L"";
  return std::wstring(first, last);
}

enum class ParseStatus { Valid, InvalidDocument, InvalidEntry };

struct ParseResult {
  std::vector<Snippet> snippets;
  ParseStatus status = ParseStatus::InvalidDocument;
};

inline std::optional<std::wstring> Utf8ToWideStrict(std::string_view utf8) {
  if (utf8.empty()) return std::wstring{};
  if (utf8.size() > static_cast<std::size_t>((std::numeric_limits<int>::max)())) {
    return std::nullopt;
  }
  const int needed = MultiByteToWideChar(
      CP_UTF8, MB_ERR_INVALID_CHARS, utf8.data(),
      static_cast<int>(utf8.size()), nullptr, 0);
  if (needed <= 0) return std::nullopt;
  std::wstring wide(static_cast<std::size_t>(needed), L'\0');
  if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, utf8.data(),
                          static_cast<int>(utf8.size()), wide.data(),
                          needed) != needed) {
    return std::nullopt;
  }
  return wide;
}

// The one snippets.json parser (snippets_io::Load reads files through it).
// The document must be valid UTF-8 and an object with a "snippets" array. A
// single entry without a non-blank keyword, name, and text rejects the whole
// file, so a later save can never silently drop it. Keyword and name are
// trimmed; the text is kept verbatim.
inline ParseResult ParseSnippetsDocument(std::string_view document) {
  ParseResult result;
  if (!document.empty()) {
    if (document.size() >
            static_cast<std::size_t>((std::numeric_limits<int>::max)()) ||
        MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, document.data(),
                            static_cast<int>(document.size()), nullptr, 0) <= 0) {
      return result;
    }
  }
  const auto root = json::Parse(document);
  const auto* items = root && root->type == json::Value::Type::Object
                          ? root->Find("snippets")
                          : nullptr;
  if (!items || items->type != json::Value::Type::Array) return result;

  auto read = [](const json::Value& object, const char* key,
                 std::wstring& output) {
    const auto* value = object.Find(key);
    if (!value || value->type != json::Value::Type::String) return false;
    auto wide = Utf8ToWideStrict(value->str);
    if (!wide) return false;
    output = std::move(*wide);
    return true;
  };
  for (const auto& value : items->array) {
    Snippet snippet;
    if (value.type != json::Value::Type::Object ||
        !read(value, "keyword", snippet.keyword) ||
        !read(value, "name", snippet.name) ||
        !read(value, "text", snippet.text) ||
        Trim(snippet.keyword).empty() || Trim(snippet.name).empty() ||
        Trim(snippet.text).empty()) {
      return {{}, ParseStatus::InvalidEntry};
    }
    snippet.keyword = Trim(std::move(snippet.keyword));
    snippet.name = Trim(std::move(snippet.name));
    result.snippets.push_back(std::move(snippet));
  }
  result.status = ParseStatus::Valid;
  return result;
}

}  // namespace feathercast::snippets
