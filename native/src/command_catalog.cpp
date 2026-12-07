#include "command_catalog.hpp"
#include "discovery.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cwctype>
#include <iterator>
#include <set>
#include <string_view>
#include <utility>

namespace feathercast::commands {
namespace {

struct RawCommand {
  const wchar_t* stableId;
  app::CommandKind kind;
  const wchar_t* label;
  const wchar_t* detail;
  const wchar_t* keywords;  // '|'-separated
  const wchar_t* confirmTitle = nullptr;
  const wchar_t* confirmMessage = nullptr;
  const wchar_t* confirmAction = nullptr;
};

std::vector<std::wstring> SplitCommandKeywords(std::wstring_view text) {
  std::vector<std::wstring> out;
  std::size_t start = 0;
  while (start < text.size()) {
    const std::size_t end = text.find(L'|', start);
    if (end == std::wstring_view::npos) {
      if (start < text.size()) out.emplace_back(text.substr(start));
      break;
    }
    if (end > start) out.emplace_back(text.substr(start, end - start));
    start = end + 1;
  }
  return out;
}

const RawCommand* FindRaw(app::CommandKind kind);
const RawCommand* FindRaw(std::wstring_view stableId);

app::DisplayItem CommandItem(const RawCommand& raw,
                             const std::wstring* alias = nullptr) {
  app::DisplayItem item;
  auto& cmd = item.MutableCommand();
  cmd.command = raw.kind;
  cmd.stableId = raw.stableId;
  cmd.name = raw.label;
  item.commandDetail = raw.detail;
  cmd.keywords = SplitCommandKeywords(raw.keywords);
  if (alias) {
    const auto validation = core::ValidateAlias(*alias);
    if (validation.valid) cmd.keywords.push_back(validation.value);
  }
  return item;
}

app::DisplayItem ActionItem(app::ActionKind kind, std::wstring label,
                            std::wstring detail,
                            const app::DisplayItem& target) {
  app::DisplayItem item;
  auto& act = item.MutableAction();
  act.action = kind;
  act.keywords = {label, detail};
  act.name = std::move(label);
  item.commandDetail = std::move(detail);
  if (const auto* existing = target.TryAction()) {
    act.target = existing->target;
  } else if (const auto* win = target.TryWindow()) {
    act.target = app::ActionTarget{*win};
  } else {
    act.target = app::ActionTarget{target.App()};
  }
  return item;
}

app::DisplayItem TextActionItem(app::ActionKind kind, std::wstring label,
                                std::wstring detail, std::wstring value) {
  app::DisplayItem item;
  auto& act = item.MutableAction();
  act.action = kind;
  act.keywords = {label, detail};
  act.name = std::move(label);
  item.commandDetail = std::move(detail);
  act.target = app::ActionTarget{app::TextActionPayload{std::move(value)}};
  return item;
}

app::DisplayItem InvocationActionItem(app::ActionKind kind,
                                      std::wstring label,
                                      std::wstring detail,
                                      app::AliasTarget target) {
  app::DisplayItem item;
  auto& act = item.MutableAction();
  act.action = kind;
  act.keywords = {label, detail, target.currentAlias};
  act.name = std::move(label);
  item.commandDetail = std::move(detail);
  act.target = app::ActionTarget{std::move(target)};
  return item;
}

std::optional<app::AliasTarget> InvocationTarget(
    const app::DisplayItem& item, const app::Settings& settings) {
  app::AliasTarget target;
  target.invocationKey = item.InvocationKey();
  if (target.invocationKey.empty()) return std::nullopt;

  if (const auto* cmd = item.TryCommand()) {
    const RawCommand* descriptor = !cmd->stableId.empty()
        ? FindRaw(cmd->stableId)
        : FindRaw(cmd->command);
    if (!descriptor) return std::nullopt;
    target.stableId = descriptor->stableId;
    if (const auto alias = settings.commandAliases.find(target.stableId);
        alias != settings.commandAliases.end()) {
      target.currentAlias = alias->second;
    }
  } else if (const auto* snip = item.TrySnippetPayload()) {
    target.stableId = snip->snippet.keyword;
    target.currentAlias = snip->snippet.keyword;
  } else if (const auto* app = item.TryApp();
             app && (app->source == L"quicklink" || app->source == L"script" ||
                     app->source == L"workspace")) {
    const auto prefix = app->source + L":";
    target.stableId = app->id.rfind(prefix, 0) == 0
        ? app->id.substr(prefix.size())
        : (!app->keywords.empty() ? app->keywords.front() : app->name);
    target.currentAlias = target.stableId;
  } else {
    return std::nullopt;
  }
  return target;
}

void AppendInvocationActions(std::vector<app::DisplayItem>& actions,
                             const app::DisplayItem& item,
                             const app::Settings& settings) {
  auto target = InvocationTarget(item, settings);
  if (!target) return;

  if (item.IsCommand()) actions.push_back(InvocationActionItem(
      app::ActionKind::ConfigureCommandShortcut, L"Set Global Shortcut",
      L"Run this command from a keyboard shortcut", *target));

  const auto& app = item.App();
  const bool canonicalKeyword = item.IsSnippet() ||
                                app.source == L"quicklink" || app.source == L"script" || app.source == L"workspace";
  actions.push_back(InvocationActionItem(
      app::ActionKind::EditAlias,
      canonicalKeyword ? L"Edit Keyword"
                       : (target->currentAlias.empty() ? L"Add Alias"
                                                       : L"Edit Alias"),
      canonicalKeyword
          ? L"Change the canonical keyword used to find this item"
          : L"Choose another search name for this command",
      *target));

  const bool pinned = std::find(settings.pinnedItems.begin(),
                                settings.pinnedItems.end(),
                                target->invocationKey) !=
                      settings.pinnedItems.end();
  actions.push_back(InvocationActionItem(
      app::ActionKind::ResetRanking, L"Reset Ranking",
      L"Forget learned choices and recent usage for this item", *target));
  actions.push_back(InvocationActionItem(
      pinned ? app::ActionKind::UnpinInvocation
             : app::ActionKind::PinInvocation,
      pinned ? L"Remove from Favorites" : L"Add to Favorites",
      pinned ? L"Remove this item from the launcher favorites"
             : L"Show this item in launcher favorites",
      std::move(*target)));
}

bool AppMatchesKey(const app::AppEntry& app, std::wstring_view key) {
  if (key.empty()) return false;
  return app.id == key || app.path == key || app.launchTarget == key ||
         app.targetPath == key;
}

bool HasAppKey(const std::vector<std::wstring>& values,
               const app::AppEntry& app) {
  const std::wstring_view keys[4] = {app.id, app.path, app.launchTarget,
                                     app.targetPath};
  for (const std::wstring_view key : keys) {
    if (!key.empty() &&
        std::find(values.begin(), values.end(), key) != values.end()) {
      return true;
    }
  }
  return false;
}

constexpr RawCommand kRawCommands[] = {
    {L"timers", app::CommandKind::Timers, L"Timers & Stopwatch",
     L"Manage saved timers and a stopwatch. Try: timer 10m Tea",
     L"timer|timers|countdown|stopwatch|alarm"},
    {L"phone", app::CommandKind::OpenPhone, L"Phone",
     L"Connect your Android phone: notifications, photos, and clipboard",
     L"phone|android|mobile|connect|pair|devices"},
    {L"phone-screen", app::CommandKind::PhoneScreen, L"Phone Screen",
     L"Share and control your Android phone's screen with device audio",
     L"phone|screen|mirror|control|remote|cast|android|handy"},
    {L"phone-notifications", app::CommandKind::PhoneNotifications,
     L"Phone Notifications", L"Browse recent notifications from your phone",
     L"notifications|notification|alerts|messages|phone|android|mobile"},
    {L"phone-photos", app::CommandKind::PhonePhotos, L"Phone Photos",
     L"Browse and open recent photos from your phone",
     L"photos|pictures|images|gallery|camera|phone|android|mobile"},
    {L"phone-clipboard", app::CommandKind::PhoneClipboard,
     L"Phone Clipboard", L"Paste text copied on your phone",
     L"phone clipboard|clipboard|copied|paste|phone|android|mobile"},
    {L"find-my-phone", app::CommandKind::FindMyPhone, L"Find My Phone",
     L"Make your phone ring loudly, even on silent",
     L"find|ring|lost|locate|where|phone|android"},
    {L"phone-media", app::CommandKind::PhoneMedia, L"Phone Media",
     L"See and control what is playing on your phone",
     L"media|music|playing|spotify|pause|play|remote|phone|android"},
    {L"phone-messages", app::CommandKind::PhoneMessages, L"Phone Messages",
     L"Read and send text messages (SMS) from your phone",
     L"sms|text|messages|texts|conversation|phone|android"},
    {L"phone-files", app::CommandKind::PhoneFiles, L"Phone Files",
     L"Browse your phone's storage and download files",
     L"files|storage|folders|download|browse|phone|android"},
    {L"cancel-phone-transfers", app::CommandKind::CancelPhoneTransfers,
     L"Cancel Phone Transfers",
     L"Cancel active file transfers and remove incomplete files",
     L"cancel transfers|stop transfer|phone transfers"},
    {L"manage-automation", app::CommandKind::ManageAutomation,
     L"Manage Automation",
     L"Manage PowerShell scripts, workspaces and command shortcuts",
     L"scripts|powershell|workspace|automation|command shortcuts|hotkeys"},
    {L"send-file-to-phone", app::CommandKind::SendFileToPhone,
     L"Send File to Phone", L"Send files from this PC to your phone",
     L"send|file|transfer|share|upload|phone|android"},
    {L"clipboard-history", app::CommandKind::ClipboardHistory,
     L"Clipboard History", L"Browse and paste copied items",
     L"clipboard|history|paste|copy"},
    {L"emoji-picker", app::CommandKind::EmojiPicker, L"Search Emoji",
     L"Browse and paste emoji", L"emoji|emoticon|smiley|symbol|face"},
    {L"games", app::CommandKind::Games, L"Games",
     L"Browse locally installed games", L"games|library|steam|epic|xbox|gog"},
    {L"discover-feathercast", app::CommandKind::DiscoverFeatherCast,
     L"Discover FeatherCast", L"Browse features, shortcuts, and examples",
     L"help|features|shortcuts|how to|guide"},
    {L"settings", app::CommandKind::Settings, L"Settings",
     L"Open FeatherCast settings", L"preferences|options|shortcut"},
    {L"quit", app::CommandKind::Quit, L"Quit FeatherCast",
     L"Exit the background launcher", L"exit|close"},
    {L"restart-app", app::CommandKind::Restart, L"Restart FeatherCast",
     L"Restart the native app", L"reload"},
    {L"refresh-apps", app::CommandKind::RefreshApps,
     L"Refresh Apps & Games", L"Rescan apps and locally installed games",
     L"rescan|reload apps|refresh games"},
    {L"clear-icon-cache", app::CommandKind::ClearIconCache,
     L"Clear Icon Cache", L"Clear cached shell icons", L"icons|cache"},
    {L"clear-recents", app::CommandKind::ClearRecents, L"Clear Recents",
     L"Forget recently used apps", L"history|recent apps"},
    {L"hidden-apps", app::CommandKind::HiddenApps, L"Hidden Apps",
     L"Show and unhide apps removed from results",
     L"hidden|unhide|show apps|restore|hide"},
    {L"open-settings-folder", app::CommandKind::OpenDataFolder,
     L"Open Settings Folder", L"Open roaming FeatherCast configuration",
     L"settings json|snippets|theme|plugins"},
    {L"open-local-data", app::CommandKind::OpenLocalDataFolder,
     L"Open Local Data Folder", L"Open logs, cache, database, and updates",
     L"logs|cache|database|updates"},
    {L"reload-extensions", app::CommandKind::ReloadExtensions,
     L"Reload Extensions", L"Reload plugin manifests and helper processes",
     L"plugins|extensions|dll"},
    {L"check-updates", app::CommandKind::CheckForUpdates,
     L"Check for Updates", L"Find and install the latest FeatherCast release",
     L"update|upgrade|release"},
    {L"clear-clipboard", app::CommandKind::ClearClipboardHistory,
     L"Clear Clipboard History", L"Forget saved clipboard entries",
     L"clipboard|history|clear"},
    {L"open-snippets", app::CommandKind::OpenSnippetsFile,
     L"Open Snippets File", L"Edit reusable text snippets",
     L"snippet|snippets json|text expansion"},
    {L"reload-snippets", app::CommandKind::ReloadSnippets,
     L"Reload Snippets", L"Reload snippets.json from disk",
     L"snippet|reload|text expansion"},
    {L"open-theme", app::CommandKind::OpenThemeFile, L"Open Theme File",
     L"Edit theme.json styling", L"theme|appearance|json|style"},
    {L"reload-theme", app::CommandKind::ReloadTheme, L"Reload Theme",
     L"Reload theme.json styling", L"theme|appearance|reload|style"},
    {L"lock-pc", app::CommandKind::LockPC, L"Lock PC",
     L"Lock this computer", L"lock|workstation|secure"},
    {L"sleep-pc", app::CommandKind::SleepPC, L"Sleep PC",
     L"Put this computer to sleep", L"sleep|suspend|standby",
     L"Put this PC to sleep?", L"Your computer will go to sleep immediately.",
     L"Sleep"},
    {L"hibernate-pc", app::CommandKind::Hibernate, L"Hibernate PC",
     L"Save your session to disk and power off",
     L"hibernate|hibernation|suspend to disk|power",
     L"Hibernate this PC?",
     L"Your session is saved to disk and the computer turns off.",
     L"Hibernate"},
    {L"keep-awake", app::CommandKind::KeepAwake, L"Keep Awake",
     L"Prevent sleep and display timeout until turned off",
     L"caffeine|awake|no sleep|prevent sleep|stay on|display|amphetamine"},
    {L"mute-audio", app::CommandKind::MuteAudio, L"Mute Audio",
     L"Toggle system audio mute", L"mute|unmute|toggle|sound|volume|audio"},
    {L"shut-down", app::CommandKind::ShutDown, L"Shut Down PC",
     L"Power off this computer", L"shutdown|power off|turn off",
     L"Shut down this PC?",
     L"This will close apps and turn off your computer.", L"Shut Down"},
    {L"restart-pc", app::CommandKind::RestartPC, L"Restart PC",
     L"Reboot this computer", L"reboot|restart computer",
     L"Restart this PC?",
     L"This will close apps and restart your computer.", L"Restart"},
    {L"empty-recycle-bin", app::CommandKind::EmptyRecycleBin,
     L"Empty Recycle Bin", L"Permanently delete recycle bin contents",
     L"trash|empty bin|recycle", L"Empty the Recycle Bin?",
     L"This permanently deletes everything in the Recycle Bin.",
     L"Empty Recycle Bin"},
    {L"volume-control", app::CommandKind::VolumeControl, L"Volume Control",
     L"Adjust the default audio output volume",
     L"adjust|set|output|default|audio|sound|speaker|volume|level"},
    {L"volume-up", app::CommandKind::VolumeUp, L"Volume Up",
     L"Increase the default audio output volume",
     L"increase|raise|audio|sound|speaker|louder"},
    {L"volume-down", app::CommandKind::VolumeDown, L"Volume Down",
     L"Decrease the default audio output volume",
     L"decrease|lower|audio|sound|speaker|quieter"},
    {L"media-play-pause", app::CommandKind::MediaPlayPause,
     L"Play or Pause Media", L"Toggle playback in the active media session",
     L"media|music|play|pause"},
    {L"media-next", app::CommandKind::MediaNext, L"Next Media Track",
     L"Skip to the next media track", L"media|music|next|skip"},
    {L"media-previous", app::CommandKind::MediaPrevious,
     L"Previous Media Track", L"Return to the previous media track",
     L"media|music|previous|back"},
    {L"show-desktop", app::CommandKind::ShowDesktop, L"Show Desktop",
     L"Toggle all windows to reveal the desktop",
     L"desktop|windows|minimize|hide"},
    {L"generate-uuid", app::CommandKind::GenerateUuid, L"Generate UUID",
     L"Create and copy a new UUID v4",
     L"uuid|guid|developer|random identifier"},
    {L"screenshot-fullscreen", app::CommandKind::ScreenshotFullscreen,
     L"Take Fullscreen Screenshot", L"Capture the display under the cursor",
     L"screenshot|screen capture|monitor|fullscreen"},
    {L"screenshot-region", app::CommandKind::ScreenshotRegion,
     L"Take Region Screenshot", L"Select and capture part of the screen",
     L"screenshot|screen capture|selection|region"},
    {L"record-fullscreen", app::CommandKind::RecordFullscreen,
     L"Record Full Screen", L"Record the display under the cursor",
     L"record|screen recording|video|monitor|fullscreen"},
    {L"record-region", app::CommandKind::RecordRegion,
     L"Record Screen Region", L"Select and record part of the screen",
     L"record|screen recording|video|selection|region"},
};

consteval std::size_t MaxCommandKindValue() {
  std::size_t maxKind = 0;
  for (const auto& raw : kRawCommands) {
    const auto value = static_cast<std::size_t>(raw.kind);
    if (value > maxKind) maxKind = value;
  }
  return maxKind;
}

consteval auto BuildCommandKindIndex() {
  std::array<std::int16_t, MaxCommandKindValue() + 1> table{};
  table.fill(-1);
  for (std::size_t i = 0; i < std::size(kRawCommands); ++i) {
    table[static_cast<std::size_t>(kRawCommands[i].kind)] =
        static_cast<std::int16_t>(i);
  }
  return table;
}

constexpr auto kCommandKindIndex = BuildCommandKindIndex();

std::optional<std::size_t> FindRawIndex(app::CommandKind kind) {
  const auto rawKind = static_cast<std::size_t>(kind);
  if (rawKind >= kCommandKindIndex.size()) return std::nullopt;
  const std::int16_t index = kCommandKindIndex[rawKind];
  if (index < 0) return std::nullopt;
  return static_cast<std::size_t>(index);
}

std::optional<std::size_t> FindRawIndex(std::wstring_view stableId) {
  for (std::size_t i = 0; i < std::size(kRawCommands); ++i) {
    if (stableId == kRawCommands[i].stableId) return i;
  }
  return std::nullopt;
}

const RawCommand* FindRaw(app::CommandKind kind) {
  const auto index = FindRawIndex(kind);
  return index ? &kRawCommands[*index] : nullptr;
}

const RawCommand* FindRaw(std::wstring_view stableId) {
  const auto index = FindRawIndex(stableId);
  return index ? &kRawCommands[*index] : nullptr;
}

}  // namespace

const std::vector<CommandDescriptor>& Catalog() {
  // Immutable for the process lifetime so raw references and pointers returned
  // by Catalog() and Find() can never dangle across threads. Hot paths
  // (BuildCommandItems, BuildSearchItem, RequiresConfirmation, ValidateCatalog)
  // read constexpr kRawCommands[] directly without materializing this table.
  static const std::vector<CommandDescriptor> kCatalog = [] {
    std::vector<CommandDescriptor> list;
    list.reserve(std::size(kRawCommands));
    for (const auto& raw : kRawCommands) {
      CommandDescriptor desc;
      desc.stableId = raw.stableId;
      desc.kind = raw.kind;
      desc.label = raw.label;
      desc.detail = raw.detail;
      desc.keywords = SplitCommandKeywords(raw.keywords);
      if (raw.confirmTitle) {
        desc.confirmation = ConfirmationDescriptor{
            raw.confirmTitle, raw.confirmMessage, raw.confirmAction};
      }
      list.push_back(std::move(desc));
    }
    return list;
  }();
  return kCatalog;
}

void FreeCommandCatalogMemory() {
  // Command metadata lives in constexpr kRawCommands[] in .rdata and there is
  // no separate PreparedSearchItem cache to evict; keeping Catalog() immutable
  // prevents dangling pointers in concurrent callers.
}

const CommandDescriptor* Find(app::CommandKind kind) {
  const auto index = FindRawIndex(kind);
  if (!index) return nullptr;
  return &Catalog()[*index];
}

const CommandDescriptor* Find(std::wstring_view stableId) {
  const auto index = FindRawIndex(stableId);
  if (!index) return nullptr;
  return &Catalog()[*index];
}

std::vector<app::DisplayItem> BuildCommandItems() {
  return BuildCommandItems({});
}

std::vector<app::DisplayItem> BuildCommandItems(
    const std::map<std::wstring, std::wstring>& aliases) {
  std::vector<app::DisplayItem> items;
  items.reserve(std::size(kRawCommands));
  for (const auto& raw : kRawCommands) {
    const std::wstring* aliasPtr = nullptr;
    if (!aliases.empty()) {
      const auto alias = aliases.find(raw.stableId);
      if (alias != aliases.end()) aliasPtr = &alias->second;
    }
    items.push_back(CommandItem(raw, aliasPtr));
  }
  return items;
}

core::SearchItem BuildSearchItem(
    const app::DisplayItem& command,
    const std::map<std::wstring, std::wstring>& aliases) {
  core::SearchItem item;
  const auto* cmd = command.TryCommand();
  if (!cmd) return item;
  const RawCommand* descriptor = !cmd->stableId.empty()
      ? FindRaw(cmd->stableId)
      : FindRaw(cmd->command);
  if (!descriptor) return item;
  item.id = command.InvocationKey();
  if (item.id.empty()) {
    item.id = core::StableInvocationKey(L"command", descriptor->stableId);
  }
  item.kind = L"command";
  item.source = L"command";
  item.name = cmd->name;
  item.keywords = SplitCommandKeywords(descriptor->keywords);
  item.keywords.push_back(descriptor->detail);
  item.keywords.push_back(descriptor->stableId);
  item.systemEssential = true;
  if (!aliases.empty()) {
    if (const auto alias = aliases.find(descriptor->stableId);
        alias != aliases.end()) {
      const auto validation = core::ValidateAlias(alias->second);
      if (validation.valid) item.aliases.push_back(validation.value);
    }
  }
  return item;
}

std::vector<app::DisplayItem> BuildActions(
    const app::DisplayItem& target, const app::Settings& settings) {
  std::vector<app::DisplayItem> actions;
  if (target.IsAction() && target.ActionKindValue() == app::ActionKind::ArrangeWindow) {
    actions.push_back(ActionItem(app::ActionKind::MoveWindowLeftHalf,
                                 L"Left Half", L"Fill the left half", target));
    actions.push_back(ActionItem(app::ActionKind::MoveWindowRightHalf,
                                 L"Right Half", L"Fill the right half", target));
    actions.push_back(ActionItem(app::ActionKind::MoveWindowTopHalf,
                                 L"Top Half", L"Fill the top half", target));
    actions.push_back(ActionItem(app::ActionKind::MoveWindowBottomHalf,
                                 L"Bottom Half", L"Fill the bottom half", target));
    actions.push_back(ActionItem(app::ActionKind::MoveWindowLeftThird,
                                 L"Left Third", L"Fill the left third", target));
    actions.push_back(ActionItem(app::ActionKind::MoveWindowCenterThird,
                                 L"Center Third", L"Fill the center third", target));
    actions.push_back(ActionItem(app::ActionKind::MoveWindowRightThird,
                                 L"Right Third", L"Fill the right third", target));
    actions.push_back(ActionItem(app::ActionKind::MoveWindowTopLeft,
                                 L"Top Left Quarter", L"Fill the top-left quarter", target));
    actions.push_back(ActionItem(app::ActionKind::MoveWindowTopRight,
                                 L"Top Right Quarter", L"Fill the top-right quarter", target));
    actions.push_back(ActionItem(app::ActionKind::MoveWindowBottomLeft,
                                 L"Bottom Left Quarter", L"Fill the bottom-left quarter", target));
    actions.push_back(ActionItem(app::ActionKind::MoveWindowBottomRight,
                                 L"Bottom Right Quarter", L"Fill the bottom-right quarter", target));
    actions.push_back(ActionItem(app::ActionKind::CenterWindow,
                                 L"Center", L"Center without resizing", target));
    actions.push_back(ActionItem(app::ActionKind::MoveWindowPreviousDisplay,
                                 L"Previous Display", L"Move to the previous monitor", target));
    actions.push_back(ActionItem(app::ActionKind::MoveWindowNextDisplay,
                                 L"Next Display", L"Move to the next monitor", target));
    return actions;
  }
  if (target.IsCommand()) {
    AppendInvocationActions(actions, target, settings);
    return actions;
  }
  if (target.IsAction() || target.IsExtension() || target.IsCapability() ||
      target.IsRunCommand() || target.IsWebSearch() || target.IsSectionExpander() ||
      target.IsPhone() || target.HasTimer() || target.HasSetting()) {
    return actions;
  }
  if (const auto* win = target.TryWindow()) {
    actions.push_back(ActionItem(app::ActionKind::Switch, L"Switch to Window",
                                 L"Focus " + win->name, target));
    actions.push_back(ActionItem(app::ActionKind::Minimize, L"Minimize Window",
                                 L"Minimize " + win->name, target));
    actions.push_back(ActionItem(app::ActionKind::MaximizeRestore,
                                 L"Maximize or Restore Window",
                                 L"Toggle window state", target));
    const bool topmost =
        win->hwnd && IsWindow(win->hwnd) &&
        (GetWindowLongPtrW(win->hwnd, GWL_EXSTYLE) & WS_EX_TOPMOST) != 0;
    actions.push_back(ActionItem(
        app::ActionKind::ToggleAlwaysOnTop,
        topmost ? L"Turn Off Always on Top" : L"Always on Top",
        topmost ? L"Let other windows cover this window again"
                : L"Keep this window above other windows",
        target));
    actions.push_back(ActionItem(app::ActionKind::ArrangeWindow,
                                 L"Arrange Window...",
                                 L"Choose a half, third, quarter, or display", target));
    actions.push_back(ActionItem(app::ActionKind::CloseWindow, L"Close Window",
                                 L"Send close request", target));
    if (CanEndTask(*win, GetCurrentProcessId())) {
      actions.push_back(ActionItem(
          app::ActionKind::EndTask, L"End Task...",
          L"Force " + (win->processName.empty() ? win->name : win->processName) +
              L" to quit; unsaved work is lost",
          target));
    }
    return actions;
  }
  if (const auto* calc = target.TryCalculation()) {
    actions.push_back(TextActionItem(app::ActionKind::CopyText, L"Copy Result",
                                     L"Copy the result to the clipboard · Ctrl+C",
                                     calc->result));
    actions.push_back(TextActionItem(
        app::ActionKind::CopyText, L"Copy Expression and Result",
        L"Copy the complete calculation",
        calc->expression + L" = " + calc->result));
    actions.push_back(TextActionItem(app::ActionKind::PasteText, L"Paste Result",
                                     L"Paste the result into the previous app",
                                     calc->result));
    return actions;
  }
  // Informational utility rows ("Invalid JSON") have nothing to copy.
  if (const auto* utility = target.TryUtility(); utility && utility->value.empty()) {
    return actions;
  }
  if (target.IsSnippet() || target.IsClipboard() || target.IsSymbol() ||
      target.HasUtility()) {
    std::wstring value;
    if (const auto* snip = target.TrySnippetPayload()) value = snip->snippet.text;
    else if (const auto* clip = target.TryClipboardPayload()) value = clip->entry.text;
    else if (const auto* sym = target.TrySymbolPayload()) value = sym->symbol.value;
    else value = target.Utility().value;
    actions.push_back(TextActionItem(app::ActionKind::CopyText, L"Copy",
                                     L"Copy this value to the clipboard · Ctrl+C", value));
    actions.push_back(TextActionItem(app::ActionKind::PasteText, L"Paste",
                                     L"Paste this value into the previous app", value));
    if (const auto* clip = target.TryClipboardPayload()) {
      auto pin = TextActionItem(clip->entry.pinned ? app::ActionKind::UnpinClipboard : app::ActionKind::PinClipboard,
                                clip->entry.pinned ? L"Remove from Favorites" : L"Add to Favorites",
                                L"Keep this entry when older history is removed", L"");
      pin.MutableAction().target = app::ActionTarget{clip->entry};
      actions.push_back(std::move(pin));
      auto remove = TextActionItem(app::ActionKind::DeleteClipboard, L"Delete Entry",
                                   L"Remove this entry from clipboard history · Ctrl+Delete", L"");
      remove.MutableAction().target = app::ActionTarget{clip->entry};
      actions.push_back(std::move(remove));
    } else if (target.IsSnippet()) {
      AppendInvocationActions(actions, target, settings);
    }
    return actions;
  }
  const auto& app = target.App();
  if (app.source == L"script" || app.source == L"workspace") {
    actions.push_back(ActionItem(app::ActionKind::Open, L"Open",
                                 app.source == L"script" ? L"Run this PowerShell file" : L"Open this workspace", target));
    AppendInvocationActions(actions, target, settings);
    return actions;
  }
  const bool isFile = app.source == L"file";
  if (isFile) {
    actions.push_back(ActionItem(app::ActionKind::Preview, L"Preview",
                                 L"Show text, image, or metadata preview",
                                 target));
    if (settings.phoneLinkEnabled && !app.fileIsDirectory) {
      actions.push_back(ActionItem(app::ActionKind::SendToPhone,
                                   L"Send to Phone",
                                   L"Save a copy in Download/FeatherCast on your phone",
                                   target));
    }
  }
  actions.push_back(ActionItem(app::ActionKind::Open, L"Open",
                               L"Launch " + app.name, target));
  if (isFile && !app.path.empty()) {
    if (!app.fileIsDirectory) {
      actions.push_back(ActionItem(app::ActionKind::OpenWith, L"Open With...",
                                   L"Choose the app that opens this file", target));
    }
    actions.push_back(ActionItem(
        app::ActionKind::CopyFile,
        app.fileIsDirectory ? L"Copy Folder" : L"Copy File",
        L"Copy to the clipboard so you can paste it in Explorer", target));
    actions.push_back(ActionItem(app::ActionKind::ShowProperties, L"Properties",
                                 L"Show the Windows properties dialog", target));
  }
  if (app.source != L"file" && app.source != L"quicklink") {
    actions.push_back(ActionItem(app::ActionKind::ResetRanking,
                                L"Reset Ranking",
                                L"Forget learned choices and recent usage for this app",
                                target));
  }
  if (discovery::AdminRouteFor(app) !=
      discovery::AdminLaunchRoute::Unsupported) {
    actions.push_back(ActionItem(app::ActionKind::RunAsAdmin,
                                 L"Run as Administrator",
                                 L"Launch elevated · Ctrl+Shift+Enter", target));
  }
  if (app.launchType != app::LaunchType::Shell &&
      (!app.path.empty() || !app.targetPath.empty())) {
    actions.push_back(ActionItem(app::ActionKind::OpenLocation,
                                 L"Open File Location",
                                 L"Show app shortcut or target", target));
  }
  if (!app.path.empty() || !app.targetPath.empty() ||
      !app.launchTarget.empty()) {
    actions.push_back(ActionItem(app::ActionKind::CopyPath, L"Copy Path",
                                 isFile ? L"Copy the full path · Ctrl+C"
                                        : L"Copy app shortcut or target path · Ctrl+C",
                                 target));
  }
  if (!app.id.empty() && app.source != L"quicklink" &&
      app.source != L"file") {
    actions.push_back(ActionItem(app::ActionKind::EditAppAlias,
                                 L"Add or Edit Alias",
                                 L"Choose another search name for this app", target));
  }
  // Indexed files are not filtered by the pinned or hidden app lists, so
  // offer only the undo actions for keys that were saved earlier.
  if (app.source == L"quicklink") {
    AppendInvocationActions(actions, target, settings);
  } else if (HasAppKey(settings.pinnedApps, app)) {
    actions.push_back(ActionItem(app::ActionKind::Unpin, L"Unpin",
                                 L"Remove from pinned apps", target));
  } else if (!isFile) {
    actions.push_back(ActionItem(app::ActionKind::Pin, L"Pin",
                                 L"Keep near the top of results", target));
  }
  if (HasAppKey(settings.hiddenApps, app)) {
    actions.push_back(ActionItem(app::ActionKind::Unhide, L"Unhide",
                                 L"Show in launcher results", target));
  } else if (!isFile) {
    actions.push_back(ActionItem(app::ActionKind::Hide, L"Hide",
                                 L"Remove from launcher results", target));
  }
  return actions;
}

std::vector<app::DisplayItem> BuildHiddenAppActions(
    const std::vector<app::AppEntry>& apps, const app::Settings& settings) {
  std::vector<app::DisplayItem> actions;
  std::set<const app::AppEntry*> listed;
  std::set<std::wstring> listedKeys;
  for (const auto& key : settings.hiddenApps) {
    if (key.empty() || !listedKeys.insert(key).second) continue;
    const auto match = std::find_if(apps.begin(), apps.end(),
                                    [&](const app::AppEntry& entry) {
                                      return AppMatchesKey(entry, key);
                                    });
    app::DisplayItem target;
    auto& targetApp = target.MutableApp();
    if (match != apps.end()) {
      if (!listed.insert(&*match).second) continue;
      targetApp = *match;
    } else {
      // The app is no longer installed or discovered; the key still hides it.
      targetApp.id = key;
      targetApp.name = key;
    }
    std::wstring name = targetApp.name.empty() ? key : targetApp.name;
    actions.push_back(ActionItem(
        app::ActionKind::Unhide, name,
        match != apps.end() ? L"Unhide · show in launcher results again"
                            : L"Unhide · not currently installed or found",
        target));
  }
  return actions;
}

bool CanEndTask(const app::WindowEntry& window, DWORD currentProcessId) {
  if (window.pid == 0 || window.pid == 4 || window.pid == currentProcessId) {
    return false;
  }
  std::wstring stem = window.processName;
  if (stem.empty()) return false;
  if (const auto slash = stem.find_last_of(L"\\/"); slash != std::wstring::npos) {
    stem.erase(0, slash + 1);
  }
  std::transform(stem.begin(), stem.end(), stem.begin(), [](wchar_t ch) {
    return static_cast<wchar_t>(std::towlower(ch));
  });
  if (stem.size() > 4 && stem.ends_with(L".exe")) stem.resize(stem.size() - 4);
  static constexpr std::wstring_view kProtected[] = {
      L"csrss",    L"dwm",         L"explorer", L"feathercast",
      L"fontdrvhost", L"logonui",  L"lsaiso",   L"lsass",
      L"registry", L"services",    L"sihost",   L"smss",
      L"svchost",  L"system",      L"wininit",  L"winlogon",
  };
  return !std::binary_search(std::begin(kProtected), std::end(kProtected),
                             std::wstring_view(stem));
}

bool IsPersonalizableInvocation(const app::DisplayItem& item) {
  const auto& app = item.App();
  return !item.InvocationKey().empty() &&
         (item.IsCommand() || item.IsSnippet() ||
          app.source == L"quicklink" || app.source == L"script" || app.source == L"workspace");
}

bool RequiresConfirmation(const app::DisplayItem& item) {
  const auto* cmd = item.TryCommand();
  if (!cmd) return false;
  const RawCommand* descriptor = !cmd->stableId.empty()
      ? FindRaw(cmd->stableId)
      : FindRaw(cmd->command);
  return descriptor && descriptor->confirmTitle != nullptr;
}

bool RecordsRecentActivation(const app::DisplayItem& item) {
  // Power commands never enter Recent, so the launcher cannot open with
  // "Restart PC" preselected.
  return IsPersonalizableInvocation(item) && !item.IsAction() &&
         !RequiresConfirmation(item);
}

bool ValidateCatalog(std::wstring* error) {
  std::set<std::wstring_view> ids;
  std::set<app::CommandKind> kinds;
  for (const auto& command : kRawCommands) {
    const std::wstring_view id = command.stableId ? command.stableId : L"";
    const std::wstring_view label = command.label ? command.label : L"";
    if (id.empty() || label.empty() || !ids.insert(id).second ||
        !kinds.insert(command.kind).second) {
      if (error) *error = L"Command identifiers, kinds, and labels must be unique.";
      return false;
    }
  }
  return true;
}

}  // namespace feathercast::commands
