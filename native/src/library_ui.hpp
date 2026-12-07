#pragma once

#include "library.hpp"
#include "theme.hpp"

#include <windows.h>

#include <functional>
#include <optional>
#include <vector>

namespace feathercast::library_ui {

struct ManagerData {
  std::vector<snippets::Snippet> snippets;
  std::vector<settings::Quicklink> quicklinks;
  std::vector<settings::Quicklink> scripts;
  std::vector<settings::Quicklink> workspaces;
  std::vector<library::CommandAlias> commandShortcuts;
  std::vector<library::AppAlias> appAliases;
  std::vector<library::CommandAlias> commandAliases;
  std::vector<library::AppChoice> availableApps;
  std::vector<library::WebSearch> webSearches;
  bool snippetsWritable = true;
  bool quicklinksWritable = true;
  bool settingsWritable = true;
  std::wstring snippetsMessage;
  std::wstring quicklinksMessage;
  std::wstring settingsMessage;
  std::vector<std::wstring> reservedShortcuts;
};

struct ManagerCallbacks {
  std::function<library::OperationResult(
      const std::vector<snippets::Snippet>&)> saveSnippets;
  std::function<library::OperationResult(
      const std::vector<settings::Quicklink>&)> saveQuicklinks;
  std::function<library::OperationResult(const std::vector<settings::Quicklink>&)> saveScripts;
  std::function<library::OperationResult(const std::vector<settings::Quicklink>&)> saveWorkspaces;
  std::function<library::OperationResult(const std::vector<library::CommandAlias>&)> saveCommandShortcuts;
  std::function<library::OperationResult(
      const std::vector<library::AppAlias>&)> saveAppAliases;
  std::function<library::OperationResult(
      const std::vector<library::CommandAlias>&)> saveCommandAliases;
  std::function<library::OperationResult(
      const std::vector<library::WebSearch>&)> saveWebSearches;
  std::function<library::OperationResult()> restoreDefaultWebSearches;
  std::function<ManagerData()> reload;
  std::function<void()> openSnippetsFile;
  // Returns the outcome of the last queued snippet save once the worker has
  // finished, or nullopt while it is still pending.
  std::function<std::optional<library::OperationResult>()> pollSnippetSave;
};

void ShowLibraryManager(HWND owner, ManagerData data,
                        ManagerCallbacks callbacks,
                        library::ItemKind initialKind,
                        std::wstring initialAppId = {},
                        theme::Theme theme = {},
                        bool highContrast = false);

}  // namespace feathercast::library_ui
