#include "settings_catalog.hpp"

#include "core.hpp"
#include "web_search.hpp"

#include <iterator>
#include <memory>
#include <mutex>
#include <set>

namespace feathercast::settings_catalog {
namespace {

using app::HitType;
using app::SettingsCategory;

constexpr CategoryDescriptor kCategoriesData[] = {
    {SettingsCategory::Shortcut, HitType::SettingsShortcutCategory,
     L"Shortcut", L"Shortcut settings"},
    {SettingsCategory::General, HitType::SettingsGeneralCategory,
     L"General", L"General settings"},
    {SettingsCategory::Results, HitType::SettingsResultsCategory,
     L"Results", L"Results settings"},
    {SettingsCategory::Library, HitType::SettingsLibraryCategory,
     L"Library", L"Snippet and quicklink library"},
    {SettingsCategory::Privacy, HitType::SettingsPrivacyCategory,
     L"Privacy", L"Privacy settings"},
    {SettingsCategory::Extensions, HitType::SettingsExtensionsCategory,
     L"Extensions", L"Extensions settings"},
    {SettingsCategory::Appearance, HitType::SettingsAppearanceCategory,
     L"Appearance", L"Appearance settings"},
    {SettingsCategory::Maintenance, HitType::SettingsMaintenanceCategory,
     L"Maintenance", L"Maintenance settings"},
};

constexpr SettingDescriptor kControlsData[] = {
      {L"shortcut.record", SettingsCategory::Shortcut, HitType::RecordShortcut,
       ControlKind::Custom, L"Record New Shortcut",
       L"Press a new global shortcut. It applies as soon as you press it; Esc cancels.",
       L"Record new shortcut"},
      {L"shortcut.clear", SettingsCategory::Shortcut, HitType::ClearShortcut,
       ControlKind::Action, L"Clear Shortcut", L"Disable the global shortcut.",
       L"Clear global shortcut", Requirement::ExistingShortcut},
      {L"shortcut.screenshot-fullscreen.record", SettingsCategory::Shortcut,
       HitType::RecordScreenshotFullscreenShortcut, ControlKind::Action,
       L"Record or change full screen screenshot shortcut",
       L"Capture a shortcut for full screen screenshots.",
       L"Record or change full screen screenshot shortcut"},
      {L"shortcut.screenshot-fullscreen.clear", SettingsCategory::Shortcut,
       HitType::ClearScreenshotFullscreenShortcut, ControlKind::Action,
       L"Clear full screen screenshot shortcut",
       L"Disable the full screen screenshot shortcut.",
       L"Clear full screen screenshot shortcut",
       Requirement::ExistingScreenshotFullscreenShortcut},
      {L"shortcut.screenshot-region.record", SettingsCategory::Shortcut,
       HitType::RecordScreenshotRegionShortcut, ControlKind::Action,
       L"Record or change region screenshot shortcut",
       L"Capture a shortcut for region screenshots.",
       L"Record or change region screenshot shortcut"},
      {L"shortcut.screenshot-region.clear", SettingsCategory::Shortcut,
       HitType::ClearScreenshotRegionShortcut, ControlKind::Action,
       L"Clear region screenshot shortcut",
       L"Disable the region screenshot shortcut.",
       L"Clear region screenshot shortcut",
       Requirement::ExistingScreenshotRegionShortcut},
      {L"shortcut.record-fullscreen.record", SettingsCategory::Shortcut,
       HitType::RecordFullscreenShortcut, ControlKind::Action,
       L"Record or change full screen recording shortcut",
       L"Capture a shortcut for full screen recording.",
       L"Record or change full screen recording shortcut"},
      {L"shortcut.record-fullscreen.clear", SettingsCategory::Shortcut,
       HitType::ClearFullscreenShortcut, ControlKind::Action,
       L"Clear full screen recording shortcut",
       L"Disable the full screen recording shortcut.",
       L"Clear full screen recording shortcut",
       Requirement::ExistingRecordFullscreenShortcut},
      {L"shortcut.record-region.record", SettingsCategory::Shortcut,
       HitType::RecordRegionShortcut, ControlKind::Action,
       L"Record or change region recording shortcut",
       L"Capture a shortcut for region recording.",
       L"Record or change region recording shortcut"},
      {L"shortcut.record-region.clear", SettingsCategory::Shortcut,
       HitType::ClearRegionShortcut, ControlKind::Action,
       L"Clear region recording shortcut",
       L"Disable the region recording shortcut.",
       L"Clear region recording shortcut", Requirement::ExistingRecordRegionShortcut},
      {L"shortcut.command-shortcuts", SettingsCategory::Shortcut,
       HitType::ManageCommandShortcuts, ControlKind::Action,
       L"Command Shortcuts",
       L"Assign global shortcuts to built-in commands.",
       L"Manage command shortcuts"},
      {L"general.startup", SettingsCategory::General, HitType::StartupToggle,
       ControlKind::Toggle, L"Launch at Sign-in",
       L"Launch FeatherCast when you sign in to Windows.", L"Launch at sign-in"},
      {L"general.updates", SettingsCategory::General, HitType::UpdateChecksToggle,
       ControlKind::Toggle, L"Automatic Update Checks",
       L"Check GitHub Releases once per day.", L"Automatic update checks"},
      {L"general.compact", SettingsCategory::General, HitType::CompactToggle,
       ControlKind::Toggle, L"Compact Mode",
       L"Show only the search bar at rest; results expand below.", L"Compact mode"},
      {L"general.animations", SettingsCategory::General, HitType::AnimationLevel,
       ControlKind::Slider, L"Animation",
       L"Choose how much interface motion FeatherCast uses.", L"Animation level"},
      {L"results.windows", SettingsCategory::Results, HitType::ShowWindowsToggle,
       ControlKind::Toggle, L"Open Window Results",
       L"Include currently open windows in search results.", L"Open window results"},
      {L"results.store-apps", SettingsCategory::Results, HitType::ShowStoreAppsToggle,
       ControlKind::Toggle, L"Store and System Apps",
       L"Include AppsFolder, Store, and system alias entries.", L"Store and system apps"},
      {L"results.auto-height", SettingsCategory::Results,
       HitType::AutoFitResultHeightToggle, ControlKind::Toggle,
       L"Auto-Fit Result Height",
       L"Resize the normal overlay to fit its results instead of keeping a fixed height.",
       L"Auto-fit result height"},
      {L"results.learning", SettingsCategory::Results, HitType::SearchLearningToggle,
       ControlKind::Toggle, L"Learn Search Choices",
       L"Save up to 256 app and command queries locally. Clipboard, phone, and file searches are excluded.",
       L"Learn search choices locally"},
      {L"results.web-fallback", SettingsCategory::Results,
       HitType::WebSearchFallbackToggle, ControlKind::Toggle,
       L"Web Search Fallback",
       L"Offer a web search when nothing local matches. Searches only run after you press Enter.",
       L"Web search fallback"},
      {L"results.web-fallback-engine.down", SettingsCategory::Results,
       HitType::WebSearchEngineDown, ControlKind::Decrement,
       L"Fallback Search Engine",
       L"Search engine keyword used by the web search fallback.",
       L"Previous fallback search engine"},
      {L"results.web-fallback-engine.up", SettingsCategory::Results,
       HitType::WebSearchEngineUp, ControlKind::Increment,
       L"Fallback Search Engine",
       L"Search engine keyword used by the web search fallback.",
       L"Next fallback search engine"},
      {L"results.currency", SettingsCategory::Results, HitType::CurrencyRatesToggle,
       ControlKind::Toggle, L"Currency Rates Online",
       L"Download daily exchange rates from open.er-api.com for currency conversions. Cached rates keep working when off.",
       L"Currency rates online"},
      {L"results.width.down", SettingsCategory::Results, HitType::OverlayWidthDown,
       ControlKind::Decrement, L"Overlay Width", L"Width of the search overlay window.",
       L"Decrease overlay width"},
      {L"results.width.up", SettingsCategory::Results, HitType::OverlayWidthUp,
       ControlKind::Increment, L"Overlay Width", L"Width of the search overlay window.",
       L"Increase overlay width"},
      {L"results.maximum.down", SettingsCategory::Results, HitType::MaxResultsDown,
       ControlKind::Decrement, L"Max Results", L"Maximum number of results to show.",
       L"Decrease maximum results"},
      {L"results.maximum.up", SettingsCategory::Results, HitType::MaxResultsUp,
       ControlKind::Increment, L"Max Results", L"Maximum number of results to show.",
       L"Increase maximum results"},
      {L"library.snippets", SettingsCategory::Library, HitType::ManageSnippets,
       ControlKind::Action, L"Manage Snippets",
       L"Create, edit, and delete reusable text snippets.",
       L"Manage snippets"},
      {L"library.quicklinks", SettingsCategory::Library, HitType::ManageQuicklinks,
       ControlKind::Action, L"Manage Quicklinks",
       L"Create, edit, and delete keyword shortcuts for URLs, files, and folders.",
       L"Manage quicklinks"},
      {L"library.command-aliases", SettingsCategory::Library, HitType::ManageCommandAliases,
       ControlKind::Action, L"Manage Command Aliases",
       L"Assign custom keywords to built-in commands.",
       L"Manage command aliases"},
      // Privacy is grouped Clipboard, Files, Phone, Diagnostics, Your data. The
      // settings page draws matching section headings in this order.
      {L"privacy.clipboard", SettingsCategory::Privacy, HitType::ClipboardHistoryToggle,
       ControlKind::Toggle, L"Clipboard History",
       L"Store copied text locally for launcher search and paste. It is encrypted for your Windows account, and apps that mark content as private, such as password managers, are skipped.",
       L"Clipboard history"},
      {L"privacy.clipboard-limit.down", SettingsCategory::Privacy, HitType::ClipboardLimitDown,
       ControlKind::Decrement, L"Clipboard Retention",
       L"Maximum number of text entries retained locally.",
       L"Decrease clipboard history retention", Requirement::ClipboardEnabled},
      {L"privacy.clipboard-limit.up", SettingsCategory::Privacy, HitType::ClipboardLimitUp,
       ControlKind::Increment, L"Clipboard Retention",
       L"Maximum number of text entries retained locally.",
       L"Increase clipboard history retention", Requirement::ClipboardEnabled},
      {L"privacy.clipboard-days.down", SettingsCategory::Privacy, HitType::ClipboardRetentionDaysDown,
       ControlKind::Decrement, L"Clipboard Retention (Days)",
       L"Maximum age in days before clipboard entries expire (0 for unlimited).",
       L"Decrease clipboard retention days", Requirement::ClipboardEnabled},
      {L"privacy.clipboard-days.up", SettingsCategory::Privacy, HitType::ClipboardRetentionDaysUp,
       ControlKind::Increment, L"Clipboard Retention (Days)",
       L"Maximum age in days before clipboard entries expire (0 for unlimited).",
       L"Increase clipboard retention days", Requirement::ClipboardEnabled},
      {L"privacy.clipboard-exclude-app", SettingsCategory::Privacy, HitType::AddClipboardExcludedApp,
       ControlKind::Action, L"Exclude App from Clipboard",
       L"Prevent clipboard capture when a specific application is active.",
       L"Exclude app from clipboard", Requirement::ClipboardEnabled},
      {L"privacy.clipboard-remove-excluded-app", SettingsCategory::Privacy, HitType::RemoveClipboardExcludedApp,
       ControlKind::Action, L"Remove Excluded App",
       L"Remove an excluded app rule.",
       L"Remove excluded app from clipboard", Requirement::ExistingClipboardExcludedApp},
      // Deleting stored data stays possible after the feature is turned off.
      {L"privacy.clear-clipboard", SettingsCategory::Privacy, HitType::ClearClipboardData,
       ControlKind::Action, L"Clear Clipboard History",
       L"Delete all saved clipboard entries, including favorites.",
       L"Clear clipboard history", Requirement::StorageIdle},
      {L"privacy.file-index", SettingsCategory::Privacy, HitType::FileIndexToggle,
       ControlKind::Toggle, L"Files & Folders Index",
       L"Index selected local folders for launcher search.", L"Files and folders index"},
      {L"privacy.file-content", SettingsCategory::Privacy,
       HitType::FileContentIndexToggle, ControlKind::Toggle,
       L"Search File Contents",
       L"Build a local searchable token index for supported text files.",
       L"Search file contents", Requirement::FileIndexEnabled},
      {L"privacy.file-limit.down", SettingsCategory::Privacy, HitType::FileIndexLimitDown,
       ControlKind::Decrement, L"File Index Limit",
       L"Maximum number of files and folders stored locally.",
       L"Decrease file index limit", Requirement::FileIndexEnabled},
      {L"privacy.file-limit.up", SettingsCategory::Privacy, HitType::FileIndexLimitUp,
       ControlKind::Increment, L"File Index Limit",
       L"Maximum number of files and folders stored locally.",
       L"Increase file index limit", Requirement::FileIndexEnabled},
      {L"privacy.add-file-pattern", SettingsCategory::Privacy, HitType::AddFileIndexPattern,
       ControlKind::Action, L"Add Exclusion Pattern",
       L"Exclude matching files or folders using glob patterns.",
       L"Add file index exclusion pattern", Requirement::FileIndexEnabled},
      {L"privacy.remove-file-pattern", SettingsCategory::Privacy, HitType::RemoveFileIndexPattern,
       ControlKind::Action, L"Remove Exclusion Pattern",
       L"Remove a configured glob exclusion pattern.",
       L"Remove file index exclusion pattern", Requirement::ExistingFileIndexPattern},
      {L"privacy.add-root", SettingsCategory::Privacy, HitType::AddFileRoot,
       ControlKind::Action, L"Add Indexed Folder", L"Add a folder to the local index.",
       L"Add file index folder", Requirement::FileIndexEnabled},
      {L"privacy.remove-root", SettingsCategory::Privacy, HitType::RemoveFileRoot,
       ControlKind::Action, L"Remove Indexed Folder",
       L"Remove one configured folder from the local index.",
       L"Remove indexed folder", Requirement::ExistingFileIndexRoot},
      {L"privacy.default-roots", SettingsCategory::Privacy, HitType::ClearFileRoots,
       ControlKind::Action, L"Use Default Folders",
       L"Index Desktop, Documents, and Downloads.", L"Use default file index folders",
       Requirement::FileIndexEnabled},
      {L"privacy.rebuild-files", SettingsCategory::Privacy,
       HitType::RebuildFileIndex, ControlKind::Action, L"Rebuild File Index",
       L"Reconcile selected folders and rebuild searchable content.",
       L"Rebuild file index", Requirement::FileIndexEnabled},
      {L"privacy.clear-files", SettingsCategory::Privacy, HitType::ClearFileIndexData,
       ControlKind::Action, L"Clear File Index",
       L"Delete the stored file index. It is rebuilt only while indexing is on.",
       L"Clear file index", Requirement::StorageIdle},
      {L"privacy.phone", SettingsCategory::Privacy, HitType::PhoneLinkToggle,
       ControlKind::Toggle, L"Phone Connection",
       L"Listens on your local network (TCP 47800, UDP 47801) for paired phones.",
       L"Phone connection"},
      {L"privacy.phone-open", SettingsCategory::Privacy, HitType::OpenPhoneWindow,
       ControlKind::Action, L"Phone Window",
       L"Pair a phone and see its notifications, photos, and clipboard.",
       L"Open phone window"},
      {L"privacy.diagnostics", SettingsCategory::Privacy, HitType::DiagnosticsToggle,
       ControlKind::Toggle, L"Diagnostics",
       L"Write bounded troubleshooting logs without queries or clipboard text.",
       L"Enable diagnostics"},
      {L"privacy.open-data", SettingsCategory::Privacy, HitType::OpenLocalDataFolder,
       ControlKind::Action, L"Open Local Data", L"Open logs, cache, database, and updates.",
       L"Open local data folder"},
      {L"extensions.reload", SettingsCategory::Extensions, HitType::ReloadExtensions,
       ControlKind::Action, L"Reload Extensions", L"Restart and reload installed plugins.",
       L"Reload extensions", Requirement::ExtensionsIdle},
      {L"extensions.open-folder", SettingsCategory::Extensions, HitType::OpenPluginsFolder,
       ControlKind::Action, L"Open Plugins Folder", L"Open the trusted native plugin folder.",
       L"Open plugins folder"},
      {L"appearance.system-accent", SettingsCategory::Appearance, HitType::AccentToggle,
       ControlKind::Toggle, L"Sync Accent Color",
       L"Match the Windows accent color automatically.", L"Sync accent color"},
      {L"appearance.custom-accent", SettingsCategory::Appearance, HitType::AccentColor,
       ControlKind::Custom, L"Accent Color", L"Choose a custom launcher accent color.",
       L"Pick accent color", Requirement::CustomAccent},
      {L"appearance.text-size.down", SettingsCategory::Appearance,
       HitType::TextSizeDown, ControlKind::Decrement, L"Text Size",
       L"Adjust FeatherCast text independently of Windows text-size settings.",
       L"Decrease FeatherCast text size"},
      {L"appearance.text-size.up", SettingsCategory::Appearance,
       HitType::TextSizeUp, ControlKind::Increment, L"Text Size",
       L"Adjust FeatherCast text independently of Windows text-size settings.",
       L"Increase FeatherCast text size"},
      {L"maintenance.clear-recents", SettingsCategory::Maintenance, HitType::ClearRecents,
       ControlKind::Action, L"Clear Recents", L"Forget recent apps and usage ranking.",
       L"Clear recents"},
      {L"maintenance.clear-icons", SettingsCategory::Maintenance, HitType::ClearIconCache,
       ControlKind::Action, L"Clear Icon Cache", L"Delete cached Windows Shell icons.",
       L"Clear icon cache"},
      {L"maintenance.check-updates", SettingsCategory::Maintenance, HitType::CheckUpdates,
       ControlKind::Action, L"Check for Updates", L"Check GitHub Releases now.",
       L"Check for updates"},
      {L"maintenance.reset-all", SettingsCategory::Maintenance, HitType::ResetAllSettings,
       ControlKind::Action, L"Reset All Settings",
       L"Restore default settings. Snippets, library items, and paired phones are kept.",
       L"Reset all settings"},
};

std::mutex gSearchCacheMutex;
std::shared_ptr<const std::vector<core::PreparedSearchItem>> gSearchItems;

std::shared_ptr<const std::vector<core::PreparedSearchItem>>
PreparedSearchItems() {
  {
    std::lock_guard lock(gSearchCacheMutex);
    if (gSearchItems) return gSearchItems;
  }
  auto built = std::make_shared<std::vector<core::PreparedSearchItem>>();
  built->reserve(std::size(kControlsData));
  for (const auto& descriptor : kControlsData) {
    core::SearchItem item;
    item.id = std::wstring(descriptor.stableId);
    item.name = std::wstring(descriptor.label);
    item.keywords = {std::wstring(descriptor.description),
                     std::wstring(descriptor.accessibleName),
                     std::wstring(descriptor.stableId)};
    if (const auto* category = FindCategory(descriptor.category)) {
      item.keywords.push_back(std::wstring(category->label));
      item.keywords.push_back(std::wstring(category->accessibleName));
    }
    built->push_back(core::PrepareSearchItem(std::move(item)));
  }
  std::lock_guard lock(gSearchCacheMutex);
  if (!gSearchItems) gSearchItems = built;
  return gSearchItems;
}

}  // namespace

const std::span<const CategoryDescriptor>& Categories() {
  static constexpr std::span<const CategoryDescriptor> categories{kCategoriesData};
  return categories;
}

const std::span<const SettingDescriptor>& Catalog() {
  static constexpr std::span<const SettingDescriptor> controls{kControlsData};
  return controls;
}

void FreeSettingsCatalogMemory() {
  std::shared_ptr<const std::vector<core::PreparedSearchItem>> dropped;
  {
    std::lock_guard lock(gSearchCacheMutex);
    dropped = std::move(gSearchItems);
  }
}

std::vector<const SettingDescriptor*> Search(const std::wstring& query) {
  const auto trimmed = core::Trim(query);
  if (trimmed.empty()) return {};

  const auto items = PreparedSearchItems();
  const auto matches = core::SearchPrepared(trimmed, *items);
  std::vector<const SettingDescriptor*> results;
  results.reserve(matches.size());
  for (const auto index : matches) results.push_back(&kControlsData[index]);
  return results;
}

const SettingDescriptor* Find(app::HitType hit) {
  for (const auto& descriptor : Catalog()) {
    if (descriptor.hit == hit) return &descriptor;
  }
  return nullptr;
}

const CategoryDescriptor* FindCategory(app::SettingsCategory category) {
  for (const auto& descriptor : Categories()) {
    if (descriptor.category == category) return &descriptor;
  }
  return nullptr;
}

const CategoryDescriptor* FindCategory(app::HitType hit) {
  for (const auto& descriptor : Categories()) {
    if (descriptor.hit == hit) return &descriptor;
  }
  return nullptr;
}

bool Enabled(const SettingDescriptor& descriptor,
             const CatalogContext& context) {
  switch (descriptor.requirement) {
    case Requirement::Always: return true;
    case Requirement::ExistingShortcut: return context.hasExistingShortcut;
    case Requirement::ExistingScreenshotFullscreenShortcut:
      return context.hasScreenshotFullscreenShortcut;
    case Requirement::ExistingScreenshotRegionShortcut:
      return context.hasScreenshotRegionShortcut;
    case Requirement::ExistingRecordFullscreenShortcut:
      return context.hasRecordFullscreenShortcut;
    case Requirement::ExistingRecordRegionShortcut:
      return context.hasRecordRegionShortcut;
    case Requirement::ClipboardEnabled:
      return context.clipboardEnabled && context.storageIdle;
    case Requirement::FileIndexEnabled:
      return context.fileIndexEnabled && context.storageIdle;
    case Requirement::ExistingClipboardExcludedApp:
      return context.clipboardEnabled && context.hasClipboardExcludedApps && context.storageIdle;
    case Requirement::ExistingFileIndexPattern:
      return context.fileIndexEnabled && context.hasFileIndexExcludePatterns && context.storageIdle;
    case Requirement::ExistingFileIndexRoot:
      return context.fileIndexEnabled && context.hasFileIndexRoots && context.storageIdle;
    case Requirement::StorageIdle: return context.storageIdle;
    case Requirement::ExtensionsIdle: return context.extensionsIdle;
    case Requirement::CustomAccent: return context.customAccent;
  }
  return false;
}

std::wstring DisabledReason(const SettingDescriptor& descriptor,
                            const CatalogContext& context) {
  if (Enabled(descriptor, context)) return L"";
  switch (descriptor.requirement) {
    case Requirement::Always:
      return L"";
    case Requirement::ExistingShortcut:
    case Requirement::ExistingScreenshotFullscreenShortcut:
    case Requirement::ExistingScreenshotRegionShortcut:
    case Requirement::ExistingRecordFullscreenShortcut:
    case Requirement::ExistingRecordRegionShortcut:
      return L"No shortcut is set.";
    case Requirement::ClipboardEnabled:
      return context.clipboardEnabled
                 ? L"Wait for the current storage operation to finish."
                 : L"Turn on Clipboard History to change this.";
    case Requirement::ExistingClipboardExcludedApp:
      if (!context.clipboardEnabled) {
        return L"Turn on Clipboard History to change this.";
      }
      return context.hasClipboardExcludedApps
                 ? L"Wait for the current storage operation to finish."
                 : L"No excluded apps to remove.";
    case Requirement::FileIndexEnabled:
      return context.fileIndexEnabled
                 ? L"Wait for the current storage operation to finish."
                 : L"Turn on Files & Folders Index to change this.";
    case Requirement::ExistingFileIndexPattern:
      if (!context.fileIndexEnabled) {
        return L"Turn on Files & Folders Index to change this.";
      }
      return context.hasFileIndexExcludePatterns
                 ? L"Wait for the current storage operation to finish."
                 : L"No exclusion patterns to remove.";
    case Requirement::ExistingFileIndexRoot:
      if (!context.fileIndexEnabled) {
        return L"Turn on Files & Folders Index to change this.";
      }
      return context.hasFileIndexRoots
                 ? L"Wait for the current storage operation to finish."
                 : L"No indexed folders to remove.";
    case Requirement::StorageIdle:
      return L"Wait for the current storage operation to finish.";
    case Requirement::ExtensionsIdle:
      return L"Extensions are reloading.";
    case Requirement::CustomAccent:
      return L"Turn off Sync Accent Color to pick a custom color.";
  }
  return L"";
}

bool Checked(app::HitType hit, const app::Settings& settings) {
  using app::HitType;
  switch (hit) {
    case HitType::StartupToggle: return settings.startOnStartup;
    case HitType::UpdateChecksToggle: return settings.updateChecksEnabled;
    case HitType::CompactToggle: return settings.compactMode;
    case HitType::AutoFitResultHeightToggle:
      return settings.autoFitResultHeight;
    case HitType::ShowWindowsToggle: return settings.showOpenWindows;
    case HitType::ShowStoreAppsToggle: return settings.showStoreApps;
    case HitType::SearchLearningToggle: return settings.searchLearningEnabled;
    case HitType::WebSearchFallbackToggle:
      return settings.webSearchFallbackEnabled;
    case HitType::ClipboardHistoryToggle: return settings.clipboardHistoryEnabled;
    case HitType::FileIndexToggle: return settings.fileIndexEnabled;
    case HitType::FileContentIndexToggle:
      return settings.fileContentIndexEnabled;
    case HitType::DiagnosticsToggle: return settings.diagnosticsEnabled;
    case HitType::PhoneLinkToggle: return settings.phoneLinkEnabled;
    case HitType::CurrencyRatesToggle: return settings.currencyRatesOnline;
    case HitType::AccentToggle: return settings.syncAccentColor;
    default: return false;
  }
}

AccessibleRole Role(const SettingDescriptor& descriptor) {
  if (descriptor.kind == ControlKind::Toggle) {
    return AccessibleRole::CheckButton;
  }
  if (descriptor.kind == ControlKind::Slider) return AccessibleRole::Slider;
  return AccessibleRole::PushButton;
}

std::wstring AccessibleValue(app::HitType hit,
                             const app::Settings& settings) {
  return AccessibleValue(hit, settings, AccessibleValueContext{});
}

std::wstring AccessibleValue(app::HitType hit, const app::Settings& settings,
                             const AccessibleValueContext& context) {
  if (const auto* descriptor = Find(hit);
      descriptor && descriptor->kind == ControlKind::Toggle) {
    return Checked(hit, settings) ? L"On" : L"Off";
  }
  using app::HitType;
  // Shortcut controls report what is assigned, or that they are listening.
  auto shortcutValue = [&](const std::wstring& assigned, int target) {
    if (context.recording && context.recordingTarget == target) {
      return std::wstring(L"Recording. Press the new shortcut, or Esc to cancel.");
    }
    return assigned.empty() || assigned == L"none" ? std::wstring(L"None")
                                                    : assigned;
  };
  switch (hit) {
    case HitType::RecordShortcut:
      return shortcutValue(settings.shortcut, -1);
    case HitType::RecordScreenshotFullscreenShortcut:
      return shortcutValue(settings.screenshotFullscreenShortcut, 0);
    case HitType::RecordScreenshotRegionShortcut:
      return shortcutValue(settings.screenshotRegionShortcut, 1);
    case HitType::RecordFullscreenShortcut:
      return shortcutValue(settings.recordFullscreenShortcut, 2);
    case HitType::RecordRegionShortcut:
      return shortcutValue(settings.recordRegionShortcut, 3);
    case HitType::AnimationLevel:
      return std::wstring(
          feathercast::settings::AnimationLevelLabel(settings.animationLevel));
    case HitType::OverlayWidthDown:
    case HitType::OverlayWidthUp:
      return std::to_wstring(settings.overlayWidth) + L" px";
    case HitType::MaxResultsDown:
    case HitType::MaxResultsUp:
      return std::to_wstring(settings.maxResults);
    case HitType::WebSearchEngineDown:
    case HitType::WebSearchEngineUp:
      if (const auto* engine = web_search::ResolveEngine(
              settings.searchEngines, settings.webSearchFallbackEngine)) {
        return web_search::EngineName(engine->first, engine->second);
      }
      return L"None";
    case HitType::ClipboardLimitDown:
    case HitType::ClipboardLimitUp:
      return std::to_wstring(settings.clipboardHistoryLimit) + L" entries";
    case HitType::ClipboardRetentionDaysDown:
    case HitType::ClipboardRetentionDaysUp:
      return settings.clipboardRetentionDays == 0
                 ? L"Unlimited"
                 : (std::to_wstring(settings.clipboardRetentionDays) + L" days");
    case HitType::FileIndexLimitDown:
    case HitType::FileIndexLimitUp:
      return std::to_wstring(settings.fileIndexMaxEntries) + L" entries";
    case HitType::AccentColor: return settings.customAccentColor;
    case HitType::TextSizeDown:
    case HitType::TextSizeUp:
      return feathercast::settings::TextSizePercentLabel(
          settings.textSizePercent);
    default: return L"";
  }
}

std::vector<app::HitType> FocusOrder(app::SettingsCategory category,
                                     const CatalogContext& context) {
  std::vector<app::HitType> order;
  for (const auto& control : Catalog()) {
    if (control.category == category && Enabled(control, context)) {
      order.push_back(control.hit);
    }
  }
  return order;
}

std::vector<app::HitType> AccessibilityOrder(app::SettingsCategory category) {
  std::vector<app::HitType> order;
  for (const auto& control : Catalog()) {
    if (control.category == category) order.push_back(control.hit);
  }
  return order;
}

bool ValidateCatalog(std::wstring* error) {
  std::set<std::wstring_view> ids;
  std::set<app::HitType> hits;
  for (const auto& descriptor : Catalog()) {
    if (descriptor.stableId.empty() || descriptor.label.empty() ||
        descriptor.description.empty() || descriptor.accessibleName.empty() ||
        !ids.insert(descriptor.stableId).second ||
        !hits.insert(descriptor.hit).second) {
      if (error) *error = L"Setting metadata and stable identifiers must be complete and unique.";
      return false;
    }
  }
  return Categories().size() == 8;
}

}  // namespace feathercast::settings_catalog
