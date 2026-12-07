#pragma once

#include "core.hpp"

#include <algorithm>
#include <cwctype>
#include <filesystem>
#include <iterator>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace feathercast::run_command {

enum class Kind {
  None,
  OpenTarget,
  ShellCommand,
};

struct Command {
  Kind kind = Kind::None;
  std::wstring input;
  std::wstring target;
  std::wstring label;
  std::wstring detail;
};

inline std::wstring_view TrimView(std::wstring_view value) {
  while (!value.empty() && std::iswspace(value.front()) != 0) value.remove_prefix(1);
  while (!value.empty() && std::iswspace(value.back()) != 0) value.remove_suffix(1);
  return value;
}

// Strips one pair of quotes around the whole value ("C:\My App\x.exe"). A
// command that quotes several arguments ("C:\app.exe" "my file.txt") starts
// and ends with a quote too, so the pair only counts when the quote does not
// appear anywhere in between.
inline std::wstring StripMatchingQuotes(std::wstring_view value) {
  value = TrimView(value);
  if (value.size() >= 2 && (value.front() == L'"' || value.front() == L'\'') &&
      value.back() == value.front() && value.find(value.front(), 1) == value.size() - 1) {
    value = TrimView(value.substr(1, value.size() - 2));
  }
  return std::wstring(value);
}

inline bool ContainsWhitespace(std::wstring_view value) {
  return std::any_of(value.begin(), value.end(), [](wchar_t ch) { return std::iswspace(ch) != 0; });
}

inline bool IsUncOrNetworkPath(std::wstring_view value) {
  return value.starts_with(L"\\\\") || value.starts_with(L"//");
}

inline bool HasKnownUriScheme(std::wstring_view value) {
  const size_t colon = value.find(L':');
  if (colon == std::wstring_view::npos || colon == 0 || colon > 15) return false;
  wchar_t schemeBuf[16];
  for (size_t i = 0; i < colon; ++i) {
    schemeBuf[i] = static_cast<wchar_t>(std::towlower(value[i]));
  }
  const std::wstring_view scheme(schemeBuf, colon);
  static constexpr std::wstring_view kSchemes[] = {
      L"http",  L"https",  L"file",     L"ftp",     L"mailto",  L"ms-settings",
      L"shell", L"steam",  L"vscode",   L"obsidian", L"onenote", L"zoommtg",
  };
  return std::any_of(std::begin(kSchemes), std::end(kSchemes),
                     [&](std::wstring_view known) { return scheme == known; });
}

inline bool IsStrictIpv4(std::wstring_view host) {
  int octets = 0;
  size_t pos = 0;
  while (pos < host.size()) {
    if (octets >= 4) return false;
    const size_t start = pos;
    unsigned value = 0;
    while (pos < host.size() && host[pos] != L'.') {
      const wchar_t ch = host[pos];
      if (ch < L'0' || ch > L'9') return false;
      value = value * 10 + static_cast<unsigned>(ch - L'0');
      if (value > 255) return false;
      ++pos;
    }
    const size_t len = pos - start;
    if (len == 0 || len > 3) return false;
    if (len > 1 && host[start] == L'0') return false;
    ++octets;
    if (pos < host.size()) {
      ++pos;
      if (pos == host.size()) return false;
    }
  }
  return octets == 4;
}

inline bool LooksLikeHost(std::wstring_view host) {
  if (host.empty()) return false;
  auto equalsLower = [](std::wstring_view text, std::wstring_view lowerLiteral) {
    if (text.size() != lowerLiteral.size()) return false;
    for (size_t i = 0; i < text.size(); ++i) {
      if (static_cast<wchar_t>(std::towlower(text[i])) != lowerLiteral[i]) return false;
    }
    return true;
  };
  if (equalsLower(host, L"localhost")) return true;

  const bool onlyDigitsAndDots = std::all_of(host.begin(), host.end(), [](wchar_t ch) {
    return (ch >= L'0' && ch <= L'9') || ch == L'.';
  });
  if (onlyDigitsAndDots) return IsStrictIpv4(host);

  if (host.front() == L'.' || host.back() == L'.' ||
      host.find(L'.') == std::wstring_view::npos) {
    return false;
  }

  // Validate every dot-separated DNS label: non-empty, alphanumeric or '-',
  // and no leading or trailing '-'.
  std::wstring_view lastLabel;
  size_t pos = 0;
  while (pos <= host.size()) {
    const size_t dot = host.find(L'.', pos);
    const size_t end = dot == std::wstring_view::npos ? host.size() : dot;
    const std::wstring_view label = host.substr(pos, end - pos);
    if (label.empty() || label.front() == L'-' || label.back() == L'-') return false;
    for (const wchar_t ch : label) {
      if (std::iswalnum(ch) == 0 && ch != L'-') return false;
    }
    lastLabel = label;
    if (dot == std::wstring_view::npos) break;
    pos = dot + 1;
  }

  // A TLD cannot be all-numeric.
  if (std::none_of(lastLabel.begin(), lastLabel.end(),
                   [](wchar_t ch) { return std::iswalpha(ch) != 0; })) {
    return false;
  }

  // "notepad.exe" is a program to run, not a domain; none of these is a TLD.
  for (const std::wstring_view extension :
       {L"exe", L"bat", L"cmd", L"msc", L"cpl", L"ps1", L"vbs", L"vbe", L"js", L"jse",
        L"wsf", L"wsh", L"hta", L"msi", L"msp", L"lnk", L"reg", L"scr", L"pif", L"jar"}) {
    if (equalsLower(lastLabel, extension)) return false;
  }
  return true;
}

inline bool LooksLikeBareUrl(std::wstring_view value) {
  if (value.empty() || ContainsWhitespace(value) ||
      value.find(L'\\') != std::wstring_view::npos) {
    return false;
  }
  const size_t slash = value.find(L'/');
  const size_t question = value.find(L'?');
  const size_t hash = value.find(L'#');
  size_t hostEnd = value.size();
  for (const size_t marker : {slash, question, hash}) {
    if (marker != std::wstring_view::npos) hostEnd = (std::min)(hostEnd, marker);
  }
  std::wstring_view host = value.substr(0, hostEnd);
  if (const size_t at = host.rfind(L'@'); at != std::wstring_view::npos) {
    host = host.substr(at + 1);
  }
  if (const size_t colon = host.find(L':'); colon != std::wstring_view::npos) {
    const std::wstring_view port = host.substr(colon + 1);
    if (port.empty() || port.size() > 5 || port.front() == L'0') return false;
    unsigned portValue = 0;
    for (const wchar_t ch : port) {
      if (ch < L'0' || ch > L'9') return false;
      portValue = portValue * 10 + static_cast<unsigned>(ch - L'0');
    }
    if (portValue == 0 || portValue > 65535) return false;
    host = host.substr(0, colon);
  }
  return LooksLikeHost(host);
}

inline bool IsSpuriousDotPath(std::wstring_view value) {
  if (value.size() < 3) return false;
  for (const wchar_t ch : value) {
    if (ch != L'.') return false;
  }
  return true;
}

inline std::optional<Command> Classify(std::wstring_view query) {
  const std::wstring_view trimmed = TrimView(query);
  if (trimmed.empty() || trimmed.front() != L'>') return std::nullopt;

  const std::wstring_view body = TrimView(trimmed.substr(1));
  if (body.empty()) return std::nullopt;

  std::wstring input(body);
  const std::wstring unquoted = StripMatchingQuotes(body);

  std::wstring openTarget;
  if (!unquoted.empty()) {
    if (HasKnownUriScheme(unquoted)) {
      openTarget = unquoted;
    } else if (!IsUncOrNetworkPath(unquoted)) {
      std::error_code ec;
      if (!IsSpuriousDotPath(unquoted) &&
          std::filesystem::exists(std::filesystem::path(unquoted), ec)) {
        openTarget = unquoted;
      } else if (LooksLikeBareUrl(unquoted)) {
        openTarget = L"https://" + unquoted;
      }
    }
  }

  if (!openTarget.empty()) {
    return Command{
      Kind::OpenTarget,
      std::move(input),
      openTarget,
      L"Open " + openTarget,
      openTarget,
    };
  }

  return Command{
    Kind::ShellCommand,
    input,
    input,
    L"Run command",
    input,
  };
}

}  // namespace feathercast::run_command
