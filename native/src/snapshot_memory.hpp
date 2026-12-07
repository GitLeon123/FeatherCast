#pragma once
#include "app_types.hpp"

#include <type_traits>

namespace feathercast::search {

// Count capacities (including inline string storage conservatively) once per
// corpus revision, never on keystrokes. Transient result payloads are not cached.
inline std::size_t TextBytes(const std::wstring& value) { return (value.capacity() + 1) * sizeof(wchar_t); }
inline std::size_t TextBytes(const std::vector<std::wstring>& values) {
  std::size_t bytes = values.capacity() * sizeof(std::wstring);
  for (const auto& value : values) bytes += TextBytes(value);
  return bytes;
}
template <typename Token>
inline std::size_t TokenBytes(const std::vector<Token>& values) {
  std::size_t bytes = values.capacity() * sizeof(Token);
  if constexpr (std::is_same_v<Token, std::wstring>) {
    for (const auto& value : values) bytes += TextBytes(value);
  }
  return bytes;
}
inline std::size_t SearchItemBytes(const core::SearchItem& item) {
  std::size_t bytes = TextBytes(item.keywords) + TextBytes(item.aliases);
  for (const auto* value : {&item.id, &item.path, &item.kind, &item.source, &item.name,
                          &item.processName, &item.targetPath, &item.launchTarget, &item.exe}) bytes += TextBytes(*value);
  return bytes;
}
inline std::size_t SnapshotBytes(const app::SearchSnapshot& snapshot) {
  std::size_t bytes = sizeof(snapshot);
  bytes += snapshot.pool.capacity() * sizeof(app::DisplayItem);
  for (const auto& item : snapshot.pool) {
    if (item.IsExtension() || item.IsAction() || item.HasUtility() ||
        item.HasTimer() || item.IsCapability() || item.IsCalculator() ||
        item.IsConversion() || item.IsRunCommand() || item.IsSymbol() ||
        item.IsWebSearch()) {
      return SIZE_MAX;
    }
    bytes += TextBytes(item.commandDetail);
    if (const auto* app = item.TryApp()) {
      for (const auto* value : {&app->id, &app->name, &app->path, &app->source,
           &app->launchTarget, &app->targetPath, &app->args, &app->cwd,
           &app->appUserModelId, &app->iconKey, &app->gameProvider}) {
        bytes += TextBytes(*value);
      }
      bytes += TextBytes(app->keywords);
    } else if (const auto* win = item.TryWindow()) {
      for (const auto* value : {&win->name, &win->exe, &win->processName, &win->iconKey}) {
        bytes += TextBytes(*value);
      }
    } else if (const auto* snip = item.TrySnippetPayload()) {
      bytes += TextBytes(snip->snippet.keyword) + TextBytes(snip->snippet.name) +
               TextBytes(snip->snippet.text) + TextBytes(snip->keywords);
    } else if (const auto* clip = item.TryClipboardPayload()) {
      bytes += TextBytes(clip->entry.id) + TextBytes(clip->entry.text) +
               TextBytes(clip->entry.preview) + TextBytes(clip->keywords);
    } else if (const auto* cmd = item.TryCommand()) {
      bytes += TextBytes(cmd->stableId) + TextBytes(cmd->name) +
               TextBytes(cmd->keywords);
    }
  }
  for (const auto* indices : {&snapshot.appItems, &snapshot.pinned, &snapshot.recent,
       &snapshot.windowItems, &snapshot.system, &snapshot.systemFolders,
       &snapshot.commandItems, &snapshot.snippetItems, &snapshot.clipboardItems,
       &snapshot.gameItems}) {
    bytes += indices->capacity() * sizeof(std::uint32_t);
  }
  bytes += snapshot.searchItems.capacity() * sizeof(core::PreparedSearchItem);
  for (const auto& item : snapshot.searchItems) {
    bytes += SearchItemBytes(item.item) + TextBytes(item.lowerNameOverride);
    bytes += item.fields.capacity() * sizeof(core::PreparedField);
    for (const auto& field : item.fields) {
      bytes += TextBytes(field.normalized) + TokenBytes(field.tokens) +
               TextBytes(field.acronym);
      if (field.extraBoundaryBits.words) {
        bytes += sizeof(std::vector<std::uint64_t>) +
                 field.extraBoundaryBits.words->capacity() * sizeof(std::uint64_t);
      }
    }
  }
  for (const auto* items : {&snapshot.clipboardSearchItems, &snapshot.gameSearchItems}) {
    bytes += items->capacity() * sizeof(core::SearchItem);
    for (const auto& item : *items) bytes += SearchItemBytes(item);
  }
  return bytes;
}

}  // namespace feathercast::search
