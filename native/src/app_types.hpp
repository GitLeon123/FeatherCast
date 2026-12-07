#pragma once

#include "core.hpp"
#include "clock_utilities.hpp"
#include "extension_protocol.hpp"
#include "run_command.hpp"
#include "settings.hpp"
#include "search_scope.hpp"
#include "snippets.hpp"
#include "symbols.hpp"
#include "timers.hpp"

#include <windows.h>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <variant>
#include <vector>

namespace feathercast::app {

enum class View {
  Search,
  Settings,
};

enum class SettingsCategory {
  Shortcut,
  General,
  Results,
  Library,
  Privacy,
  Extensions,
  Appearance,
  Maintenance,
};

enum class LaunchType : unsigned char {
  Shortcut,
  Exe,
  AppsFolder,
  Shell,
};

enum class HitType {
  Result,
  Gear,
  ConfirmCancel,
  ConfirmAction,
  Back,
  CloseSettings,
  SettingsFilter,
  SettingsShortcutCategory,
  SettingsGeneralCategory,
  SettingsResultsCategory,
  SettingsLibraryCategory,
  SettingsPrivacyCategory,
  SettingsExtensionsCategory,
  SettingsAppearanceCategory,
  SettingsMaintenanceCategory,
  RecordShortcut,
  SaveShortcut,
  ClearShortcut,
  RecordScreenshotFullscreenShortcut,
  ClearScreenshotFullscreenShortcut,
  RecordScreenshotRegionShortcut,
  ClearScreenshotRegionShortcut,
  RecordFullscreenShortcut,
  ClearFullscreenShortcut,
  RecordRegionShortcut,
  ClearRegionShortcut,
  CompactToggle,
  AutoFitResultHeightToggle,
  AnimationLevel,
  AccentToggle,
  AccentColor,
  TextSizeDown,
  TextSizeUp,
  StartupToggle,
  UpdateChecksToggle,
  ShowWindowsToggle,
  ShowStoreAppsToggle,
  SearchLearningToggle,
  WebSearchFallbackToggle,
  WebSearchEngineDown,
  WebSearchEngineUp,
  ClipboardHistoryToggle,
  ClipboardLimitDown,
  ClipboardLimitUp,
  FileIndexToggle,
  FileContentIndexToggle,
  FileIndexLimitDown,
  FileIndexLimitUp,
  AddFileRoot,
  RemoveFileRoot,
  ClearFileRoots,
  RebuildFileIndex,
  DiagnosticsToggle,
  ClearClipboardData,
  ClearFileIndexData,
  OpenLocalDataFolder,
  ReloadExtensions,
  OpenPluginsFolder,
  ClearRecents,
  ClearIconCache,
  CheckUpdates,
  OverlayWidthDown,
  OverlayWidthUp,
  MaxResultsDown,
  MaxResultsUp,
  ManageSnippets,
  ManageQuicklinks,
  ManageCommandAliases,
  ClipboardRetentionDaysDown,
  ClipboardRetentionDaysUp,
  AddClipboardExcludedApp,
  RemoveClipboardExcludedApp,
  AddFileIndexPattern,
  RemoveFileIndexPattern,
  PhoneLinkToggle,
  OpenPhoneWindow,
  CurrencyRatesToggle,
  ManageCommandShortcuts,
  ResetAllSettings,
  DismissSettingsStatus,
};

enum class CommandKind {
  Settings,
  Quit,
  Restart,
  RefreshApps,
  ClearIconCache,
  ClearRecents,
  OpenDataFolder,
  OpenLocalDataFolder,
  ReloadExtensions,
  LockPC,
  SleepPC,
  MuteAudio,
  ShutDown,
  RestartPC,
  EmptyRecycleBin,
  ClearClipboardHistory,
  OpenSnippetsFile,
  ReloadSnippets,
  OpenThemeFile,
  ReloadTheme,
  CheckForUpdates,
  ClipboardHistory,
  EmojiPicker,
  Games,
  DiscoverFeatherCast,
  VolumeControl,
  VolumeUp,
  VolumeDown,
  MediaPlayPause,
  MediaNext,
  MediaPrevious,
  ShowDesktop,
  GenerateUuid,
  ScreenshotFullscreen,
  ScreenshotRegion,
  RecordFullscreen,
  RecordRegion,
  Timers,
  OpenPhone,
  PhoneNotifications,
  PhonePhotos,
  PhoneClipboard,
  FindMyPhone,
  PhoneMedia,
  PhoneMessages,
  PhoneFiles,
  SendFileToPhone,
  CancelPhoneTransfers,
  ManageAutomation,
  PhoneScreen,
  HiddenApps,
  Hibernate,
  KeepAwake,
};

struct ConfirmationDialog {
  CommandKind command = CommandKind::ShutDown;
  std::wstring title;
  std::wstring message;
  std::wstring actionLabel;
};

enum class StatusSeverity {
  Info,
  Progress,
  Success,
  Error,
};

struct StatusMessage {
  StatusSeverity severity = StatusSeverity::Info;
  std::wstring text;
};

enum class StorageOperationKind {
  ClearClipboard,
  ClearFileIndex,
};

struct StorageOperationResult {
  StorageOperationKind kind = StorageOperationKind::ClearClipboard;
  bool succeeded = false;
  std::wstring error;
};

enum class BrowseView {
  None,
  Clipboard,
  Emoji,
  Games,
  Capabilities,
  Timers,
  PhoneNotifications,
  PhonePhotos,
  PhoneClipboard,
  PhoneMedia,
  PhoneMessages,
  PhoneThread,   // one SMS conversation; the search box is the reply draft
  PhoneFiles,
  PhoneCompose,  // the search box is a reply draft (notification or SMS)
};

inline bool IsPhoneBrowseView(BrowseView view) {
  return view == BrowseView::PhoneNotifications ||
         view == BrowseView::PhonePhotos ||
         view == BrowseView::PhoneClipboard ||
         view == BrowseView::PhoneMedia ||
         view == BrowseView::PhoneMessages ||
         view == BrowseView::PhoneThread ||
         view == BrowseView::PhoneFiles ||
         view == BrowseView::PhoneCompose;
}

// Views where the query is a message draft, so results are not filtered.
inline bool IsPhoneDraftView(BrowseView view) {
  return view == BrowseView::PhoneThread || view == BrowseView::PhoneCompose;
}

enum class CapabilityActionKind {
  SeedQuery,
  OpenBrowse,
  OpenSettings,
  RunCommand,
};

struct CapabilityAction {
  CapabilityActionKind kind = CapabilityActionKind::SeedQuery;
  std::wstring query;
  BrowseView browseView = BrowseView::None;
  SettingsCategory settingsCategory = SettingsCategory::General;
  CommandKind command = CommandKind::Settings;
};

struct CapabilityItem {
  std::wstring stableId;
  std::wstring category;
  std::wstring title;
  std::wstring summary;
  std::wstring example;
  CapabilityAction action;
};

enum class ActionKind {
  None,
  Open,
  RunAsAdmin,
  OpenLocation,
  CopyPath,
  Pin,
  Unpin,
  Hide,
  Unhide,
  Switch,
  Minimize,
  MaximizeRestore,
  CloseWindow,
  ArrangeWindow,
  MoveWindowLeftHalf,
  MoveWindowRightHalf,
  MoveWindowTopHalf,
  MoveWindowBottomHalf,
  MoveWindowLeftThird,
  MoveWindowCenterThird,
  MoveWindowRightThird,
  MoveWindowTopLeft,
  MoveWindowTopRight,
  MoveWindowBottomLeft,
  MoveWindowBottomRight,
  CenterWindow,
  MoveWindowPreviousDisplay,
  MoveWindowNextDisplay,
  EditAppAlias,
  EditAlias,
  PinInvocation,
  UnpinInvocation,
  ResetRanking,
  ConfigureCommandShortcut,
  Preview,
  CopyText,
  PasteText,
  PinClipboard,
  UnpinClipboard,
  DismissPhoneNotification,
  OpenPhonePhoto,
  SavePhonePhoto,
  PhoneNotificationAction,
  ReplyToPhoneNotification,
  SendToPhone,
  OpenPhoneFile,
  SavePhoneFile,
  DeleteClipboard,
  EndTask,
  ToggleAlwaysOnTop,
  CopyFile,
  ShowProperties,
  OpenWith,
  ManageHiddenApps,
};

struct RectF {
  float left = 0;
  float top = 0;
  float right = 0;
  float bottom = 0;
};

struct HitTarget {
  RectF rect;
  HitType type = HitType::Result;
  int index = -1;
  bool enabled = true;
};

struct PointerPress {
  HWND owner = nullptr;
  HitType type = HitType::Result;
  int index = -1;
  unsigned long long searchGeneration = 0;
  std::wstring targetKey;
  bool inside = false;
};

using Settings = feathercast::settings::Settings;

struct ShortcutInfo {
  std::wstring target;
  std::wstring args;
  std::wstring cwd;
  std::wstring iconPath;
  int iconIndex = 0;
  std::wstring appUserModelId;
};

struct AppEntry {
  std::wstring id;
  std::wstring name;
  std::wstring path;
  std::wstring source;
  std::wstring launchTarget;
  std::wstring targetPath;
  std::wstring args;
  std::wstring cwd;
  std::wstring appUserModelId;
  std::wstring iconKey;
  std::wstring gameProvider;
  std::vector<std::wstring> keywords;
  long long fileLastWriteTime = 0;
  long long fileSize = 0;
  long long fileIndexedAt = 0;
  LaunchType launchType = LaunchType::Shortcut;
  bool isGame = false;
  bool adminSupported = false;
  bool systemEssential = false;
  bool fileIsDirectory = false;
  bool fileContentMatch = false;
};

struct WindowEntry {
  DWORD pid = 0;
  HWND hwnd = nullptr;
  std::wstring name;
  std::wstring exe;
  std::wstring processName;
  std::wstring iconKey;
};

struct ClipboardEntry {
  std::wstring id;
  std::wstring text;
  std::wstring preview;
  long long capturedAt = 0;
  bool pinned = false;
};

enum class PhoneItemKind {
  Notification,
  Photo,
  Clip,
  Media,       // id: now, toggle, next, prev, vol-up, vol-down
  SmsThread,   // id: thread id, text: address
  SmsMessage,  // id: message id
  File,        // id: path on the phone
  Compose,     // the draft being written (PhoneCompose / PhoneThread)
  Call,        // id: reject or silence
};

// An item received from, or a control for, the linked phone.
struct PhoneItem {
  PhoneItemKind kind = PhoneItemKind::Notification;
  std::wstring id;  // notification key, photo id, clip serial, ...
  std::wstring title;
  std::wstring text;
  std::wstring appName;
  long long time = 0;  // Unix milliseconds
  bool hasImage = false;
  bool downloading = false;
  bool directory = false;  // File: a folder
  int actionIndex = -1;    // notification action for PhoneNotificationAction
  std::wstring imageKey;   // Media: key of the cover art
};

struct CurrencyRates {
  std::map<std::wstring, double> perUsd;
  long long fetchedAt = 0;
};

enum class UtilityKind {
  LocalTime,
  LocalDate,
  IsoWeek,
  UnixTime,
  Text,
  Color,
};

struct UtilityResult {
  UtilityKind kind = UtilityKind::LocalTime;
  std::wstring stableId;
  std::wstring title;
  // Copied on Enter. Empty for informational rows such as "Invalid JSON".
  std::wstring value;
  std::vector<std::wstring> keywords;
  // Subtitle shown instead of the value (text utilities, colors).
  std::wstring detail;
  // 0xRRGGBBAA color swatch drawn in place of the icon.
  std::optional<std::uint32_t> swatch;
};

struct TextActionPayload {
  std::wstring value;
};

struct AliasTarget {
  std::wstring stableId;
  std::wstring invocationKey;
  std::wstring currentAlias;
};

using ActionTarget =
    std::variant<std::monostate, AppEntry, WindowEntry, TextActionPayload,
                 ClipboardEntry, AliasTarget, PhoneItem>;

inline std::wstring PhoneKey(const PhoneItem& item) {
  switch (item.kind) {
    case PhoneItemKind::Notification: return L"phone:n:" + item.id;
    case PhoneItemKind::Photo: return L"phone:p:" + item.id;
    case PhoneItemKind::Clip: return L"phone:c:" + item.id;
    case PhoneItemKind::Media: return L"phone:m:" + item.id;
    case PhoneItemKind::SmsThread: return L"phone:t:" + item.id;
    case PhoneItemKind::SmsMessage: return L"phone:s:" + item.id;
    case PhoneItemKind::File: return L"phone:f:" + item.id;
    case PhoneItemKind::Compose: return L"phone:w:" + item.id;
    case PhoneItemKind::Call: return L"phone:k:" + item.id;
  }
  return L"phone:" + item.id;
}

// Value-semantic heap box used for rare/large ActionTarget payloads so
// ActionPayload does not inflate DisplayItem's variant footprint.
template <typename T>
class CopyableBox {
 public:
  CopyableBox() = default;
  explicit CopyableBox(T value)
      : ptr_(std::make_unique<T>(std::move(value))) {}
  CopyableBox(const CopyableBox& other)
      : ptr_(other.ptr_ ? std::make_unique<T>(*other.ptr_) : nullptr) {}
  CopyableBox& operator=(const CopyableBox& other) {
    if (this != &other) {
      ptr_ = other.ptr_ ? std::make_unique<T>(*other.ptr_) : nullptr;
    }
    return *this;
  }
  CopyableBox(CopyableBox&&) noexcept = default;
  CopyableBox& operator=(CopyableBox&&) noexcept = default;

  CopyableBox& operator=(T value) {
    if (ptr_) {
      *ptr_ = std::move(value);
    } else {
      ptr_ = std::make_unique<T>(std::move(value));
    }
    return *this;
  }

  [[nodiscard]] const T& Value() const noexcept {
    static const T kEmpty{};
    return ptr_ ? *ptr_ : kEmpty;
  }

  [[nodiscard]] T& MutableValue() {
    if (!ptr_) ptr_ = std::make_unique<T>();
    return *ptr_;
  }

  explicit operator bool() const noexcept { return ptr_ != nullptr; }

 private:
  std::unique_ptr<T> ptr_;
};

struct CommandPayload {
  CommandKind command = CommandKind::Settings;
  std::wstring stableId;
  std::wstring name;
  std::vector<std::wstring> keywords;
};

struct ActionPayload {
  ActionKind action = ActionKind::None;
  CopyableBox<ActionTarget> target;
  std::wstring name;
  std::vector<std::wstring> keywords;
};

struct CalculationPayload {
  bool isConversion = false;
  std::wstring expression;
  std::wstring result;
  std::vector<std::wstring> keywords;
};

struct WebSearchPayload {
  std::wstring url;
  std::wstring label;
};

struct ExtensionPayload {
  feathercast::extensions::QueryResultItem item;
  std::vector<std::wstring> keywords;
};

struct SnippetPayload {
  feathercast::snippets::Snippet snippet;
  std::vector<std::wstring> keywords;
};

struct ClipboardPayload {
  ClipboardEntry entry;
  std::vector<std::wstring> keywords;
};

struct RunCommandPayload {
  feathercast::run_command::Command command;
  std::vector<std::wstring> keywords;
};

struct SymbolPayload {
  feathercast::symbols::Symbol symbol;
  std::vector<std::wstring> keywords;
};

struct TimerPayload {
  feathercast::timers::Request request;
  std::wstring name;
  std::vector<std::wstring> keywords;
};

struct SettingPayload {
  std::wstring settingId;
  std::wstring name;
  std::vector<std::wstring> keywords;
};

struct SectionExpanderPayload {
  std::wstring sectionTitle;
  std::size_t hiddenResultCount = 0;
};

using DisplayPayload = std::variant<
    AppEntry, WindowEntry, CommandPayload, ActionPayload, CalculationPayload,
    WebSearchPayload, ExtensionPayload, SnippetPayload, ClipboardPayload,
    RunCommandPayload, SymbolPayload, CapabilityItem, PhoneItem, UtilityResult,
    TimerPayload, SettingPayload, SectionExpanderPayload>;

struct DisplayItem {
  DisplayPayload payload;
  std::wstring commandDetail;

  [[nodiscard]] bool IsApp() const noexcept {
    return std::holds_alternative<AppEntry>(payload);
  }
  [[nodiscard]] bool IsWindow() const noexcept {
    return std::holds_alternative<WindowEntry>(payload);
  }
  [[nodiscard]] bool IsCommand() const noexcept {
    return std::holds_alternative<CommandPayload>(payload);
  }
  [[nodiscard]] bool IsAction() const noexcept {
    return std::holds_alternative<ActionPayload>(payload);
  }
  [[nodiscard]] bool IsCalculator() const noexcept {
    const auto* calc = std::get_if<CalculationPayload>(&payload);
    return calc && !calc->isConversion;
  }
  [[nodiscard]] bool IsConversion() const noexcept {
    const auto* calc = std::get_if<CalculationPayload>(&payload);
    return calc && calc->isConversion;
  }
  [[nodiscard]] bool IsWebSearch() const noexcept {
    return std::holds_alternative<WebSearchPayload>(payload);
  }
  [[nodiscard]] bool IsExtension() const noexcept {
    return std::holds_alternative<ExtensionPayload>(payload);
  }
  [[nodiscard]] bool IsSnippet() const noexcept {
    return std::holds_alternative<SnippetPayload>(payload);
  }
  [[nodiscard]] bool IsClipboard() const noexcept {
    return std::holds_alternative<ClipboardPayload>(payload);
  }
  [[nodiscard]] bool IsRunCommand() const noexcept {
    return std::holds_alternative<RunCommandPayload>(payload);
  }
  [[nodiscard]] bool IsSymbol() const noexcept {
    return std::holds_alternative<SymbolPayload>(payload);
  }
  [[nodiscard]] bool IsCapability() const noexcept {
    return std::holds_alternative<CapabilityItem>(payload);
  }
  [[nodiscard]] bool IsSectionExpander() const noexcept {
    return std::holds_alternative<SectionExpanderPayload>(payload);
  }
  [[nodiscard]] bool IsPhone() const noexcept {
    return std::holds_alternative<PhoneItem>(payload);
  }
  [[nodiscard]] bool HasUtility() const noexcept {
    return std::holds_alternative<UtilityResult>(payload);
  }
  [[nodiscard]] bool HasTimer() const noexcept {
    return std::holds_alternative<TimerPayload>(payload);
  }
  [[nodiscard]] bool HasSetting() const noexcept {
    const auto* setting = std::get_if<SettingPayload>(&payload);
    return setting && !setting->settingId.empty();
  }

  [[nodiscard]] const AppEntry* TryApp() const noexcept {
    return std::get_if<AppEntry>(&payload);
  }
  [[nodiscard]] const AppEntry& App() const noexcept {
    static const AppEntry kEmpty{};
    if (const auto* value = std::get_if<AppEntry>(&payload)) return *value;
    return kEmpty;
  }
  AppEntry& MutableApp() {
    if (auto* value = std::get_if<AppEntry>(&payload)) return *value;
    return payload.emplace<AppEntry>();
  }

  [[nodiscard]] const WindowEntry* TryWindow() const noexcept {
    return std::get_if<WindowEntry>(&payload);
  }
  [[nodiscard]] const WindowEntry& Window() const noexcept {
    static const WindowEntry kEmpty{};
    if (const auto* value = std::get_if<WindowEntry>(&payload)) return *value;
    return kEmpty;
  }
  WindowEntry& MutableWindow() {
    if (auto* value = std::get_if<WindowEntry>(&payload)) return *value;
    return payload.emplace<WindowEntry>();
  }

  [[nodiscard]] const CommandPayload* TryCommand() const noexcept {
    return std::get_if<CommandPayload>(&payload);
  }
  [[nodiscard]] const CommandPayload& Command() const noexcept {
    static const CommandPayload kEmpty{};
    if (const auto* value = std::get_if<CommandPayload>(&payload)) return *value;
    return kEmpty;
  }
  CommandPayload& MutableCommand() {
    if (auto* value = std::get_if<CommandPayload>(&payload)) return *value;
    return payload.emplace<CommandPayload>();
  }

  [[nodiscard]] const ActionPayload* TryAction() const noexcept {
    return std::get_if<ActionPayload>(&payload);
  }
  [[nodiscard]] const ActionPayload& Action() const noexcept {
    static const ActionPayload kEmpty{};
    if (const auto* value = std::get_if<ActionPayload>(&payload)) return *value;
    return kEmpty;
  }
  ActionPayload& MutableAction() {
    if (auto* value = std::get_if<ActionPayload>(&payload)) return *value;
    return payload.emplace<ActionPayload>();
  }

  [[nodiscard]] const CalculationPayload* TryCalculation() const noexcept {
    return std::get_if<CalculationPayload>(&payload);
  }
  [[nodiscard]] const CalculationPayload& Calculation() const noexcept {
    static const CalculationPayload kEmpty{};
    if (const auto* value = std::get_if<CalculationPayload>(&payload)) {
      return *value;
    }
    return kEmpty;
  }
  CalculationPayload& MutableCalculation() {
    if (auto* value = std::get_if<CalculationPayload>(&payload)) return *value;
    return payload.emplace<CalculationPayload>();
  }

  [[nodiscard]] const WebSearchPayload* TryWebSearch() const noexcept {
    return std::get_if<WebSearchPayload>(&payload);
  }
  [[nodiscard]] const WebSearchPayload& WebSearch() const noexcept {
    static const WebSearchPayload kEmpty{};
    if (const auto* value = std::get_if<WebSearchPayload>(&payload)) {
      return *value;
    }
    return kEmpty;
  }
  WebSearchPayload& MutableWebSearch() {
    if (auto* value = std::get_if<WebSearchPayload>(&payload)) return *value;
    return payload.emplace<WebSearchPayload>();
  }

  [[nodiscard]] const ExtensionPayload* TryExtensionPayload() const noexcept {
    return std::get_if<ExtensionPayload>(&payload);
  }
  [[nodiscard]] const feathercast::extensions::QueryResultItem& Extension()
      const noexcept {
    static const feathercast::extensions::QueryResultItem kEmpty{};
    if (const auto* value = std::get_if<ExtensionPayload>(&payload)) {
      return value->item;
    }
    return kEmpty;
  }
  ExtensionPayload& MutableExtensionPayload() {
    if (auto* value = std::get_if<ExtensionPayload>(&payload)) return *value;
    return payload.emplace<ExtensionPayload>();
  }

  [[nodiscard]] const SnippetPayload* TrySnippetPayload() const noexcept {
    return std::get_if<SnippetPayload>(&payload);
  }
  [[nodiscard]] const feathercast::snippets::Snippet& Snippet()
      const noexcept {
    static const feathercast::snippets::Snippet kEmpty{};
    if (const auto* value = std::get_if<SnippetPayload>(&payload)) {
      return value->snippet;
    }
    return kEmpty;
  }
  SnippetPayload& MutableSnippetPayload() {
    if (auto* value = std::get_if<SnippetPayload>(&payload)) return *value;
    return payload.emplace<SnippetPayload>();
  }

  [[nodiscard]] const ClipboardPayload* TryClipboardPayload() const noexcept {
    return std::get_if<ClipboardPayload>(&payload);
  }
  [[nodiscard]] const ClipboardEntry& Clipboard() const noexcept {
    static const ClipboardEntry kEmpty{};
    if (const auto* value = std::get_if<ClipboardPayload>(&payload)) {
      return value->entry;
    }
    return kEmpty;
  }
  ClipboardPayload& MutableClipboardPayload() {
    if (auto* value = std::get_if<ClipboardPayload>(&payload)) return *value;
    return payload.emplace<ClipboardPayload>();
  }

  [[nodiscard]] const RunCommandPayload* TryRunCommandPayload() const noexcept {
    return std::get_if<RunCommandPayload>(&payload);
  }
  [[nodiscard]] const feathercast::run_command::Command& RunCommand()
      const noexcept {
    static const feathercast::run_command::Command kEmpty{};
    if (const auto* value = std::get_if<RunCommandPayload>(&payload)) {
      return value->command;
    }
    return kEmpty;
  }
  RunCommandPayload& MutableRunCommandPayload() {
    if (auto* value = std::get_if<RunCommandPayload>(&payload)) return *value;
    return payload.emplace<RunCommandPayload>();
  }

  [[nodiscard]] const SymbolPayload* TrySymbolPayload() const noexcept {
    return std::get_if<SymbolPayload>(&payload);
  }
  [[nodiscard]] const feathercast::symbols::Symbol& Symbol() const noexcept {
    static const feathercast::symbols::Symbol kEmpty{};
    if (const auto* value = std::get_if<SymbolPayload>(&payload)) {
      return value->symbol;
    }
    return kEmpty;
  }
  SymbolPayload& MutableSymbolPayload() {
    if (auto* value = std::get_if<SymbolPayload>(&payload)) return *value;
    return payload.emplace<SymbolPayload>();
  }

  [[nodiscard]] const CapabilityItem* TryCapability() const noexcept {
    return std::get_if<CapabilityItem>(&payload);
  }
  [[nodiscard]] const CapabilityItem& Capability() const noexcept {
    static const CapabilityItem kEmpty{};
    if (const auto* value = std::get_if<CapabilityItem>(&payload)) {
      return *value;
    }
    return kEmpty;
  }
  CapabilityItem& MutableCapability() {
    if (auto* value = std::get_if<CapabilityItem>(&payload)) return *value;
    return payload.emplace<CapabilityItem>();
  }

  [[nodiscard]] const PhoneItem* TryPhone() const noexcept {
    return std::get_if<PhoneItem>(&payload);
  }
  [[nodiscard]] const PhoneItem& Phone() const noexcept {
    static const PhoneItem kEmpty{};
    if (const auto* value = std::get_if<PhoneItem>(&payload)) return *value;
    return kEmpty;
  }
  PhoneItem& MutablePhone() {
    if (auto* value = std::get_if<PhoneItem>(&payload)) return *value;
    return payload.emplace<PhoneItem>();
  }

  [[nodiscard]] const UtilityResult* TryUtility() const noexcept {
    return std::get_if<UtilityResult>(&payload);
  }
  [[nodiscard]] const UtilityResult& Utility() const noexcept {
    static const UtilityResult kEmpty{};
    if (const auto* value = std::get_if<UtilityResult>(&payload)) return *value;
    return kEmpty;
  }
  UtilityResult& MutableUtility() {
    if (auto* value = std::get_if<UtilityResult>(&payload)) return *value;
    return payload.emplace<UtilityResult>();
  }

  [[nodiscard]] const TimerPayload* TryTimer() const noexcept {
    return std::get_if<TimerPayload>(&payload);
  }
  [[nodiscard]] const feathercast::timers::Request* TimerRequest()
      const noexcept {
    const auto* value = std::get_if<TimerPayload>(&payload);
    return value ? &value->request : nullptr;
  }
  TimerPayload& MutableTimer() {
    if (auto* value = std::get_if<TimerPayload>(&payload)) return *value;
    return payload.emplace<TimerPayload>();
  }

  [[nodiscard]] const SettingPayload* TrySetting() const noexcept {
    return std::get_if<SettingPayload>(&payload);
  }
  [[nodiscard]] const std::wstring& SettingId() const noexcept {
    static const std::wstring kEmpty{};
    if (const auto* value = std::get_if<SettingPayload>(&payload)) {
      return value->settingId;
    }
    return kEmpty;
  }
  SettingPayload& MutableSetting() {
    if (auto* value = std::get_if<SettingPayload>(&payload)) return *value;
    return payload.emplace<SettingPayload>();
  }

  [[nodiscard]] const SectionExpanderPayload* TrySectionExpander()
      const noexcept {
    return std::get_if<SectionExpanderPayload>(&payload);
  }
  [[nodiscard]] const SectionExpanderPayload& SectionExpander() const noexcept {
    static const SectionExpanderPayload kEmpty{};
    if (const auto* value = std::get_if<SectionExpanderPayload>(&payload)) {
      return *value;
    }
    return kEmpty;
  }
  SectionExpanderPayload& MutableSectionExpander() {
    if (auto* value = std::get_if<SectionExpanderPayload>(&payload)) {
      return *value;
    }
    return payload.emplace<SectionExpanderPayload>();
  }

  [[nodiscard]] CommandKind CommandKindValue() const noexcept {
    const auto* cmd = std::get_if<CommandPayload>(&payload);
    return cmd ? cmd->command : CommandKind::Settings;
  }
  [[nodiscard]] const std::wstring& CommandStableId() const noexcept {
    static const std::wstring kEmpty{};
    const auto* cmd = std::get_if<CommandPayload>(&payload);
    return cmd ? cmd->stableId : kEmpty;
  }
  [[nodiscard]] ActionKind ActionKindValue() const noexcept {
    const auto* act = std::get_if<ActionPayload>(&payload);
    return act ? act->action : ActionKind::None;
  }
  [[nodiscard]] const ActionTarget& ActionTargetValue() const noexcept {
    static const ActionTarget kEmpty{};
    const auto* act = std::get_if<ActionPayload>(&payload);
    return act ? act->target.Value() : kEmpty;
  }
  [[nodiscard]] const std::wstring& CommandName() const noexcept {
    static const std::wstring kEmpty{};
    if (const auto* cmd = std::get_if<CommandPayload>(&payload)) return cmd->name;
    if (const auto* act = std::get_if<ActionPayload>(&payload)) return act->name;
    if (const auto* t = std::get_if<TimerPayload>(&payload)) return t->name;
    if (const auto* s = std::get_if<SettingPayload>(&payload)) return s->name;
    return kEmpty;
  }
  [[nodiscard]] const std::vector<std::wstring>& CommandKeywords()
      const noexcept {
    static const std::vector<std::wstring> kEmpty{};
    if (const auto* cmd = std::get_if<CommandPayload>(&payload)) return cmd->keywords;
    if (const auto* act = std::get_if<ActionPayload>(&payload)) return act->keywords;
    if (const auto* calc = std::get_if<CalculationPayload>(&payload)) return calc->keywords;
    if (const auto* ext = std::get_if<ExtensionPayload>(&payload)) return ext->keywords;
    if (const auto* snip = std::get_if<SnippetPayload>(&payload)) return snip->keywords;
    if (const auto* clip = std::get_if<ClipboardPayload>(&payload)) return clip->keywords;
    if (const auto* run = std::get_if<RunCommandPayload>(&payload)) return run->keywords;
    if (const auto* sym = std::get_if<SymbolPayload>(&payload)) return sym->keywords;
    if (const auto* t = std::get_if<TimerPayload>(&payload)) return t->keywords;
    if (const auto* s = std::get_if<SettingPayload>(&payload)) return s->keywords;
    return kEmpty;
  }
  [[nodiscard]] const std::wstring& CalculationExpression() const noexcept {
    return Calculation().expression;
  }
  [[nodiscard]] const std::wstring& CalculationResult() const noexcept {
    return Calculation().result;
  }
  [[nodiscard]] const std::wstring& WebSearchUrl() const noexcept {
    return WebSearch().url;
  }
  [[nodiscard]] const std::wstring& WebSearchLabel() const noexcept {
    return WebSearch().label;
  }
  [[nodiscard]] const std::wstring& SectionTitle() const noexcept {
    return SectionExpander().sectionTitle;
  }
  [[nodiscard]] std::size_t HiddenResultCount() const noexcept {
    return SectionExpander().hiddenResultCount;
  }

  std::wstring InvocationKey() const {
    if (const auto* cmd = std::get_if<CommandPayload>(&payload)) {
      return feathercast::core::StableInvocationKey(
          L"command", !cmd->stableId.empty() ? cmd->stableId : cmd->name);
    }
    if (const auto* snip = std::get_if<SnippetPayload>(&payload)) {
      return feathercast::core::StableInvocationKey(L"snippet",
                                                    snip->snippet.keyword);
    }
    if (const auto* app = std::get_if<AppEntry>(&payload)) {
      if (app->source == L"quicklink" || app->source == L"script" ||
          app->source == L"workspace") {
        const auto prefix = app->source + L":";
        const std::wstring token = app->id.rfind(prefix, 0) == 0
                                       ? app->id.substr(prefix.size())
                                       : app->id;
        return feathercast::core::StableInvocationKey(app->source, token);
      }
    }
    return Key();
  }

  std::wstring Key() const {
    if (const auto* exp = std::get_if<SectionExpanderPayload>(&payload)) {
      return L"expand:" + exp->sectionTitle;
    }
    if (const auto* t = std::get_if<TimerPayload>(&payload)) {
      return L"timer:" + std::to_wstring(t->request.id) + L":" +
             std::to_wstring(static_cast<int>(t->request.action));
    }
    if (const auto* s = std::get_if<SettingPayload>(&payload);
        s && !s->settingId.empty()) {
      return L"setting:" + s->settingId;
    }
    if (const auto* cap = std::get_if<CapabilityItem>(&payload)) {
      return L"capability:" + cap->stableId;
    }
    if (const auto* calc = std::get_if<CalculationPayload>(&payload)) {
      return (calc->isConversion ? L"conv:" : L"calc:") + calc->expression;
    }
    if (const auto* web = std::get_if<WebSearchPayload>(&payload)) {
      return L"web:" + web->url;
    }
    if (const auto* ext = std::get_if<ExtensionPayload>(&payload)) {
      return L"ext:" + ext->item.pluginId + L":" + ext->item.id;
    }
    if (const auto* snip = std::get_if<SnippetPayload>(&payload)) {
      return L"snippet:" + snip->snippet.keyword;
    }
    if (const auto* clip = std::get_if<ClipboardPayload>(&payload)) {
      return L"clip:" + clip->entry.id;
    }
    if (const auto* p = std::get_if<PhoneItem>(&payload)) {
      return PhoneKey(*p);
    }
    if (const auto* run = std::get_if<RunCommandPayload>(&payload)) {
      return L"run:" + std::to_wstring(static_cast<int>(run->command.kind)) +
             L":" + run->command.target;
    }
    if (const auto* sym = std::get_if<SymbolPayload>(&payload)) {
      return L"symbol:" + sym->symbol.value;
    }
    if (const auto* util = std::get_if<UtilityResult>(&payload)) {
      return L"utility:" + util->stableId;
    }
    if (const auto* cmd = std::get_if<CommandPayload>(&payload)) {
      return L"cmd:" + std::to_wstring(static_cast<int>(cmd->command));
    }
    if (const auto* act = std::get_if<ActionPayload>(&payload)) {
      const auto& actionTarget = act->target.Value();
      std::wstring target;
      if (const auto* clipboardTarget = std::get_if<ClipboardEntry>(&actionTarget)) {
        target = clipboardTarget->id;
      } else if (const auto* windowTarget = std::get_if<WindowEntry>(&actionTarget)) {
        target = std::to_wstring(
            reinterpret_cast<std::uintptr_t>(windowTarget->hwnd));
      } else if (const auto* appTarget = std::get_if<AppEntry>(&actionTarget)) {
        target = !appTarget->id.empty() ? appTarget->id : appTarget->path;
      } else if (const auto* textTarget =
                     std::get_if<TextActionPayload>(&actionTarget)) {
        target = textTarget->value;
      } else if (const auto* aliasTarget =
                     std::get_if<AliasTarget>(&actionTarget)) {
        target = aliasTarget->invocationKey;
      } else if (const auto* phoneTarget =
                     std::get_if<PhoneItem>(&actionTarget)) {
        target = PhoneKey(*phoneTarget);
        if (phoneTarget->actionIndex >= 0) {
          target += L"#" + std::to_wstring(phoneTarget->actionIndex);
        }
      }
      return L"act:" + std::to_wstring(static_cast<int>(act->action)) + L":" +
             target;
    }
    if (const auto* win = std::get_if<WindowEntry>(&payload)) {
      return L"win:" +
             std::to_wstring(reinterpret_cast<std::uintptr_t>(win->hwnd));
    }
    if (const auto* app = std::get_if<AppEntry>(&payload)) {
      return !app->id.empty() ? app->id : app->path;
    }
    return L"";
  }

  std::wstring Name() const {
    if (const auto* exp = std::get_if<SectionExpanderPayload>(&payload)) {
      return L"Show all " + exp->sectionTitle;
    }
    if (const auto* t = std::get_if<TimerPayload>(&payload)) return t->name;
    if (const auto* s = std::get_if<SettingPayload>(&payload);
        s && !s->settingId.empty()) {
      return s->name;
    }
    if (const auto* cap = std::get_if<CapabilityItem>(&payload)) {
      return cap->title;
    }
    if (const auto* calc = std::get_if<CalculationPayload>(&payload)) {
      return calc->result;
    }
    if (const auto* web = std::get_if<WebSearchPayload>(&payload)) {
      return web->label;
    }
    if (const auto* ext = std::get_if<ExtensionPayload>(&payload)) {
      return ext->item.title;
    }
    if (const auto* snip = std::get_if<SnippetPayload>(&payload)) {
      return snip->snippet.name;
    }
    if (const auto* clip = std::get_if<ClipboardPayload>(&payload)) {
      return clip->entry.preview;
    }
    if (const auto* p = std::get_if<PhoneItem>(&payload)) return p->title;
    if (const auto* run = std::get_if<RunCommandPayload>(&payload)) {
      return run->command.label;
    }
    if (const auto* sym = std::get_if<SymbolPayload>(&payload)) {
      return sym->symbol.label;
    }
    if (const auto* util = std::get_if<UtilityResult>(&payload)) {
      return util->title;
    }
    if (const auto* cmd = std::get_if<CommandPayload>(&payload)) {
      return cmd->name;
    }
    if (const auto* act = std::get_if<ActionPayload>(&payload)) {
      return act->name;
    }
    if (const auto* win = std::get_if<WindowEntry>(&payload)) return win->name;
    if (const auto* app = std::get_if<AppEntry>(&payload)) return app->name;
    return L"";
  }

  std::wstring IconKey() const {
    if (const auto* ext = std::get_if<ExtensionPayload>(&payload)) {
      return ext->item.iconPath;
    }
    if (const auto* p = std::get_if<PhoneItem>(&payload)) {
      if (!p->hasImage) return L"";
      if (p->kind == PhoneItemKind::Notification) return L"phone-icon:" + p->id;
      if (p->kind == PhoneItemKind::Photo) return L"phone-thumb:" + p->id;
      if (p->kind == PhoneItemKind::Media) return p->imageKey;
      return L"";
    }
    if (const auto* act = std::get_if<ActionPayload>(&payload)) {
      const auto& actionTarget = act->target.Value();
      if (const auto* windowTarget = std::get_if<WindowEntry>(&actionTarget)) {
        return !windowTarget->iconKey.empty() ? windowTarget->iconKey
                                              : windowTarget->exe;
      }
      if (const auto* appTarget = std::get_if<AppEntry>(&actionTarget)) {
        return !appTarget->iconKey.empty() ? appTarget->iconKey
                                           : appTarget->path;
      }
      return L"";
    }
    if (const auto* win = std::get_if<WindowEntry>(&payload)) {
      return !win->iconKey.empty() ? win->iconKey : win->exe;
    }
    if (const auto* app = std::get_if<AppEntry>(&payload)) {
      return !app->iconKey.empty()
                 ? app->iconKey
                 : (app->isGame ? std::wstring{} : app->path);
    }
    return L"";
  }
};

static_assert(
    sizeof(DisplayItem) <= sizeof(AppEntry) + sizeof(std::wstring) + 16,
    "DisplayItem payload must stay bounded by AppEntry via std::variant");
#if !defined(_ITERATOR_DEBUG_LEVEL) || _ITERATOR_DEBUG_LEVEL == 0
static_assert(sizeof(DisplayItem) <= 464,
              "DisplayItem Release footprint must stay compact via std::variant");
#endif

struct Section {
  std::wstring title;
  std::vector<DisplayItem> items;
};

struct SearchSnapshot {
  std::size_t retainedBytes = 0;
  std::vector<DisplayItem> pool;
  std::vector<feathercast::core::PreparedSearchItem> searchItems;
  // Indices into `pool` (each DisplayItem is stored once in `pool`).
  std::vector<std::uint32_t> appItems;
  std::vector<std::uint32_t> pinned;
  std::vector<std::uint32_t> recent;
  std::vector<std::uint32_t> windowItems;
  std::vector<std::uint32_t> system;
  std::vector<std::uint32_t> systemFolders;
  std::vector<std::uint32_t> commandItems;
  std::vector<std::uint32_t> snippetItems;
  std::vector<std::uint32_t> clipboardItems;
  std::vector<feathercast::core::SearchItem> clipboardSearchItems;
  std::vector<std::uint32_t> gameItems;
  std::vector<feathercast::core::SearchItem> gameSearchItems;

  std::uint32_t AddToPool(DisplayItem item) {
    const auto index = static_cast<std::uint32_t>(pool.size());
    pool.push_back(std::move(item));
    return index;
  }
};

struct SnapshotBuildRequest {
  std::uint64_t revision = 0;
  Settings settings;
};

struct SnapshotBuildResult {
  std::uint64_t revision = 0;
  std::shared_ptr<const SearchSnapshot> snapshot;
};

struct DiscoveryRequest {
  std::uint64_t generation = 0;
  bool allowCache = false;
};

struct DiscoveryResult {
  std::uint64_t generation = 0;
  std::vector<AppEntry> apps;
};

struct QueryRequest {
  unsigned long long generation = 0;
  std::wstring query;
  feathercast::search_scope::Scope scope =
      feathercast::search_scope::Scope::All;
  bool empty = false;
  bool actionMode = false;
  BrowseView browseView = BrowseView::None;
  bool compactClear = false;
  int limit = 0;
  std::size_t maxWorkers = 0;
  long long now = 0;
  feathercast::clock_utilities::ClockSnapshot clock;
  const std::atomic<unsigned long long>* latestGeneration = nullptr;
  std::set<std::wstring> recentIds;
  std::wstring preferredInvocationKey;
  bool offerFileRecovery = false;
  bool fileIndexingEnabled = false;
  bool fileIndexLimitReached = false;
  std::map<std::wstring, std::wstring> searchEngines;
  // Offer a "Search the web" row when root search finds little; the engine
  // is a searchEngines keyword.
  bool webSearchFallback = false;
  std::wstring webSearchFallbackEngine;
  std::map<std::wstring, double> currencyRates;
  std::wstring defaultCurrency;
  std::set<std::wstring> expandedSections;
  std::shared_ptr<const SearchSnapshot> snapshot;
  std::vector<DisplayItem> extensionItems;
  std::vector<DisplayItem> actions;
  std::vector<DisplayItem> timerItems;
  std::vector<DisplayItem> phoneItems;
  std::wstring phoneSectionTitle;
  // Phone view commands with live details, suggested in normal search.
  std::vector<DisplayItem> phoneSuggestions;
  // Reject/Silence items shown on top while the phone rings.
  std::vector<DisplayItem> phoneCallItems;
  std::vector<feathercast::core::SearchItem> actionSearchItems;
};

struct ResultsCollection {
  unsigned long long generation = 0;
  std::vector<Section> sections;
  std::vector<DisplayItem> flatItems;
};

}  // namespace feathercast::app
