#include "capability_catalog.hpp"
#include "accessibility_projection.hpp"
#include "command_catalog.hpp"
#include "screenshot_rasterizer.hpp"
#include "settings_catalog.hpp"
#include "settings_presentation.hpp"
#include "shortcut.hpp"
#include "result_icons.hpp"
#include "test_framework.hpp"
#include "theme.hpp"
#include "ui_state.hpp"
#include "ui_renderer.hpp"
#include "window_activation.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <memory>
#include <optional>
#include <vector>

int main() {
  feathercast::ui::HitRegions geometry;
  geometry.push_back(
      {{0, 0, 100, 100}, feathercast::app::HitType::Gear});
  geometry.push_back(
      {{20, 20, 40, 40}, feathercast::app::HitType::ConfirmAction});
  assert(geometry.At(30, 30));
  assert(geometry.At(30, 30)->type ==
         feathercast::app::HitType::ConfirmAction);
  assert(geometry.At(90, 90)->type == feathercast::app::HitType::Gear);
  assert(geometry.At(120, 120) == nullptr);

  std::wstring error;
  assert(feathercast::commands::ValidateCatalog(&error));
  assert(feathercast::capabilities::ValidateCatalog(&error));
  assert(feathercast::settings_catalog::ValidateCatalog(&error));
  const feathercast::theme::Theme defaultTheme;
  assert(feathercast::theme::ContrastRatio(defaultTheme.textDim,
                                           defaultTheme.settingsBackground) >=
         4.5f);
  const auto readableOnDark = feathercast::theme::EnsureContrast(
      feathercast::theme::Color{0.20f, 0.20f, 0.22f, 1.0f},
      defaultTheme.settingsBackground);
  assert(feathercast::theme::ContrastRatio(readableOnDark,
                                           defaultTheme.settingsBackground) >=
         4.5f);
  const auto readableOnLight = feathercast::theme::EnsureContrast(
      feathercast::theme::Color{0.80f, 0.80f, 0.82f, 1.0f},
      feathercast::theme::Color{0.95f, 0.95f, 0.95f, 1.0f});
  assert(feathercast::theme::ContrastRatio(
             readableOnLight, feathercast::theme::Color{0.95f, 0.95f, 0.95f,
                                                        1.0f}) >= 4.5f);
  const auto commands = feathercast::commands::BuildCommandItems();
  assert(!commands.empty());
  assert(std::all_of(commands.begin(), commands.end(),
                     [](const auto& item) { return item.IsCommand(); }));
  const auto* shutdown =
      feathercast::commands::Find(feathercast::app::CommandKind::ShutDown);
  assert(shutdown && shutdown->confirmation);
  const auto* discover = feathercast::commands::Find(
      feathercast::app::CommandKind::DiscoverFeatherCast);
  assert(discover && discover->stableId == L"discover-feathercast");
  for (const std::wstring keyword : {L"help", L"features", L"shortcuts",
                                     L"how to"}) {
    assert(std::find(discover->keywords.begin(), discover->keywords.end(),
                     keyword) != discover->keywords.end());
  }
  for (const auto& [kind, stableId] : {
           std::pair{feathercast::app::CommandKind::ScreenshotFullscreen,
                     std::wstring_view{L"screenshot-fullscreen"}},
           std::pair{feathercast::app::CommandKind::ScreenshotRegion,
                     std::wstring_view{L"screenshot-region"}},
           std::pair{feathercast::app::CommandKind::RecordFullscreen,
                     std::wstring_view{L"record-fullscreen"}},
           std::pair{feathercast::app::CommandKind::RecordRegion,
                     std::wstring_view{L"record-region"}}}) {
    const auto* descriptor = feathercast::commands::Find(kind);
    assert(descriptor && descriptor->stableId == stableId);
  }

  const auto capabilityMatches =
      feathercast::capabilities::Search(L"math expression");
  assert(!capabilityMatches.empty());
  assert(capabilityMatches.front()->stableId == L"calculator");
  const auto capabilityItem =
      feathercast::capabilities::Display(*capabilityMatches.front());
  assert(capabilityItem.IsCapability());
  assert(capabilityItem.Key() == L"capability:calculator");
  assert(capabilityItem.Capability().action.kind ==
         feathercast::app::CapabilityActionKind::SeedQuery);

  using feathercast::ui::ResultIcon;
  feathercast::app::DisplayItem gameFallback;
  {
    auto& app = gameFallback.MutableApp();
    app.name = L"Game without a local icon";
    app.path = L"E:\\Games\\Fixture";
    app.isGame = true;
  }
  assert(gameFallback.IconKey().empty());
  assert(feathercast::ui::ResolveResultIcon(gameFallback) ==
         ResultIcon::Gamepad);

  const std::array capabilityIcons{
      std::pair{L"timers", ResultIcon::Clock},
      std::pair{L"setting-search", ResultIcon::Gear},
      std::pair{L"clipboard-favorites", ResultIcon::Clipboard},
      std::pair{L"apps", ResultIcon::AppGrid},
      std::pair{L"games", ResultIcon::Gamepad},
      std::pair{L"windows", ResultIcon::Windows},
      std::pair{L"window-management", ResultIcon::WindowLayout},
      std::pair{L"actions", ResultIcon::Actions},
      std::pair{L"calculator", ResultIcon::Calculator},
      std::pair{L"conversions", ResultIcon::Convert},
      std::pair{L"time-utilities", ResultIcon::Clock},
      std::pair{L"uuid", ResultIcon::Code},
      std::pair{L"web-search", ResultIcon::WebSearch},
      std::pair{L"run-command", ResultIcon::Terminal},
      std::pair{L"text-utilities", ResultIcon::Code},
      std::pair{L"color-converter", ResultIcon::Palette},
      std::pair{L"screenshots", ResultIcon::Copy},
      std::pair{L"screen-recording", ResultIcon::Monitor},
      std::pair{L"file-preview", ResultIcon::Eye},
      std::pair{L"emoji", ResultIcon::Smile},
      std::pair{L"symbols", ResultIcon::Symbols},
      std::pair{L"files", ResultIcon::FolderSearch},
      std::pair{L"clipboard", ResultIcon::Clipboard},
      std::pair{L"phone-notifications", ResultIcon::Phone},
      std::pair{L"phone-photos", ResultIcon::Phone},
      std::pair{L"phone-clipboard", ResultIcon::Phone},
      std::pair{L"phone-media", ResultIcon::PlayPause},
      std::pair{L"phone-messages", ResultIcon::Phone},
      std::pair{L"phone-files", ResultIcon::Folder},
      std::pair{L"snippets", ResultIcon::Document},
      std::pair{L"quicklinks", ResultIcon::Link},
      std::pair{L"system-commands", ResultIcon::Terminal},
      std::pair{L"windows-settings", ResultIcon::Gear},
      std::pair{L"plugins", ResultIcon::Puzzle},
      std::pair{L"shortcut", ResultIcon::Keyboard},
      std::pair{L"hidden-apps", ResultIcon::EyeOff},
      std::pair{L"file-actions", ResultIcon::File},
      std::pair{L"keep-awake", ResultIcon::Monitor},
  };
  assert(capabilityIcons.size() == feathercast::capabilities::Catalog().size());
  for (const auto& [stableId, expected] : capabilityIcons) {
    const auto found = std::find_if(
        feathercast::capabilities::Catalog().begin(),
        feathercast::capabilities::Catalog().end(),
        [&](const auto& descriptor) { return descriptor.stableId == stableId; });
    assert(found != feathercast::capabilities::Catalog().end());
    assert(feathercast::ui::ResolveResultIcon(
               feathercast::capabilities::Display(*found)) == expected);
    assert(expected != ResultIcon::App);
  }

  using feathercast::app::CommandKind;
  const std::array commandIcons{
      std::pair{CommandKind::Settings, ResultIcon::Gear},
      std::pair{CommandKind::Games, ResultIcon::Gamepad},
      std::pair{CommandKind::Quit, ResultIcon::Exit},
      std::pair{CommandKind::Restart, ResultIcon::Refresh},
      std::pair{CommandKind::RefreshApps, ResultIcon::Refresh},
      std::pair{CommandKind::ClearIconCache, ResultIcon::Trash},
      std::pair{CommandKind::ClearRecents, ResultIcon::HistoryOff},
      std::pair{CommandKind::OpenDataFolder, ResultIcon::FolderGear},
      std::pair{CommandKind::OpenLocalDataFolder, ResultIcon::Database},
      std::pair{CommandKind::ReloadExtensions, ResultIcon::PuzzleRefresh},
      std::pair{CommandKind::LockPC, ResultIcon::Lock},
      std::pair{CommandKind::SleepPC, ResultIcon::Moon},
      std::pair{CommandKind::MuteAudio, ResultIcon::SpeakerOff},
      std::pair{CommandKind::ShutDown, ResultIcon::Power},
      std::pair{CommandKind::RestartPC, ResultIcon::PowerRefresh},
      std::pair{CommandKind::EmptyRecycleBin, ResultIcon::Trash},
      std::pair{CommandKind::ClearClipboardHistory, ResultIcon::ClipboardOff},
      std::pair{CommandKind::OpenSnippetsFile, ResultIcon::Document},
      std::pair{CommandKind::ReloadSnippets, ResultIcon::DocumentRefresh},
      std::pair{CommandKind::OpenThemeFile, ResultIcon::Palette},
      std::pair{CommandKind::ReloadTheme, ResultIcon::PaletteRefresh},
      std::pair{CommandKind::CheckForUpdates, ResultIcon::Download},
      std::pair{CommandKind::ClipboardHistory, ResultIcon::Clipboard},
      std::pair{CommandKind::EmojiPicker, ResultIcon::Smile},
      std::pair{CommandKind::DiscoverFeatherCast, ResultIcon::Compass},
      std::pair{CommandKind::VolumeControl, ResultIcon::Sliders},
      std::pair{CommandKind::VolumeUp, ResultIcon::SpeakerPlus},
      std::pair{CommandKind::VolumeDown, ResultIcon::SpeakerMinus},
      std::pair{CommandKind::MediaPlayPause, ResultIcon::PlayPause},
      std::pair{CommandKind::MediaNext, ResultIcon::NextTrack},
      std::pair{CommandKind::MediaPrevious, ResultIcon::PreviousTrack},
      std::pair{CommandKind::ShowDesktop, ResultIcon::Monitor},
      std::pair{CommandKind::GenerateUuid, ResultIcon::Code},
      std::pair{CommandKind::ScreenshotFullscreen, ResultIcon::Copy},
      std::pair{CommandKind::ScreenshotRegion, ResultIcon::Copy},
      std::pair{CommandKind::RecordFullscreen, ResultIcon::Monitor},
      std::pair{CommandKind::RecordRegion, ResultIcon::Monitor},
      std::pair{CommandKind::Timers, ResultIcon::Clock},
      std::pair{CommandKind::OpenPhone, ResultIcon::Phone},
      std::pair{CommandKind::PhoneNotifications, ResultIcon::Phone},
      std::pair{CommandKind::PhonePhotos, ResultIcon::Phone},
      std::pair{CommandKind::PhoneClipboard, ResultIcon::Phone},
      std::pair{CommandKind::FindMyPhone, ResultIcon::Phone},
      std::pair{CommandKind::PhoneMedia, ResultIcon::PlayPause},
      std::pair{CommandKind::PhoneMessages, ResultIcon::Phone},
      std::pair{CommandKind::PhoneFiles, ResultIcon::Folder},
      std::pair{CommandKind::SendFileToPhone, ResultIcon::Download},
      std::pair{CommandKind::CancelPhoneTransfers, ResultIcon::Close},
      std::pair{CommandKind::ManageAutomation, ResultIcon::Terminal},
      std::pair{CommandKind::PhoneScreen, ResultIcon::Phone},
      std::pair{CommandKind::HiddenApps, ResultIcon::EyeOff},
      std::pair{CommandKind::Hibernate, ResultIcon::Moon},
      std::pair{CommandKind::KeepAwake, ResultIcon::Monitor},
  };
  assert(commandIcons.size() == feathercast::commands::Catalog().size());
  for (const auto& [kind, expected] : commandIcons) {
    feathercast::app::DisplayItem item;
    item.MutableCommand().command = kind;
    assert(feathercast::commands::Find(kind));
    assert(feathercast::ui::ResolveResultIcon(item) == expected);
    assert(expected != ResultIcon::App);
  }

  using feathercast::app::ActionKind;
  const std::array actionIcons{
      std::pair{ActionKind::None, ResultIcon::Actions},
      std::pair{ActionKind::Open, ResultIcon::ExternalLink},
      std::pair{ActionKind::RunAsAdmin, ResultIcon::Shield},
      std::pair{ActionKind::OpenLocation, ResultIcon::Folder},
      std::pair{ActionKind::CopyPath, ResultIcon::Copy},
      std::pair{ActionKind::Pin, ResultIcon::Pin},
      std::pair{ActionKind::Unpin, ResultIcon::PinOff},
      std::pair{ActionKind::PinInvocation, ResultIcon::Pin},
      std::pair{ActionKind::UnpinInvocation, ResultIcon::PinOff},
      std::pair{ActionKind::EditAlias, ResultIcon::Edit},
      std::pair{ActionKind::ResetRanking, ResultIcon::HistoryOff},
      std::pair{ActionKind::ConfigureCommandShortcut, ResultIcon::Keyboard},
      std::pair{ActionKind::Hide, ResultIcon::EyeOff},
      std::pair{ActionKind::Unhide, ResultIcon::Eye},
      std::pair{ActionKind::Switch, ResultIcon::Windows},
      std::pair{ActionKind::Minimize, ResultIcon::Minimize},
      std::pair{ActionKind::MaximizeRestore, ResultIcon::Maximize},
      std::pair{ActionKind::CloseWindow, ResultIcon::Close},
      std::pair{ActionKind::MoveWindowLeftHalf, ResultIcon::WindowLeft},
      std::pair{ActionKind::MoveWindowRightHalf, ResultIcon::WindowRight},
      std::pair{ActionKind::MoveWindowTopHalf, ResultIcon::WindowTop},
      std::pair{ActionKind::MoveWindowBottomHalf, ResultIcon::WindowBottom},
      std::pair{ActionKind::CenterWindow, ResultIcon::Center},
      std::pair{ActionKind::MoveWindowNextDisplay, ResultIcon::MultiMonitor},
      std::pair{ActionKind::CopyText, ResultIcon::Copy},
      std::pair{ActionKind::PasteText, ResultIcon::Clipboard},
      std::pair{ActionKind::DeleteClipboard, ResultIcon::Trash},
      std::pair{ActionKind::EndTask, ResultIcon::Close},
      std::pair{ActionKind::ToggleAlwaysOnTop, ResultIcon::Pin},
      std::pair{ActionKind::CopyFile, ResultIcon::Copy},
      std::pair{ActionKind::ShowProperties, ResultIcon::Gear},
      std::pair{ActionKind::OpenWith, ResultIcon::ExternalLink},
      std::pair{ActionKind::ManageHiddenApps, ResultIcon::EyeOff},
  };
  for (const auto& [kind, expected] : actionIcons) {
    feathercast::app::DisplayItem item;
    item.MutableAction().action = kind;
    assert(feathercast::ui::ResolveResultIcon(item) == expected);
  }

  feathercast::app::DisplayItem internal;
  internal.MutableCalculation().isConversion = false;
  assert(feathercast::ui::ResolveResultIcon(internal) == ResultIcon::Calculator);
  internal = {};
  internal.MutableCalculation().isConversion = true;
  assert(feathercast::ui::ResolveResultIcon(internal) == ResultIcon::Convert);
  internal = {};
  internal.MutableWebSearch();
  assert(feathercast::ui::ResolveResultIcon(internal) == ResultIcon::WebSearch);
  internal = {};
  internal.MutableExtensionPayload();
  assert(feathercast::ui::ResolveResultIcon(internal) == ResultIcon::Puzzle);
  internal = {};
  internal.MutableSnippetPayload();
  assert(feathercast::ui::ResolveResultIcon(internal) == ResultIcon::Document);
  internal = {};
  internal.MutableClipboardPayload();
  assert(feathercast::ui::ResolveResultIcon(internal) == ResultIcon::Clipboard);
  internal = {};
  internal.MutableRunCommandPayload();
  assert(feathercast::ui::ResolveResultIcon(internal) == ResultIcon::Terminal);
  for (const auto [kind, expected] : {
           std::pair{feathercast::app::UtilityKind::LocalTime, ResultIcon::Clock},
           std::pair{feathercast::app::UtilityKind::LocalDate, ResultIcon::Calendar},
           std::pair{feathercast::app::UtilityKind::IsoWeek, ResultIcon::CalendarWeek},
           std::pair{feathercast::app::UtilityKind::UnixTime, ResultIcon::Code},
           std::pair{feathercast::app::UtilityKind::Text, ResultIcon::Code},
           std::pair{feathercast::app::UtilityKind::Color, ResultIcon::Palette}}) {
    internal = {};
    internal.MutableUtility() = feathercast::app::UtilityResult{kind};
    assert(feathercast::ui::ResolveResultIcon(internal) == expected);
  }
  internal = {};
  internal.MutableApp().source = L"quicklink";
  assert(feathercast::ui::ResolveResultIcon(internal) == ResultIcon::Link);
  internal = {};
  internal.MutableApp().source = L"file";
  assert(feathercast::ui::ResolveResultIcon(internal) == ResultIcon::File);
  internal.MutableApp().fileIsDirectory = true;
  assert(feathercast::ui::ResolveResultIcon(internal) == ResultIcon::Folder);
  internal = {};
  assert(feathercast::ui::ResolveResultIcon(internal) == ResultIcon::App);

  feathercast::settings_catalog::CatalogContext context;
  for (const auto& [hit, requirement] : {
           std::pair{
               feathercast::app::HitType::ClearScreenshotFullscreenShortcut,
               feathercast::settings_catalog::Requirement::
                   ExistingScreenshotFullscreenShortcut},
           std::pair{
               feathercast::app::HitType::ClearScreenshotRegionShortcut,
               feathercast::settings_catalog::Requirement::
                   ExistingScreenshotRegionShortcut},
           std::pair{
               feathercast::app::HitType::ClearFullscreenShortcut,
               feathercast::settings_catalog::Requirement::
                   ExistingRecordFullscreenShortcut},
           std::pair{
               feathercast::app::HitType::ClearRegionShortcut,
               feathercast::settings_catalog::Requirement::
                   ExistingRecordRegionShortcut}}) {
    const auto* descriptor = feathercast::settings_catalog::Find(hit);
    assert(descriptor && descriptor->requirement == requirement);
    assert(!feathercast::settings_catalog::Enabled(*descriptor, context));
  }
  context.hasScreenshotFullscreenShortcut = true;
  assert(feathercast::settings_catalog::Enabled(
      *feathercast::settings_catalog::Find(
          feathercast::app::HitType::ClearScreenshotFullscreenShortcut),
      context));
  assert(!feathercast::settings_catalog::Enabled(
      *feathercast::settings_catalog::Find(
          feathercast::app::HitType::ClearScreenshotRegionShortcut),
      context));
  context.clipboardEnabled = false;
  auto privacy = feathercast::settings_catalog::FocusOrder(
      feathercast::app::SettingsCategory::Privacy, context);
  assert(std::find(privacy.begin(), privacy.end(),
                   feathercast::app::HitType::ClipboardLimitDown) ==
         privacy.end());
  context.clipboardEnabled = true;
  privacy = feathercast::settings_catalog::FocusOrder(
      feathercast::app::SettingsCategory::Privacy, context);
  assert(std::find(privacy.begin(), privacy.end(),
                   feathercast::app::HitType::ClipboardLimitDown) !=
         privacy.end());
  const auto accessibilityPrivacy =
      feathercast::settings_catalog::AccessibilityOrder(
          feathercast::app::SettingsCategory::Privacy);
  assert(std::find(accessibilityPrivacy.begin(), accessibilityPrivacy.end(),
                   feathercast::app::HitType::RemoveClipboardExcludedApp) !=
         accessibilityPrivacy.end());
  const auto* removeExcluded = feathercast::settings_catalog::Find(
      feathercast::app::HitType::RemoveClipboardExcludedApp);
  assert(removeExcluded &&
         removeExcluded->requirement ==
             feathercast::settings_catalog::Requirement::ExistingClipboardExcludedApp);
  assert(!feathercast::settings_catalog::Enabled(*removeExcluded, context));
  context.hasClipboardExcludedApps = true;
  assert(feathercast::settings_catalog::Enabled(*removeExcluded, context));
  context.storageIdle = false;
  assert(!feathercast::settings_catalog::Enabled(*removeExcluded, context));
  context.storageIdle = true;
  context.fileIndexEnabled = true;
  const auto* removePattern = feathercast::settings_catalog::Find(
      feathercast::app::HitType::RemoveFileIndexPattern);
  const auto* removeRoot = feathercast::settings_catalog::Find(
      feathercast::app::HitType::RemoveFileRoot);
  assert(removePattern && removeRoot);
  assert(!feathercast::settings_catalog::Enabled(*removePattern, context));
  assert(!feathercast::settings_catalog::Enabled(*removeRoot, context));
  context.hasFileIndexExcludePatterns = true;
  context.hasFileIndexRoots = true;
  assert(feathercast::settings_catalog::Enabled(*removePattern, context));
  assert(feathercast::settings_catalog::Enabled(*removeRoot, context));
  const auto* clipboardLimit = feathercast::settings_catalog::Find(
      feathercast::app::HitType::ClipboardLimitDown);
  assert(clipboardLimit);
  context.storageIdle = false;
  assert(!feathercast::settings_catalog::Enabled(*clipboardLimit, context));
  feathercast::app::Settings settingValues;
  settingValues.compactMode = true;
  assert(feathercast::settings_catalog::Checked(
      feathercast::app::HitType::CompactToggle, settingValues));
  const auto* animation = feathercast::settings_catalog::Find(
      feathercast::app::HitType::AnimationLevel);
  assert(animation);
  assert(animation->kind ==
         feathercast::settings_catalog::ControlKind::Slider);
  assert(feathercast::settings_catalog::Role(*animation) ==
         feathercast::settings_catalog::AccessibleRole::Slider);
  assert(feathercast::settings_catalog::AccessibleValue(
             feathercast::app::HitType::AnimationLevel, settingValues) ==
         L"Full");
  const auto* compactDescriptor = feathercast::settings_catalog::Find(
      feathercast::app::HitType::CompactToggle);
  assert(compactDescriptor &&
         feathercast::settings_catalog::Role(*compactDescriptor) ==
             feathercast::settings_catalog::AccessibleRole::CheckButton);
  assert(feathercast::settings_catalog::AccessibleValue(
              feathercast::app::HitType::CompactToggle, settingValues) == L"On");
  const auto* autoFitDescriptor = feathercast::settings_catalog::Find(
      feathercast::app::HitType::AutoFitResultHeightToggle);
  assert(autoFitDescriptor &&
         feathercast::settings_catalog::Role(*autoFitDescriptor) ==
             feathercast::settings_catalog::AccessibleRole::CheckButton);
  settingValues.autoFitResultHeight = false;
  assert(feathercast::settings_catalog::AccessibleValue(
             feathercast::app::HitType::AutoFitResultHeightToggle,
             settingValues) == L"Off");
  assert(feathercast::settings_catalog::AccessibleValue(
             feathercast::app::HitType::OverlayWidthDown, settingValues) ==
         L"720 px");
  {
    using feathercast::app::HitType;
    namespace catalog = feathercast::settings_catalog;
    // Stored data can be cleared while the feature is off, but not while a
    // storage operation is running.
    catalog::CatalogContext idle;
    for (const auto hit : {HitType::ClearClipboardData,
                           HitType::ClearFileIndexData}) {
      const auto* clear = catalog::Find(hit);
      assert(clear && clear->requirement == catalog::Requirement::StorageIdle);
      assert(catalog::Enabled(*clear, idle));
      assert(catalog::DisabledReason(*clear, idle).empty());
      auto busy = idle;
      busy.storageIdle = false;
      assert(!catalog::Enabled(*clear, busy));
      assert(!catalog::DisabledReason(*clear, busy).empty());
    }
    // Disabled rows explain themselves.
    const auto* retention = catalog::Find(HitType::ClipboardLimitDown);
    assert(retention && !catalog::Enabled(*retention, idle));
    assert(catalog::DisabledReason(*retention, idle) ==
           L"Turn on Clipboard History to change this.");
    const auto* patternRemove = catalog::Find(HitType::RemoveFileIndexPattern);
    auto indexOn = idle;
    indexOn.fileIndexEnabled = true;
    assert(catalog::DisabledReason(*patternRemove, indexOn) ==
           L"No exclusion patterns to remove.");
    // Privacy controls are grouped: clipboard, files, phone, diagnostics, data.
    const auto order = catalog::AccessibilityOrder(
        feathercast::app::SettingsCategory::Privacy);
    auto position = [&](HitType hit) {
      return std::find(order.begin(), order.end(), hit) - order.begin();
    };
    assert(position(HitType::ClipboardHistoryToggle) <
           position(HitType::ClearClipboardData));
    assert(position(HitType::ClearClipboardData) <
           position(HitType::FileIndexToggle));
    assert(position(HitType::FileIndexToggle) <
           position(HitType::ClearFileIndexData));
    assert(position(HitType::ClearFileIndexData) <
           position(HitType::PhoneLinkToggle));
    assert(position(HitType::OpenPhoneWindow) <
           position(HitType::DiagnosticsToggle));
    assert(position(HitType::DiagnosticsToggle) <
           position(HitType::OpenLocalDataFolder));
    // Shortcut controls expose the assigned shortcut and the recording state.
    feathercast::app::Settings shortcuts;
    shortcuts.shortcut = L"Alt+Space";
    shortcuts.screenshotRegionShortcut = L"none";
    assert(catalog::AccessibleValue(HitType::RecordShortcut, shortcuts) ==
           L"Alt+Space");
    assert(catalog::AccessibleValue(HitType::RecordScreenshotRegionShortcut,
                                    shortcuts) == L"None");
    catalog::AccessibleValueContext recording{true, 1};
    assert(catalog::AccessibleValue(HitType::RecordScreenshotRegionShortcut,
                                    shortcuts, recording)
               .starts_with(L"Recording"));
    assert(catalog::AccessibleValue(HitType::RecordShortcut, shortcuts,
                                    recording) == L"Alt+Space");
    // New controls.
    assert(catalog::Find(HitType::CurrencyRatesToggle));
    assert(catalog::Find(HitType::ManageCommandShortcuts));
    assert(catalog::Find(HitType::ResetAllSettings));
    assert(catalog::Checked(HitType::CurrencyRatesToggle, shortcuts));
    assert(catalog::Find(HitType::StartupToggle)->accessibleName ==
           L"Launch at sign-in");
    assert(catalog::Find(HitType::CheckUpdates)->accessibleName ==
           L"Check for updates");
    assert(catalog::ValidateCatalog());
  }
  const auto generalControls = feathercast::settings_catalog::FocusOrder(
      feathercast::app::SettingsCategory::General, context);
  assert(std::count(generalControls.begin(), generalControls.end(),
                    feathercast::app::HitType::AnimationLevel) == 1);
  const auto startupMatches =
      feathercast::settings_catalog::Search(L"sign in");
  assert(!startupMatches.empty() &&
         startupMatches.front()->hit ==
             feathercast::app::HitType::StartupToggle);
  const auto privacyMatches =
      feathercast::settings_catalog::Search(L"privacy file index");
  assert(!privacyMatches.empty() &&
         privacyMatches.front()->category ==
             feathercast::app::SettingsCategory::Privacy);
  const auto libraryControls = feathercast::settings_catalog::FocusOrder(
      feathercast::app::SettingsCategory::Library, context);
  assert(libraryControls.size() == 3);
  assert(libraryControls[0] == feathercast::app::HitType::ManageSnippets);
  assert(libraryControls[1] == feathercast::app::HitType::ManageQuicklinks);
  assert(libraryControls[2] == feathercast::app::HitType::ManageCommandAliases);
  const auto snippetsCapability = std::find_if(
      feathercast::capabilities::Catalog().begin(),
      feathercast::capabilities::Catalog().end(), [](const auto& item) {
        return item.stableId == L"snippets";
      });
  assert(snippetsCapability != feathercast::capabilities::Catalog().end());
  assert(snippetsCapability->action.kind ==
         feathercast::app::CapabilityActionKind::OpenSettings);
  assert(snippetsCapability->action.settingsCategory ==
         feathercast::app::SettingsCategory::Library);

  feathercast::ui::OverlayState overlay;
  overlay.selectionRestorationAllowed = true;
  overlay.status = feathercast::app::StatusMessage{
      feathercast::app::StatusSeverity::Error, L"Previous error"};
  const auto resetEffects = feathercast::ui::OverlayController::ResetForShow(
      overlay, feathercast::app::View::Search);
  assert((resetEffects & feathercast::ui::Effect(
                             feathercast::ui::UiEffect::RequestSearch)) != 0);
  assert(!overlay.status);
  assert(!feathercast::ui::OverlayController::CanRestoreSelection(overlay));
  feathercast::ui::OverlayController::ArmSelectionRestoration(overlay);
  assert(feathercast::ui::OverlayController::CanRestoreSelection(overlay));
  feathercast::ui::OverlayController::SetQuery(overlay, L"terminal");
  assert(!feathercast::ui::OverlayController::CanRestoreSelection(overlay));

  feathercast::ui::OverlayState resumed;
  feathercast::ui::OverlayController::ResetForShow(
      resumed, feathercast::app::View::Search, L"2 + 2", true);
  assert(resumed.query == L"2 + 2" && resumed.caret == resumed.query.size());
  const auto resumedSelection =
      feathercast::ui::OverlayController::SelectionRange(resumed);
  assert(resumedSelection && resumedSelection->first == 0 &&
         resumedSelection->second == resumed.query.size());
  // The first new text starts a fresh expression by replacing the resumed one.
  feathercast::ui::OverlayController::InsertText(resumed, L"3");
  assert(resumed.query == L"3");

  // Moving the caret first opts into continuing the resumed expression.
  feathercast::ui::OverlayController::SetQuery(resumed, L"2 + 2");
  feathercast::ui::OverlayController::MoveCaret(
      resumed, resumed.query.size(), false);
  feathercast::ui::OverlayController::InsertText(resumed, L" + 3");
  assert(resumed.query == L"2 + 2 + 3");

  overlay.status = feathercast::app::StatusMessage{
      feathercast::app::StatusSeverity::Error, L"Previous error"};
  feathercast::ui::OverlayController::SetQuery(overlay, L"terminal");
  assert(overlay.query == L"terminal" && overlay.caret == 8);
  assert(!overlay.status);
  feathercast::ui::OverlayController::MoveCaret(overlay, 4, true);
  assert(overlay.selectionAnchor && *overlay.selectionAnchor == 8);
  feathercast::ui::OverlayController::InsertText(overlay, L"\U0001F600");
  assert(overlay.query == L"term\U0001F600");
  assert(!overlay.selectionAnchor && overlay.selected == 0 &&
         overlay.scroll == 0);
  feathercast::ui::OverlayController::SetQuery(overlay, L"terminal");
  feathercast::ui::OverlayController::Select(overlay, 99, 3);
  assert(overlay.selected == 2);
  feathercast::ui::OverlayController::SetScroll(overlay, 90, 50);
  assert(overlay.scroll == 50);
  feathercast::app::DisplayItem actionTarget;
  {
    auto& app = actionTarget.MutableApp();
    app.id = L"terminal";
    app.name = L"Terminal";
  }
  feathercast::ui::OverlayController::EnterAction(
      overlay, actionTarget, L"app:terminal");
  assert(overlay.actionMode && overlay.actionTarget.App().id == L"terminal");
  feathercast::ui::OverlayController::RestoreNavigation(overlay);
  assert(!overlay.actionMode && overlay.selected == 2 && overlay.scroll == 50);

  feathercast::app::DisplayItem commandTarget;
  {
    auto& cmd = commandTarget.MutableCommand();
    cmd.command = feathercast::app::CommandKind::VolumeUp;
    cmd.stableId = L"volume-up";
    cmd.name = L"Volume up";
  }
  feathercast::ui::OverlayController::EnterAction(
      overlay, commandTarget, L"command:volume-up");
  assert(overlay.actionMode && overlay.actionTarget.IsCommand() &&
         overlay.actionTarget.InvocationKey() == L"command:volume-up");
  feathercast::ui::OverlayController::RestoreNavigation(overlay);
  assert(!overlay.actionMode && overlay.selected == 2 && overlay.scroll == 50);

  feathercast::ui::OverlayController::EnterBrowse(
      overlay, feathercast::app::BrowseView::Capabilities, L"cmd:guide");
  assert(overlay.browseView == feathercast::app::BrowseView::Capabilities);
  feathercast::ui::OverlayController::SetQuery(overlay, L"calculator");
  feathercast::ui::OverlayController::EnterBrowse(
      overlay, feathercast::app::BrowseView::Emoji, L"capability:emoji");
  assert(overlay.browseView == feathercast::app::BrowseView::Emoji);
  assert(overlay.navigationStack.size() == 2);
  feathercast::ui::OverlayController::RestoreNavigation(overlay);
  assert(overlay.browseView == feathercast::app::BrowseView::Capabilities);
  assert(overlay.query == L"calculator");
  assert(overlay.pendingNavigationRestore);
  assert(overlay.pendingNavigationRestore->selectedKey ==
         L"capability:emoji");
  feathercast::ui::OverlayController::RestoreNavigation(overlay);
  assert(overlay.browseView == feathercast::app::BrowseView::None);
  assert(overlay.query == L"terminal");

  feathercast::app::ConfirmationDialog confirmation;
  confirmation.title = L"Confirm";
  feathercast::ui::OverlayController::ShowConfirmation(
      overlay, std::move(confirmation));
  assert(overlay.confirmation && overlay.confirmationFocus == 0);
  feathercast::ui::OverlayController::CloseConfirmation(overlay);
  assert(!overlay.confirmation);

  feathercast::ui::SettingsState settings;
  feathercast::ui::SettingsController::SelectCategory(
      settings, feathercast::app::SettingsCategory::Privacy);
  assert(settings.category == feathercast::app::SettingsCategory::Privacy);
  feathercast::ui::SettingsController::MoveFocus(settings, 5, 3);
  assert(settings.focusIndex == 2);
  feathercast::ui::SettingsController::CycleFocus(settings, 1, 3);
  assert(settings.focusIndex == 0);
  feathercast::ui::SettingsController::CycleFocus(settings, -1, 3);
  assert(settings.focusIndex == 2);
  feathercast::ui::SettingsController::BeginShortcutRecording(settings);
  assert(settings.recordingShortcut && settings.pendingShortcut.empty());
  feathercast::ui::SettingsController::SetPendingShortcut(settings,
                                                           L"Ctrl+Space");
  assert(!settings.recordingShortcut &&
         settings.pendingShortcut == L"Ctrl+Space");
  feathercast::ui::SettingsController::CancelShortcutRecording(settings);
  assert(settings.pendingShortcut.empty());
  assert(feathercast::ui::SettingsController::Deactivate(settings) == 0);
  settings.recordingCaptureShortcut = 2;
  feathercast::ui::SettingsController::BeginShortcutRecording(settings);
  assert(feathercast::ui::HasEffect(
      feathercast::ui::SettingsController::Deactivate(settings),
      feathercast::ui::UiEffect::Invalidate));
  assert(!settings.recordingShortcut &&
         settings.recordingCaptureShortcut == -1);

  feathercast::ui::OverlayState history;
  // Multi-character inserts (pastes) are separate undo steps.
  for (int index = 0; index < 40; ++index) {
    feathercast::ui::OverlayController::InsertText(history, L"xy");
  }
  assert(history.query.size() == 80 && history.queryUndo.size() == 32);
  history.imeComposition = L"pending";
  for (int index = 0; index < 32; ++index) {
    const auto effects =
        feathercast::ui::OverlayController::UndoQueryEdit(history);
    assert(feathercast::ui::HasEffect(
        effects, feathercast::ui::UiEffect::RequestSearch));
  }
  assert(history.query.size() == 16 && history.imeComposition.empty());
  feathercast::ui::OverlayController::RedoQueryEdit(history);
  assert(history.query.size() == 18);

  // Typed characters coalesce per word, so one undo removes a word, not a
  // letter; deleting coalesces the same way and a caret move splits steps.
  feathercast::ui::OverlayState typed;
  for (const wchar_t ch : std::wstring(L"hello world")) {
    feathercast::ui::OverlayController::InsertText(typed, std::wstring(1, ch));
  }
  assert(typed.queryUndo.size() == 2);
  feathercast::ui::OverlayController::UndoQueryEdit(typed);
  assert(typed.query == L"hello ");
  feathercast::ui::OverlayController::RedoQueryEdit(typed);
  assert(typed.query == L"hello world");
  for (int index = 0; index < 3; ++index) {
    feathercast::ui::OverlayController::RecordUserEdit(
        typed, feathercast::ui::QueryEditKind::Deleting);
    feathercast::text_edit::ErasePrevious(typed.query, typed.caret);
    feathercast::ui::OverlayController::EndUserEdit(typed);
  }
  assert(typed.query == L"hello wo" && typed.queryUndo.size() == 3);
  feathercast::ui::OverlayController::MoveCaret(typed, 0, false);
  feathercast::ui::OverlayController::InsertText(typed, L"x");
  feathercast::ui::OverlayController::MoveCaret(typed, typed.query.size(), false);
  feathercast::ui::OverlayController::InsertText(typed, L"y");
  assert(typed.query == L"xhello woy" && typed.queryUndo.size() == 5);
  feathercast::ui::OverlayController::UndoQueryEdit(typed);
  feathercast::ui::OverlayController::UndoQueryEdit(typed);
  feathercast::ui::OverlayController::UndoQueryEdit(typed);
  assert(typed.query == L"hello world");

  // Pasting into the single-line query never inserts line breaks or tabs.
  assert(feathercast::text_edit::SingleLine(L"first line\r\n") == L"first line");
  assert(feathercast::text_edit::SingleLine(L"a\r\n\r\nb\tc") == L"a b c");
  assert(feathercast::text_edit::SingleLine(L"  keep  inner  ") == L"keep  inner");
  assert(feathercast::text_edit::SingleLine(L"x \n y") == L"x y");
  assert(feathercast::text_edit::SingleLine(L"p\u2029q") == L"p q");
  assert(feathercast::text_edit::SingleLine(L"\r\n\t").empty());
  // Double-click selects the word (or the run of spaces) under the caret.
  {
    using feathercast::text_edit::WordAt;
    using Range = std::pair<size_t, size_t>;
    const std::wstring words = L"open  vs code";
    assert(WordAt(words, 0) == Range(0, 4));
    assert(WordAt(words, 2) == Range(0, 4));
    assert(WordAt(words, 4) == Range(4, 6));
    assert(WordAt(words, 6) == Range(6, 8));
    assert(WordAt(words, words.size()) == Range(9, 13));
    assert(WordAt(L"", 0) == Range(0, 0));
    const std::wstring emoji = L"a \U0001F600b";
    assert(WordAt(emoji, 3) == Range(2, 5));
  }
  feathercast::ui::OverlayController::InsertText(history, L"new");
  assert(!feathercast::ui::OverlayController::CanRedoQueryEdit(history));
  const auto programmedHistorySize = history.queryUndo.size();
  feathercast::ui::OverlayController::SetQuery(history, L"programmatic");
  assert(history.queryUndo.size() == programmedHistorySize);

  const auto discoverEmpty = feathercast::capabilities::EmptyStateDisplay(
      feathercast::capabilities::EmptyStateAction::Discover);
  assert(discoverEmpty.IsCapability() &&
         discoverEmpty.Capability().action.kind ==
             feathercast::app::CapabilityActionKind::OpenBrowse);
  const auto privacyEmpty = feathercast::capabilities::EmptyStateDisplay(
      feathercast::capabilities::EmptyStateAction::FilesPrivacy);
  assert(privacyEmpty.Capability().action.kind ==
             feathercast::app::CapabilityActionKind::OpenSettings &&
         privacyEmpty.Capability().action.settingsCategory ==
             feathercast::app::SettingsCategory::Privacy);
  const auto moreToolsEmpty = feathercast::capabilities::EmptyStateDisplay(
      feathercast::capabilities::EmptyStateAction::MoreTools);
  assert(moreToolsEmpty.IsCapability() &&
         moreToolsEmpty.Capability().stableId == L"empty:more-tools" &&
         moreToolsEmpty.Capability().action.kind ==
             feathercast::app::CapabilityActionKind::OpenBrowse &&
         moreToolsEmpty.Capability().action.browseView ==
             feathercast::app::BrowseView::Capabilities);

  using feathercast::window_activation::ExistingInstanceResult;
  HWND fakeWindow = reinterpret_cast<HWND>(static_cast<std::uintptr_t>(1));
  unsigned observedTimeout = 0;
  feathercast::window_activation::ExistingInstanceAdapter instanceAdapter{
      [&] { return fakeWindow; }, [](HWND) { return true; },
      [&](HWND, unsigned timeout) {
        observedTimeout = timeout;
        return true;
      }};
  assert(feathercast::window_activation::ActivateExisting(instanceAdapter,
                                                           5000) ==
         ExistingInstanceResult::Activated);
  assert(observedTimeout == 1000);
  instanceAdapter.validWindow = [](HWND) { return false; };
  assert(feathercast::window_activation::ActivateExisting(instanceAdapter) ==
         ExistingInstanceResult::StaleWindow);
  instanceAdapter.findWindow = [] { return static_cast<HWND>(nullptr); };
  assert(feathercast::window_activation::ActivateExisting(instanceAdapter) ==
         ExistingInstanceResult::NotFound);

  HWND foreground = nullptr;
  bool attached = false;
  feathercast::window_activation::FocusAdapter focusAdapter{
      [](HWND) { return true; }, [](HWND) { return true; }, [](HWND) {},
      [&] { return foreground; }, [](HWND) { return DWORD{2}; },
      [] { return DWORD{1}; },
      [&](DWORD, DWORD, bool enable) {
        attached = enable;
        return true;
      },
      [](HWND) {},
      [&](HWND target) {
        if (attached) foreground = target;
        return attached;
      }};
  assert(feathercast::window_activation::FocusVerified(fakeWindow,
                                                        focusAdapter));
  focusAdapter.validWindow = [](HWND) { return false; };
  assert(!feathercast::window_activation::FocusVerified(fakeWindow,
                                                         focusAdapter));

  using namespace feathercast::accessibility_projection;
  static_assert(SearchChild() == 1 && StatusChild() == 2);
  static_assert(SettingsChild() == 3);
  static_assert(ResultChild(0) == 4 && PreviewChild(4) == 8);
  const auto loadingStatus =
      ProjectLiveStatus(false, true, L"", false, false, std::nullopt);
  assert(loadingStatus.visible && loadingStatus.kind == LiveStatusKind::Loading &&
         loadingStatus.value == L"Searching...");
  const auto emptyStatus =
      ProjectLiveStatus(false, false, L"No results", false, false, std::nullopt);
  assert(emptyStatus.visible && emptyStatus.kind == LiveStatusKind::Empty);
  const auto errorStatus = ProjectLiveStatus(
      false, false, L"", false, false,
      feathercast::app::StatusMessage{
          feathercast::app::StatusSeverity::Error, L"Failed"});
  assert(errorStatus.visible && errorStatus.alert &&
         errorStatus.kind == LiveStatusKind::Error);
  const auto previewStatus =
      ProjectLiveStatus(false, false, L"", true, true, std::nullopt);
  assert(previewStatus.kind == LiveStatusKind::Preview &&
         previewStatus.value == L"Preview ready");

  {
    // Caret moves and length clipping never split a surrogate pair.
    using feathercast::ui::OverlayController;
    feathercast::ui::OverlayState emoji;
    OverlayController::SetQuery(emoji, L"a\U0001F600b");
    OverlayController::MoveCaret(emoji, 2, false);
    assert(emoji.caret == 1);
    OverlayController::MoveCaret(emoji, 2, true);
    assert(emoji.caret == 1 && emoji.selectionAnchor &&
           *emoji.selectionAnchor == 1);
    OverlayController::MoveCaret(emoji, 99, true);
    assert(emoji.caret == emoji.query.size() && *emoji.selectionAnchor == 1);
    emoji.caret = 2;
    emoji.selectionAnchor = 2;
    OverlayController::ClampCaret(emoji);
    assert(emoji.caret == 1 && *emoji.selectionAnchor == 1);

    feathercast::ui::OverlayState clipped;
    OverlayController::SetQuery(clipped, L"abc");
    OverlayController::InsertText(clipped, L"x\U0001F600", 5);
    assert(clipped.query == L"abcx" && clipped.caret == 4);
    OverlayController::InsertText(clipped, L"\U0001F600", 6);
    assert(clipped.query == L"abcx\U0001F600" && clipped.caret == 6);
  }

  {
    // A font family list resolves to its first installed family, otherwise
    // to Segoe UI; unknown names must not be passed through.
    using namespace feathercast::theme;
    const auto names = FontFamilyCandidates(L" A ,, B,C  ,");
    assert(names.size() == 3 && names[0] == L"A" && names[1] == L"B" &&
           names[2] == L"C");
    assert(FontFamilyCandidates(L"").empty());
    const auto installed = [](const std::wstring& family) {
      return family == L"B" || family == L"C";
    };
    assert(ResolveFontFamily(L"A, B, C", installed) == L"B");
    assert(ResolveFontFamily(L"A, X", installed) == L"Segoe UI");
    assert(ResolveFontFamily(L"", installed) == L"Segoe UI");
    assert(feathercast::ui::ResolveInstalledFontFamily(
               L"No Such Family 9F2A, Segoe UI") == L"Segoe UI");
    assert(feathercast::ui::ResolveInstalledFontFamily(
               L"No Such Family 9F2A") == L"Segoe UI");
    assert(feathercast::ui::ResolveInstalledFontFamily(L"") == L"Segoe UI");
  }
  {
    // Settings show shortcuts with Windows key names and name the owner of a
    // conflicting chord; counts get thousands separators.
    using namespace feathercast::settings_ui;
    assert(ShortcutDisplayLabel(L"Control+Shift+Space") == L"Ctrl+Shift+Space");
    assert(ShortcutDisplayLabel(L"Super+Return") == L"Win+Enter");
    assert(ShortcutDisplayLabel(L"Super") == L"Win");
    assert(ShortcutDisplayLabel(L"Alt+PageDown") == L"Alt+Page Down");
    assert(ShortcutDisplayLabel(L"Print Screen") == L"Print Screen");
    assert(ShortcutDisplayLabel(L"Control++") == L"Ctrl++");
    assert(ShortcutDisplayLabel(L"") == L"Not set");
    assert(ShortcutDisplayLabel(L" none ") == L"Not set");
    assert(!ShortcutAssigned(L"NONE") && ShortcutAssigned(L"Alt+F1"));

    assert(RecordingPreviewLabel(false, false, false, false) ==
           std::wstring(L"Press keys") + kEllipsis);
    assert(RecordingPreviewLabel(true, false, true, false) ==
           std::wstring(L"Ctrl+Shift+") + kEllipsis);
    assert(RecordingPreviewLabel(true, true, true, true) ==
           std::wstring(L"Ctrl+Alt+Shift+Win+") + kEllipsis);

    const std::vector<ShortcutAssignment> assignments = {
        {L"Open FeatherCast", L"none"},
        {L"Region screenshot", L"Control+Shift+S"},
        {L"Lock screen", L""},
    };
    // The recorder exposes held modifiers so the preview can follow them.
    feathercast::shortcut::ShortcutRecorder recorder;
    recorder.Handle(VK_LCONTROL, true, false);
    recorder.Handle(VK_RSHIFT, true, false);
    {
      const auto& held = recorder.HeldModifiers();
      assert(held.ctrl && held.shift && !held.alt && !held.win);
      assert(RecordingPreviewLabel(held.ctrl, held.alt, held.shift, held.win) ==
             std::wstring(L"Ctrl+Shift+") + kEllipsis);
    }
    assert(recorder.Handle('K', true, false).shortcut == L"Control+Shift+K");
    assert(!recorder.HeldModifiers().ctrl && !recorder.HeldModifiers().shift);

    assert(ShortcutConflictOwner(L"control+shift+s", assignments) ==
           std::optional<std::wstring>(L"Region screenshot"));
    // Modifier and key synonyms must be recognized as conflicts.
    assert(ShortcutConflictOwner(L"Ctrl+Shift+S", assignments) ==
           std::optional<std::wstring>(L"Region screenshot"));
    const std::vector<ShortcutAssignment> synonymAssignments = {
        {L"Open FeatherCast", L"Ctrl+Space"},
        {L"Region screenshot", L"Win+Shift+S"},
        {L"Submit", L"Super+Return"},
        {L"Scroll", L"Alt+PageDown"},
    };
    assert(ShortcutConflictOwner(L"Control+Space", synonymAssignments) ==
           std::optional<std::wstring>(L"Open FeatherCast"));
    assert(ShortcutConflictOwner(L"Super+Shift+S", synonymAssignments) ==
           std::optional<std::wstring>(L"Region screenshot"));
    assert(ShortcutConflictOwner(L"Win+Enter", synonymAssignments) ==
           std::optional<std::wstring>(L"Submit"));
    assert(ShortcutConflictOwner(L"Alt+Page Down", synonymAssignments) ==
           std::optional<std::wstring>(L"Scroll"));
    assert(!ShortcutConflictOwner(L"Control+Shift+T", assignments));
    assert(!ShortcutConflictOwner(L"none", assignments));
    assert(!ShortcutConflictOwner(L"", assignments));
    assert(ShortcutConflictMessage(L"Control+Shift+S", L"Region screenshot") ==
           L"Ctrl+Shift+S is already used by Region screenshot. Pick another "
           L"shortcut or clear that one first.");

    // Settings catalog prepared search cache frees cleanly on idle and rebuilds
    // identically on the next query.
    const auto beforeFree = feathercast::settings_catalog::Search(L"animation");
    assert(!beforeFree.empty());
    feathercast::settings_catalog::FreeSettingsCatalogMemory();
    const auto afterFree = feathercast::settings_catalog::Search(L"animation");
    assert(afterFree == beforeFree);
    feathercast::settings_catalog::FreeSettingsCatalogMemory();

    assert(FormatCount(0) == L"0");
    assert(FormatCount(999) == L"999");
    assert(FormatCount(1000) == L"1,000");
    assert(FormatCount(12345) == L"12,345");
    assert(FormatCount(1234567) == L"1,234,567");
    assert(CountLabel(1, L"app", L"apps") == L"1 app");
    assert(CountLabel(0, L"app", L"apps") == L"0 apps");
    assert(CountLabel(25000, L"entry", L"entries") == L"25,000 entries");

    // 1px hairlines land on a single device pixel at fractional scales.
    assert(SnapToDevicePixel(10.3f, 1.0f) == 10.0f);
    assert(std::abs(SnapToDevicePixel(10.3f, 1.5f) * 1.5f -
                    std::round(10.3f * 1.5f)) < 0.001f);
    assert(SnapHairlineCenter(10.0f, 1.0f) == 10.5f);
    const float center = SnapHairlineCenter(33.0f, 1.25f) * 1.25f;
    assert(std::abs(center - std::floor(center) - 0.5f) < 0.001f);
    assert(std::abs(HairlineWidth(1.5f) * 1.5f - 1.0f) < 0.001f);
    assert(HairlineWidth(0.0f) > 0.0f);
  }

  {
    // Screenshot rasterizer regression checks:
    // 1. 1D-scratch separable ApplyBlur matches an explicit 2D reference blur.
    using namespace feathercast::screenshot;
    Draft draft;
    draft.sourceBounds = {0, 0, 29, 23};
    draft.width = 29;
    draft.height = 23;
    draft.stride = draft.width * 4;
    draft.pixelScale = 1.0f;  // blur radius = 3
    auto pixels = std::make_shared<std::vector<std::uint8_t>>(
        static_cast<std::size_t>(draft.stride) * draft.height,
        std::uint8_t{255});
    for (std::uint32_t y = 0; y < draft.height; ++y) {
      for (std::uint32_t x = 0; x < draft.width; ++x) {
        auto* p = pixels->data() + static_cast<std::size_t>(y) * draft.stride +
                  static_cast<std::size_t>(x) * 4;
        p[0] = static_cast<std::uint8_t>((x * 19 + y * 7) % 256);
        p[1] = static_cast<std::uint8_t>((x * 5 + y * 23) % 256);
        p[2] = static_cast<std::uint8_t>((x * 11 + y * 13 + 37) % 256);
        p[3] = 255;
      }
    }
    draft.pixels = pixels;

    Annotation blur;
    blur.tool = Tool::Blur;
    blur.bounds = {4, 3, 25, 20};
    const auto rendered = Render(draft, draft.sourceBounds, {blur});
    assert(rendered && rendered->Valid());

    // Reference two-pass box blur (radius = 3) over [4, 25) x [3, 20).
    constexpr int left = 4, top = 3, right = 25, bottom = 20, radius = 3;
    const int rw = right - left;
    const int rh = bottom - top;
    std::vector<std::uint8_t> horiz(static_cast<std::size_t>(rw) * rh * 4,
                                    std::uint8_t{255});
    for (int y = 0; y < rh; ++y) {
      for (int x = 0; x < rw; ++x) {
        std::uint32_t sum[3]{};
        std::uint32_t count = 0;
        for (int dx = std::max(0, x - radius); dx <= std::min(rw - 1, x + radius); ++dx) {
          const auto* src = pixels->data() +
                            static_cast<std::size_t>(top + y) * draft.stride +
                            static_cast<std::size_t>(left + dx) * 4;
          for (int c = 0; c < 3; ++c) sum[c] += src[c];
          ++count;
        }
        auto* dst = horiz.data() + (static_cast<std::size_t>(y) * rw + x) * 4;
        for (int c = 0; c < 3; ++c) {
          dst[c] = static_cast<std::uint8_t>((sum[c] + count / 2) / count);
        }
      }
    }
    for (int y = 0; y < rh; ++y) {
      for (int x = 0; x < rw; ++x) {
        std::uint32_t sum[3]{};
        std::uint32_t count = 0;
        for (int dy = std::max(0, y - radius); dy <= std::min(rh - 1, y + radius); ++dy) {
          const auto* src = horiz.data() + (static_cast<std::size_t>(dy) * rw + x) * 4;
          for (int c = 0; c < 3; ++c) sum[c] += src[c];
          ++count;
        }
        const auto* actual = rendered->pixels.data() +
                             static_cast<std::size_t>(top + y) * rendered->stride +
                             static_cast<std::size_t>(left + x) * 4;
        for (int c = 0; c < 3; ++c) {
          const auto expected = static_cast<std::uint8_t>((sum[c] + count / 2) / count);
          assert(actual[c] == expected);
        }
        assert(actual[3] == 255);
      }
    }

    // 2. Cropped text annotations must stay anchored in draft space without
    // shifting inward or re-wrapping when clipped on left, top, or right.
    Draft textDraft;
    textDraft.sourceBounds = {0, 0, 240, 120};
    textDraft.width = 240;
    textDraft.height = 120;
    textDraft.stride = textDraft.width * 4;
    auto bgPixels = std::make_shared<std::vector<std::uint8_t>>(
        static_cast<std::size_t>(textDraft.stride) * textDraft.height,
        std::uint8_t{30});
    for (std::size_t i = 3; i < bgPixels->size(); i += 4) (*bgPixels)[i] = 255;
    textDraft.pixels = bgPixels;

    Annotation textAnn;
    textAnn.tool = Tool::Text;
    textAnn.bounds = {20, 20, 220, 100};
    textAnn.text = L"Alpha Beta Gamma Delta";
    textAnn.color = {255, 255, 255, 255};
    textAnn.fontSize = 24;
    textAnn.fontFamily = L"Segoe UI";

    const auto fullText = Render(textDraft, textDraft.sourceBounds, {textAnn});
    assert(fullText && fullText->Valid());

    const Rect topLeftCrop{52, 30, 240, 120};
    const auto clippedTopLeft = Render(textDraft, topLeftCrop, {textAnn});
    assert(clippedTopLeft && clippedTopLeft->Valid());
    bool sawGlyphPixel = false;
    for (int y = 2; y < 60; ++y) {
      for (int x = 2; x < 160; ++x) {
        const auto* a = clippedTopLeft->pixels.data() +
                        static_cast<std::size_t>(y) * clippedTopLeft->stride +
                        static_cast<std::size_t>(x) * 4;
        const auto* b = fullText->pixels.data() +
                        static_cast<std::size_t>(y + topLeftCrop.top) * fullText->stride +
                        static_cast<std::size_t>(x + topLeftCrop.left) * 4;
        assert(a[0] == b[0] && a[1] == b[1] && a[2] == b[2] && a[3] == 255);
        if (a[0] != 30 || a[1] != 30 || a[2] != 30) sawGlyphPixel = true;
      }
    }
    assert(sawGlyphPixel);

    const Rect rightCrop{0, 0, 128, 120};
    const auto clippedRight = Render(textDraft, rightCrop, {textAnn});
    assert(clippedRight && clippedRight->Valid());
    for (int y = 22; y < 96; ++y) {
      for (int x = 24; x < 124; ++x) {
        const auto* a = clippedRight->pixels.data() +
                        static_cast<std::size_t>(y) * clippedRight->stride +
                        static_cast<std::size_t>(x) * 4;
        const auto* b = fullText->pixels.data() +
                        static_cast<std::size_t>(y) * fullText->stride +
                        static_cast<std::size_t>(x) * 4;
        assert(a[0] == b[0] && a[1] == b[1] && a[2] == b[2] && a[3] == 255);
      }
    }

    // 3. DrawLine with >46,340 px span must not overflow 32-bit int.
    Draft lineDraft;
    lineDraft.sourceBounds = {0, 0, 20, 20};
    lineDraft.width = 20;
    lineDraft.height = 20;
    lineDraft.stride = lineDraft.width * 4;
    auto black = std::make_shared<std::vector<std::uint8_t>>(
        static_cast<std::size_t>(lineDraft.stride) * lineDraft.height,
        std::uint8_t{0});
    for (std::size_t i = 3; i < black->size(); i += 4) (*black)[i] = 255;
    lineDraft.pixels = black;

    Annotation wideLine;
    wideLine.tool = Tool::Line;
    wideLine.points = {{-100000, 10}, {100000, 10}};
    wideLine.color = {255, 0, 0, 255};
    wideLine.strokeWidth = 2;
    const auto lineRendered = Render(lineDraft, lineDraft.sourceBounds, {wideLine});
    assert(lineRendered && lineRendered->Valid());
    for (int x = 0; x < 20; ++x) {
      const auto* p = lineRendered->pixels.data() +
                      static_cast<std::size_t>(10) * lineRendered->stride +
                      static_cast<std::size_t>(x) * 4;
      assert(p[0] == 0 && p[1] == 0 && p[2] == 255 && p[3] == 255);
    }
  }
  return 0;
}
