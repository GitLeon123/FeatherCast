# Generates native/src/emoji.hpp from the Unicode emoji-test.txt data file.
# Includes every fully-qualified emoji except skin-tone variants. The emitted
# header is committed so the native build stays offline (mirrors gen-icons.ps1).
# -ReuseData regenerates the compact table and search code offline without
# downloading Unicode data again.
param(
  [string]$Source = "https://unicode.org/Public/emoji/latest/emoji-test.txt",
  [switch]$ReuseData
)

$ErrorActionPreference = "Stop"
Set-StrictMode -Version 3.0

$outPath = Join-Path $PSScriptRoot "..\native\src\emoji.hpp"
$utf8NoBom = New-Object System.Text.UTF8Encoding($false)

function Fold-Ascii([string]$text) {
  if ([string]::IsNullOrEmpty($text)) { return "" }
  $decomposed = $text.Normalize([System.Text.NormalizationForm]::FormD)
  $sb = New-Object System.Text.StringBuilder($decomposed.Length)
  foreach ($ch in $decomposed.ToCharArray()) {
    if ([System.Globalization.CharUnicodeInfo]::GetUnicodeCategory($ch) -ne
        [System.Globalization.UnicodeCategory]::NonSpacingMark) {
      [void]$sb.Append($ch)
    }
  }
  return $sb.ToString().ToLowerInvariant()
}

function Tokenize-Folded([string]$text) {
  $folded = Fold-Ascii $text
  return @($folded -split '[^a-z0-9]+' | Where-Object { $_.Length -ge 2 } | Select-Object -Unique)
}

function Unescape-CppLiteral([string]$raw) {
  $sb = New-Object System.Text.StringBuilder($raw.Length)
  $i = 0
  while ($i -lt $raw.Length) {
    if ($raw[$i] -eq '\' -and $i + 1 -lt $raw.Length) {
      $next = $raw[$i + 1]
      if ($next -eq 'U' -and $i + 9 -lt $raw.Length) {
        $cp = [Convert]::ToInt32($raw.Substring($i + 2, 8), 16)
        [void]$sb.Append([char]::ConvertFromUtf32($cp))
        $i += 10
        continue
      } elseif ($next -eq 'u' -and $i + 5 -lt $raw.Length) {
        $cp = [Convert]::ToInt32($raw.Substring($i + 2, 4), 16)
        [void]$sb.Append([char]$cp)
        $i += 6
        continue
      } elseif ($next -eq '"' -or $next -eq '\') {
        [void]$sb.Append($next)
        $i += 2
        continue
      }
    }
    [void]$sb.Append($raw[$i])
    $i++
  }
  return $sb.ToString()
}

# Each record has Value (UTF-16 string), Label (UTF-16 string), ExtraKeywords (space-separated ASCII).
$records = New-Object System.Collections.Generic.List[object]

if ($ReuseData) {
  $content = [System.IO.File]::ReadAllText((Resolve-Path -LiteralPath $outPath).Path, $utf8NoBom)
  if ($content -match 'kEmojiBlob\[\]') {
    # Parse existing compact UTF-8 blob + offset entries.
    $blobMatch = [regex]::Match($content, 'kEmojiBlob\[\]\s*=\s*\{(.*?)\r?\n\};', [System.Text.RegularExpressions.RegexOptions]::Singleline)
    $entriesMatch = [regex]::Match($content, 'kEmojiEntries\[\]\s*=\s*\{(.*?)\r?\n\};', [System.Text.RegularExpressions.RegexOptions]::Singleline)
    if (-not $blobMatch.Success -or -not $entriesMatch.Success) {
      throw 'Could not parse existing compact emoji table.'
    }
    $byteMatches = [regex]::Matches($blobMatch.Groups[1].Value, '0x([0-9A-Fa-f]{2})')
    $blobBytes = New-Object byte[] $byteMatches.Count
    for ($b = 0; $b -lt $byteMatches.Count; $b++) {
      $blobBytes[$b] = [Convert]::ToByte($byteMatches[$b].Groups[1].Value, 16)
    }
    $entryMatches = [regex]::Matches($entriesMatch.Groups[1].Value, '\{(\d+)u?,\s*(\d+)u?,\s*(\d+)u?,\s*(\d+)u?\}')
    foreach ($m in $entryMatches) {
      $off = [int]$m.Groups[1].Value
      $vLen = [int]$m.Groups[2].Value
      $lLen = [int]$m.Groups[3].Value
      $kLen = [int]$m.Groups[4].Value
      $val = $utf8NoBom.GetString($blobBytes, $off, $vLen)
      $lbl = $utf8NoBom.GetString($blobBytes, $off + $vLen, $lLen)
      $extra = if ($kLen -gt 0) { $utf8NoBom.GetString($blobBytes, $off + $vLen + $lLen, $kLen) } else { "" }
      $records.Add([pscustomobject]@{ Value = $val; Label = $lbl; ExtraKeywords = $extra })
    }
  } else {
    # Migrate legacy wide-literal kRawEmoji table to compact UTF-8 delta format.
    $rawLines = @($content -split "`r?`n" | Where-Object { $_ -match '^    \{L"' })
    if ($rawLines.Count -eq 0) { throw 'No existing emoji data to reuse.' }
    foreach ($entryLine in $rawLines) {
      if ($entryLine -match '^    \{L"((?:[^"\\]|\\.)*)", L"((?:[^"\\]|\\.)*)", L"((?:[^"\\]|\\.)*)"\},$') {
        $val = Unescape-CppLiteral $Matches[1]
        $lbl = Unescape-CppLiteral $Matches[2]
        $kwRaw = Unescape-CppLiteral $Matches[3]
      } elseif ($entryLine -match '^    \{L"((?:[^"\\]|\\.)*)", L"((?:[^"\\]|\\.)*)", \{([^}]*)\}\},$') {
        $val = Unescape-CppLiteral $Matches[1]
        $lbl = Unescape-CppLiteral $Matches[2]
        $kws = [regex]::Matches($Matches[3], 'L"((?:[^"\\]|\\.)*)"') | ForEach-Object { Unescape-CppLiteral $_.Groups[1].Value }
        $kwRaw = ($kws -join ' ')
      } else {
        throw "Unrecognized emoji entry line: $entryLine"
      }
      # Legacy keywords were ($lbl.ToLower() -split '[^a-z0-9]+') + subgroup tokens.
      # Subtract the legacy label split to recover the subgroup-only extra tokens,
      # dropping any mangled fragments from non-ASCII diacritic splits.
      $legacyLabelTokens = @($lbl.ToLowerInvariant() -split '[^a-z0-9]+' | Where-Object { $_.Length -ge 2 })
      $foldedLabelTokens = Tokenize-Folded $lbl
      $kwTokens = @($kwRaw -split '\s+' | Where-Object { $_.Length -ge 2 })
      $extraTokens = @($kwTokens | Where-Object { ($_ -notin $legacyLabelTokens) -and ($_ -notin $foldedLabelTokens) } | Select-Object -Unique)
      $records.Add([pscustomobject]@{
        Value = $val
        Label = $lbl
        ExtraKeywords = ($extraTokens -join ' ')
      })
    }
  }
} else {
  Write-Host "Downloading $Source ..."
  $text = (Invoke-WebRequest -Uri $Source -UseBasicParsing -TimeoutSec 60).Content
  $lines = $text -split "`r?`n"
  $subgroup = ""
  $seenValues = New-Object System.Collections.Generic.HashSet[string]

  foreach ($line in $lines) {
    if ($line.StartsWith("# subgroup:")) { $subgroup = $line.Substring(11).Trim(); continue }
    if ($line.Length -eq 0 -or $line.StartsWith("#")) { continue }

    $semi = $line.IndexOf(';')
    $hash = $line.IndexOf('#')
    if ($semi -lt 0 -or $hash -lt 0) { continue }

    $codes = $line.Substring(0, $semi).Trim()
    $status = $line.Substring($semi + 1, $hash - $semi - 1).Trim()
    if ($status -ne "fully-qualified") { continue }

    # Comment tail looks like:  <emoji> E<ver> <name>
    $tail = $line.Substring($hash + 1).Trim()
    $parts = $tail -split '\s+', 3
    if ($parts.Count -lt 3) { continue }
    $name = $parts[2].Trim()
    if ($name -match 'skin tone') { continue }

    $valSb = New-Object System.Text.StringBuilder
    foreach ($cp in ($codes -split '\s+')) {
      [void]$valSb.Append([char]::ConvertFromUtf32([Convert]::ToInt32($cp, 16)))
    }
    $value = $valSb.ToString()
    if (-not $seenValues.Add($value)) { continue }

    # Fold NFD diacritics before tokenizing so non-ASCII labels (e.g. Réunion,
    # piñata, Türkiye) never split mid-word; store only subgroup tokens that
    # are not already present in the folded label.
    $labelTokens = Tokenize-Folded $name
    $subTokens = Tokenize-Folded ($subgroup -replace '-', ' ')
    $extraTokens = @($subTokens | Where-Object { $_ -notin $labelTokens } | Select-Object -Unique)
    $records.Add([pscustomobject]@{
      Value = $value
      Label = $name
      ExtraKeywords = ($extraTokens -join ' ')
    })
  }
}

if ($records.Count -eq 0) {
  throw "Parsed 0 emoji entries; refusing to overwrite $outPath."
}
Write-Host ("Parsed {0} emoji entries." -f $records.Count)

# Pack into a single UTF-8 byte blob + 8-byte offset/length entries (0 relocations).
$blob = New-Object System.Collections.Generic.List[byte]
$entryLines = New-Object System.Collections.Generic.List[string]
foreach ($rec in $records) {
  [byte[]]$valBytes = $utf8NoBom.GetBytes($rec.Value)
  [byte[]]$lblBytes = $utf8NoBom.GetBytes($rec.Label)
  if ([string]::IsNullOrEmpty($rec.ExtraKeywords)) {
    [byte[]]$kwBytes = New-Object byte[] 0
  } else {
    [byte[]]$kwBytes = $utf8NoBom.GetBytes($rec.ExtraKeywords)
  }
  if ($valBytes.Length -gt 255 -or $lblBytes.Length -gt 255 -or $kwBytes.Length -gt 255) {
    throw "Emoji entry exceeds 255-byte field limit: $($rec.Label)"
  }
  $offset = $blob.Count
  foreach ($b in $valBytes) { [void]$blob.Add($b) }
  foreach ($b in $lblBytes) { [void]$blob.Add($b) }
  foreach ($b in $kwBytes) { [void]$blob.Add($b) }
  $entryLines.Add("    {$($offset)u, $($valBytes.Length)u, $($lblBytes.Length)u, $($kwBytes.Length)u},")
}

$blobLines = New-Object System.Collections.Generic.List[string]
$bytesPerLine = 24
for ($i = 0; $i -lt $blob.Count; $i += $bytesPerLine) {
  $end = [Math]::Min($i + $bytesPerLine, $blob.Count)
  $hex = New-Object string[] ($end - $i)
  for ($j = $i; $j -lt $end; $j++) {
    $hex[$j - $i] = ("0x{0:X2}" -f $blob[$j])
  }
  $blobLines.Add("    " + ($hex -join ", ") + ",")
}

Write-Host ("Packed UTF-8 blob: {0} bytes + {1} entries ({2} bytes)." -f $blob.Count, $records.Count, ($records.Count * 8))

$header = @"
#pragma once

// Generated by scripts/gen-emoji.ps1 from the Unicode emoji-test.txt data file.
// Do not edit by hand; re-run the script to regenerate.

#include "symbols.hpp"

#include <algorithm>
#include <cstdint>
#include <cwctype>
#include <iterator>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

namespace feathercast::emoji {

namespace detail {

struct RawEmojiEntry {
  std::uint32_t offset;
  std::uint8_t valueLen;
  std::uint8_t labelLen;
  std::uint8_t extraKeywordsLen;
};

inline constexpr unsigned char kEmojiBlob[] = {
$($blobLines -join "`n")
};

inline constexpr RawEmojiEntry kEmojiEntries[] = {
$($entryLines -join "`n")
};

inline std::wstring DecodeUtf8(std::uint32_t offset, std::uint8_t len) {
  std::wstring out;
  if (len == 0) return out;
  out.reserve(len);
  const unsigned char* data = kEmojiBlob + offset;
  std::size_t i = 0;
  while (i < len) {
    const std::uint32_t b0 = data[i++];
    if (b0 < 0x80) {
      out.push_back(static_cast<wchar_t>(b0));
    } else if ((b0 & 0xE0) == 0xC0 && i < len) {
      const std::uint32_t cp = ((b0 & 0x1F) << 6) | (data[i++] & 0x3F);
      out.push_back(static_cast<wchar_t>(cp));
    } else if ((b0 & 0xF0) == 0xE0 && i + 1 < len) {
      const std::uint32_t b1 = data[i++];
      const std::uint32_t b2 = data[i++];
      const std::uint32_t cp =
          ((b0 & 0x0F) << 12) | ((b1 & 0x3F) << 6) | (b2 & 0x3F);
      out.push_back(static_cast<wchar_t>(cp));
    } else if ((b0 & 0xF8) == 0xF0 && i + 2 < len) {
      const std::uint32_t b1 = data[i++];
      const std::uint32_t b2 = data[i++];
      const std::uint32_t b3 = data[i++];
      const std::uint32_t cp = ((b0 & 0x07) << 18) | ((b1 & 0x3F) << 12) |
                               ((b2 & 0x3F) << 6) | (b3 & 0x3F);
      const std::uint32_t adj = cp - 0x10000;
      out.push_back(static_cast<wchar_t>(0xD800 | (adj >> 10)));
      out.push_back(static_cast<wchar_t>(0xDC00 | (adj & 0x3FF)));
    }
  }
  return out;
}

inline std::vector<std::wstring> DecodeExtraKeywords(const RawEmojiEntry& entry) {
  if (entry.extraKeywordsLen == 0) return {};
  const std::uint32_t startOffset =
      entry.offset + entry.valueLen + entry.labelLen;
  const std::wstring text = DecodeUtf8(startOffset, entry.extraKeywordsLen);
  return feathercast::symbols::detail::SplitKeywords(text);
}

}  // namespace detail

inline std::shared_ptr<const std::vector<feathercast::core::PreparedSearchItem>> g_EmojiSearchItems;
inline std::mutex g_EmojiMutex;

inline const std::vector<feathercast::symbols::Symbol>& AllEmoji() {
  static const std::vector<feathercast::symbols::Symbol> kEmoji = [] {
    std::vector<feathercast::symbols::Symbol> list;
    list.reserve(std::size(detail::kEmojiEntries));
    for (const auto& raw : detail::kEmojiEntries) {
      list.push_back({
          detail::DecodeUtf8(raw.offset, raw.valueLen),
          detail::DecodeUtf8(raw.offset + raw.valueLen, raw.labelLen),
          detail::DecodeExtraKeywords(raw),
      });
    }
    return list;
  }();
  return kEmoji;
}

inline void FreeEmojiMemory() {
  std::shared_ptr<const std::vector<feathercast::core::PreparedSearchItem>> stale;
  {
    std::lock_guard<std::mutex> lock(g_EmojiMutex);
    stale = std::move(g_EmojiSearchItems);
  }
}

inline std::vector<feathercast::symbols::Symbol> SearchEmoji(std::wstring_view query, size_t limit = 300) {
  if (limit == 0) return {};
  while (!query.empty() && std::iswspace(query.front()) != 0) query.remove_prefix(1);
  while (!query.empty() && std::iswspace(query.back()) != 0) query.remove_suffix(1);

  constexpr size_t kTotalEmoji = std::size(detail::kEmojiEntries);
  std::vector<feathercast::symbols::Symbol> out;
  if (query.empty()) {
    const size_t count = (std::min)(limit, kTotalEmoji);
    out.reserve(count);
    for (size_t i = 0; i < count; ++i) {
      const auto& raw = detail::kEmojiEntries[i];
      out.push_back({
          detail::DecodeUtf8(raw.offset, raw.valueLen),
          detail::DecodeUtf8(raw.offset + raw.valueLen, raw.labelLen),
          {},
      });
    }
    return out;
  }

  std::shared_ptr<const std::vector<feathercast::core::PreparedSearchItem>> prepared;
  {
    std::lock_guard<std::mutex> lock(g_EmojiMutex);
    prepared = g_EmojiSearchItems;
  }
  if (!prepared) {
    auto built = std::make_shared<std::vector<feathercast::core::PreparedSearchItem>>();
    built->reserve(kTotalEmoji);
    for (size_t i = 0; i < kTotalEmoji; ++i) {
      const auto& raw = detail::kEmojiEntries[i];
      feathercast::core::SearchItem item;
      item.id = std::to_wstring(i);
      item.kind = L"emoji";
      item.source = L"emoji";
      item.name = detail::DecodeUtf8(raw.offset + raw.valueLen, raw.labelLen);
      item.keywords = detail::DecodeExtraKeywords(raw);
      built->push_back(feathercast::core::PrepareSearchItem(std::move(item)));
    }
    std::lock_guard<std::mutex> lock(g_EmojiMutex);
    if (!g_EmojiSearchItems) g_EmojiSearchItems = built;
    prepared = g_EmojiSearchItems;
  }

  feathercast::core::SearchOptions options;
  options.limit = limit;
  const auto order = feathercast::core::SearchPrepared(
      std::wstring(query), *prepared, {}, options);
  out.reserve(order.size());
  for (const auto index : order) {
    const auto& raw = detail::kEmojiEntries[index];
    out.push_back({
        detail::DecodeUtf8(raw.offset, raw.valueLen),
        detail::DecodeUtf8(raw.offset + raw.valueLen, raw.labelLen),
        {},
    });
    if (out.size() >= limit) break;
  }
  return out;
}

}  // namespace feathercast::emoji
"@

[System.IO.File]::WriteAllText((Resolve-Path -LiteralPath (Split-Path $outPath)).Path + "\emoji.hpp", $header, $utf8NoBom)
Write-Host "Wrote $outPath"
