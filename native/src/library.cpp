#include "library.hpp"

#include "automation.hpp"
#include "core.hpp"
#include "shortcut.hpp"

#include <algorithm>
#include <cwctype>
#include <numeric>
#include <unordered_set>

namespace feathercast::library {
namespace {

std::wstring Trim(std::wstring value) {
  const auto first = std::find_if_not(value.begin(), value.end(),
                                      [](wchar_t ch) {
                                        return std::iswspace(ch) != 0;
                                      });
  const auto last = std::find_if_not(value.rbegin(), value.rend(),
                                     [](wchar_t ch) {
                                       return std::iswspace(ch) != 0;
                                     })
                        .base();
  if (first >= last) return L"";
  return std::wstring(first, last);
}

template <typename T, typename Key>
bool HasDuplicateKeyword(const T& values, const std::wstring& keyword,
                         std::optional<std::size_t> editingIndex, Key key) {
  const std::wstring normalized = NormalizeKeyword(keyword);
  for (std::size_t index = 0; index < values.size(); ++index) {
    if (editingIndex && *editingIndex == index) continue;
    if (NormalizeKeyword(key(values[index])) == normalized) return true;
  }
  return false;
}

bool CanonicalAliasCollision(
    const std::wstring& alias, const std::vector<AppAlias>& appAliases,
    const std::vector<snippets::Snippet>& snippets,
    const std::vector<settings::Quicklink>& quicklinks) {
  const std::wstring normalized = core::NormalizeAlias(alias);
  return std::any_of(appAliases.begin(), appAliases.end(),
                     [&](const AppAlias& item) {
                       return core::NormalizeAlias(item.alias) == normalized;
                     }) ||
         std::any_of(snippets.begin(), snippets.end(),
                     [&](const snippets::Snippet& item) {
                       return core::NormalizeAlias(item.keyword) == normalized;
                     }) ||
         std::any_of(quicklinks.begin(), quicklinks.end(),
                     [&](const settings::Quicklink& item) {
                       return core::NormalizeAlias(item.keyword) == normalized;
                     });
}

template <typename T, typename Name, typename Keyword>
std::vector<std::size_t> SortedIndices(const T& values, Name name,
                                       Keyword keyword) {
  std::vector<std::pair<std::wstring, std::wstring>> keys;
  keys.reserve(values.size());
  for (const auto& item : values) {
    keys.emplace_back(NormalizeKeyword(name(item)),
                      NormalizeKeyword(keyword(item)));
  }
  std::vector<std::size_t> indices(values.size());
  std::iota(indices.begin(), indices.end(), 0);
  std::stable_sort(indices.begin(), indices.end(), [&](std::size_t left,
                                                        std::size_t right) {
    if (keys[left].first != keys[right].first) return keys[left].first < keys[right].first;
    return keys[left].second < keys[right].second;
  });
  return indices;
}

}  // namespace

std::wstring NormalizeKeyword(std::wstring value) {
  value = Trim(std::move(value));
  std::transform(value.begin(), value.end(), value.begin(), [](wchar_t ch) {
    return static_cast<wchar_t>(std::towlower(ch));
  });
  return value;
}

std::optional<std::wstring> ValidateAliasText(const std::wstring& alias) {
  const auto validation = core::ValidateAlias(alias);
  if (validation.valid) {
    if (validation.value.size() > 64) {
      return L"Alias must not exceed 64 characters.";
    }
    return std::nullopt;
  }
  switch (validation.error) {
    case core::AliasValidationError::Multiline:
      return L"Alias must be a single line.";
    case core::AliasValidationError::ReservedPrefix:
      return L"Alias must not begin with @, >, or :.";
    case core::AliasValidationError::Empty:
    case core::AliasValidationError::None:
      return L"Alias is required.";
  }
  return L"Alias is invalid.";
}

std::optional<std::wstring> ValidateSnippet(
    const snippets::Snippet& candidate,
    const std::vector<snippets::Snippet>& existing,
    std::optional<std::size_t> editingIndex) {
  if (Trim(candidate.keyword).empty()) return L"Keyword is required.";
  if (Trim(candidate.name).empty()) return L"Name is required.";
  if (Trim(candidate.text).empty()) return L"Snippet text is required.";
  if (HasDuplicateKeyword(existing, candidate.keyword, editingIndex,
                          [](const auto& item) { return item.keyword; })) {
    return L"Another snippet already uses this keyword.";
  }
  return std::nullopt;
}

std::optional<std::wstring> ValidateQuicklink(
    const settings::Quicklink& candidate,
    const std::vector<settings::Quicklink>& existing,
    std::optional<std::size_t> editingIndex) {
  if (Trim(candidate.keyword).empty()) return L"Keyword is required.";
  if (Trim(candidate.target).empty()) return L"Target is required.";
  if (HasDuplicateKeyword(existing, candidate.keyword, editingIndex,
                          [](const auto& item) { return item.keyword; })) {
    return L"Another quicklink already uses this keyword.";
  }
  return std::nullopt;
}

std::optional<std::wstring> ValidateAppAlias(
    const AppAlias& candidate, const std::vector<AppAlias>& existing,
    std::optional<std::size_t> editingIndex,
    const std::map<std::wstring, std::wstring>& commandAliases) {
  if (Trim(candidate.appId).empty()) return L"App is required.";
  if (const auto error = ValidateAliasText(candidate.alias)) return error;
  const std::wstring normalized = core::NormalizeAlias(candidate.alias);
  for (std::size_t index = 0; index < existing.size(); ++index) {
    if (editingIndex && *editingIndex == index) continue;
    if (existing[index].appId == candidate.appId) {
      return L"This app already has an alias.";
    }
    if (core::NormalizeAlias(existing[index].alias) == normalized) {
      return L"Another app already uses this alias.";
    }
  }
  for (const auto& [stableId, alias] : commandAliases) {
    if (core::NormalizeAlias(alias) == normalized) {
      return L"A command already uses this alias.";
    }
  }
  return std::nullopt;
}

std::optional<std::wstring> ValidateCommandAlias(
    const CommandAlias& candidate,
    const std::vector<CommandAlias>& existing,
    const std::vector<AppAlias>& appAliases,
    const std::vector<snippets::Snippet>& snippets,
    const std::vector<settings::Quicklink>& quicklinks,
    std::optional<std::size_t> editingIndex) {
  if (Trim(candidate.stableId).empty()) return L"Command is required.";
  if (const auto error = ValidateAliasText(candidate.alias)) return error;
  const std::wstring normalized = core::NormalizeAlias(candidate.alias);
  for (std::size_t index = 0; index < existing.size(); ++index) {
    if (editingIndex && *editingIndex == index) continue;
    if (NormalizeKeyword(existing[index].stableId) ==
        NormalizeKeyword(candidate.stableId)) {
      return L"This command already has an alias.";
    }
    if (core::NormalizeAlias(existing[index].alias) == normalized) {
      return L"Another command already uses this alias.";
    }
  }
  if (CanonicalAliasCollision(candidate.alias, appAliases, snippets,
                              quicklinks)) {
    return L"An app, snippet, or quicklink already uses this alias.";
  }
  return std::nullopt;
}

std::vector<CommandAlias> BuildCommandAliases(
    const std::map<std::wstring, std::wstring>& aliases,
    const std::vector<CommandChoice>& commands) {
  std::vector<CommandAlias> result;
  result.reserve(aliases.size());
  for (const auto& [stableId, alias] : aliases) {
    const auto command = std::find_if(
        commands.begin(), commands.end(), [&](const CommandChoice& choice) {
          return choice.stableId == stableId;
        });
    result.push_back(
        {stableId, command == commands.end() ? L"" : command->name, alias});
  }
  return result;
}

std::optional<std::map<std::wstring, std::wstring>> ToCommandAliasMap(
    const std::vector<CommandAlias>& aliases,
    const std::vector<AppAlias>& appAliases,
    const std::vector<snippets::Snippet>& snippets,
    const std::vector<settings::Quicklink>& quicklinks,
    std::wstring* error) {
  std::unordered_set<std::wstring> externalAliases;
  externalAliases.reserve(appAliases.size() + snippets.size() + quicklinks.size());
  for (const auto& item : appAliases) externalAliases.insert(core::NormalizeAlias(item.alias));
  for (const auto& item : snippets) externalAliases.insert(core::NormalizeAlias(item.keyword));
  for (const auto& item : quicklinks) externalAliases.insert(core::NormalizeAlias(item.keyword));

  std::unordered_set<std::wstring> seenStableIds;
  std::unordered_set<std::wstring> seenAliases;
  seenStableIds.reserve(aliases.size());
  seenAliases.reserve(aliases.size());

  std::map<std::wstring, std::wstring> result;
  for (const auto& entry : aliases) {
    const std::wstring trimmedId = Trim(entry.stableId);
    if (trimmedId.empty()) {
      if (error) *error = L"Command is required.";
      return std::nullopt;
    }
    if (const auto aliasErr = ValidateAliasText(entry.alias)) {
      if (error) *error = *aliasErr;
      return std::nullopt;
    }
    const std::wstring normId = NormalizeKeyword(trimmedId);
    if (!seenStableIds.insert(normId).second) {
      if (error) *error = L"This command already has an alias.";
      return std::nullopt;
    }
    const auto validated = core::ValidateAlias(entry.alias);
    const std::wstring normAlias = core::NormalizeAlias(validated.value);
    if (!seenAliases.insert(normAlias).second) {
      if (error) *error = L"Another command already uses this alias.";
      return std::nullopt;
    }
    if (externalAliases.contains(normAlias)) {
      if (error) *error = L"An app, snippet, or quicklink already uses this alias.";
      return std::nullopt;
    }
    result[trimmedId] = validated.value;
  }
  if (error) error->clear();
  return result;
}

std::optional<std::wstring> ValidateWebSearch(
    const WebSearch& candidate, const std::vector<WebSearch>& existing,
    std::optional<std::size_t> editingIndex) {
  const std::wstring keyword = NormalizeKeyword(candidate.keyword);
  if (keyword.empty()) return L"Keyword is required.";
  if (keyword.size() > 24) return L"Keyword must not exceed 24 characters.";
  if (std::any_of(keyword.begin(), keyword.end(), [](wchar_t ch) {
        return std::iswspace(ch) != 0;
      })) {
    return L"Keyword must not contain whitespace.";
  }
  const std::wstring url = Trim(candidate.urlTemplate);
  if (!url.starts_with(L"https://") && !url.starts_with(L"http://")) {
    return L"URL template must start with http:// or https://.";
  }
  if (url.size() > 2048) return L"URL template is too long.";
  const auto placeholder = url.find(L"%s");
  if (placeholder == std::wstring::npos ||
      url.find(L"%s", placeholder + 2) != std::wstring::npos) {
    return L"URL template must contain exactly one %s placeholder.";
  }
  if (HasDuplicateKeyword(existing, keyword, editingIndex,
                          [](const auto& item) { return item.keyword; })) {
    return L"Another web search already uses this keyword.";
  }
  return std::nullopt;
}

bool KeywordUsedByAutomation(
    const std::wstring& keyword,
    const std::vector<settings::Quicklink>& scripts,
    const std::vector<settings::Quicklink>& workspaces) {
  const std::wstring normalized = core::Normalize(keyword);
  if (normalized.empty()) return false;
  for (const auto* items : {&scripts, &workspaces}) {
    if (std::any_of(items->begin(), items->end(), [&](const auto& item) {
          return core::Normalize(item.keyword) == normalized;
        })) {
      return true;
    }
  }
  return false;
}

std::optional<std::wstring> ValidateAutomationItem(
    const settings::Quicklink& candidate, bool isScript,
    const std::vector<settings::Quicklink>& existing,
    const std::vector<settings::Quicklink>& otherAutomation,
    const std::vector<settings::Quicklink>& quicklinks,
    const std::vector<AppAlias>& appAliases,
    const std::vector<CommandAlias>& commandAliases,
    const std::vector<snippets::Snippet>& snippets,
    std::optional<std::size_t> editingIndex) {
  if (const auto error = automation::Validate(
          isScript ? automation::Kind::Script : automation::Kind::Workspace,
          candidate)) {
    return error;
  }
  const std::wstring normalized = core::Normalize(candidate.keyword);
  for (std::size_t index = 0; index < existing.size(); ++index) {
    if (editingIndex && *editingIndex == index) continue;
    if (core::Normalize(existing[index].keyword) == normalized) {
      return L"That keyword is already used.";
    }
  }
  for (const auto* items : {&quicklinks, &otherAutomation}) {
    for (const auto& item : *items) {
      if (core::Normalize(item.keyword) == normalized) {
        return L"That keyword is already used by another library item.";
      }
    }
  }
  for (const auto& item : commandAliases) {
    if (core::Normalize(item.alias) == normalized) {
      return L"That keyword is already used by a command alias.";
    }
  }
  for (const auto& item : appAliases) {
    if (core::Normalize(item.alias) == normalized) {
      return L"That keyword is already used by an app alias.";
    }
  }
  for (const auto& item : snippets) {
    if (core::Normalize(item.keyword) == normalized) {
      return L"That keyword is already used by a snippet.";
    }
  }
  return std::nullopt;
}

std::optional<std::wstring> ValidateCommandShortcut(
    const CommandAlias& candidate,
    const std::vector<CommandAlias>& existing,
    const std::vector<std::wstring>& reservedShortcuts,
    std::optional<std::size_t> editingIndex) {
  if (Trim(candidate.stableId).empty()) return L"Choose a command.";
  if (const auto error = automation::ValidateShortcut(candidate.alias)) {
    return error;
  }
  const std::wstring chord = shortcut::ParseShortcut(candidate.alias).display;
  for (const auto& reserved : reservedShortcuts) {
    const auto parsed = shortcut::ParseShortcut(reserved);
    if (parsed.valid && parsed.display == chord) {
      return L"That shortcut is already assigned to a FeatherCast action.";
    }
  }
  const std::wstring normalizedId = NormalizeKeyword(candidate.stableId);
  for (std::size_t index = 0; index < existing.size(); ++index) {
    if (editingIndex && *editingIndex == index) continue;
    if (NormalizeKeyword(existing[index].stableId) == normalizedId) {
      return L"That command already has a shortcut. Edit the existing assignment.";
    }
    const auto parsed = shortcut::ParseShortcut(existing[index].alias);
    if (parsed.valid && parsed.display == chord) {
      return L"That shortcut is already assigned to a FeatherCast action.";
    }
  }
  return std::nullopt;
}

std::vector<std::size_t> SortedSnippetIndices(
    const std::vector<snippets::Snippet>& values) {
  return SortedIndices(
      values, [](const auto& item) { return item.name; },
      [](const auto& item) { return item.keyword; });
}

std::vector<std::size_t> SortedQuicklinkIndices(
    const std::vector<settings::Quicklink>& values) {
  return SortedIndices(
      values,
      [](const auto& item) {
        return item.name.empty() ? item.keyword : item.name;
      },
      [](const auto& item) { return item.keyword; });
}

std::vector<std::size_t> SortedAppAliasIndices(
    const std::vector<AppAlias>& values) {
  return SortedIndices(
      values, [](const auto& item) { return item.appName; },
      [](const auto& item) { return item.alias; });
}

std::vector<std::size_t> SortedCommandAliasIndices(
    const std::vector<CommandAlias>& values) {
  return SortedIndices(
      values,
      [](const auto& item) {
        return item.commandName.empty() ? item.stableId : item.commandName;
      },
      [](const auto& item) { return item.alias; });
}

std::vector<std::size_t> SortedWebSearchIndices(
    const std::vector<WebSearch>& values) {
  return SortedIndices(
      values, [](const auto& item) { return item.keyword; },
      [](const auto& item) { return item.urlTemplate; });
}

}  // namespace feathercast::library
