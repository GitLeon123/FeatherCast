#include "result_icons.hpp"

namespace feathercast::ui {
namespace {

ResultIcon CapabilityIcon(const std::wstring& id) noexcept {
  if (id == L"timers") return ResultIcon::Clock;
  if (id == L"setting-search") return ResultIcon::Gear;
  if (id == L"clipboard-favorites") return ResultIcon::Clipboard;
  if (id == L"apps") return ResultIcon::AppGrid;
  if (id == L"games") return ResultIcon::Gamepad;
  if (id == L"windows") return ResultIcon::Windows;
  if (id == L"window-management") return ResultIcon::WindowLayout;
  if (id == L"actions") return ResultIcon::Actions;
  if (id == L"calculator") return ResultIcon::Calculator;
  if (id == L"conversions") return ResultIcon::Convert;
  if (id == L"time-utilities") return ResultIcon::Clock;
  if (id == L"uuid") return ResultIcon::Code;
  if (id == L"web-search") return ResultIcon::WebSearch;
  if (id == L"text-utilities") return ResultIcon::Code;
  if (id == L"color-converter") return ResultIcon::Palette;
  if (id == L"run-command") return ResultIcon::Terminal;
  if (id == L"screenshots") return ResultIcon::Copy;
  if (id == L"screen-recording") return ResultIcon::Monitor;
  if (id == L"file-preview") return ResultIcon::Eye;
  if (id == L"emoji") return ResultIcon::Smile;
  if (id == L"symbols") return ResultIcon::Symbols;
  if (id == L"files") return ResultIcon::FolderSearch;
  if (id == L"clipboard") return ResultIcon::Clipboard;
  if (id == L"phone-notifications") return ResultIcon::Phone;
  if (id == L"phone-photos") return ResultIcon::Phone;
  if (id == L"phone-clipboard") return ResultIcon::Phone;
  if (id == L"phone-media") return ResultIcon::PlayPause;
  if (id == L"phone-messages") return ResultIcon::Phone;
  if (id == L"phone-files") return ResultIcon::Folder;
  if (id == L"snippets") return ResultIcon::Document;
  if (id == L"quicklinks") return ResultIcon::Link;
  if (id == L"system-commands") return ResultIcon::Terminal;
  if (id == L"windows-settings") return ResultIcon::Gear;
  if (id == L"plugins") return ResultIcon::Puzzle;
  if (id == L"shortcut") return ResultIcon::Keyboard;
  if (id == L"hidden-apps") return ResultIcon::EyeOff;
  if (id == L"file-actions") return ResultIcon::File;
  if (id == L"keep-awake") return ResultIcon::Monitor;
  if (id == L"empty:more-tools") return ResultIcon::Compass;
  return ResultIcon::App;
}

ResultIcon CommandIcon(app::CommandKind kind) noexcept {
  using app::CommandKind;
  switch (kind) {
    case CommandKind::Timers: return ResultIcon::Clock;
    case CommandKind::OpenPhone:
    case CommandKind::PhoneNotifications:
    case CommandKind::PhonePhotos:
    case CommandKind::PhoneClipboard:
    case CommandKind::FindMyPhone:
    case CommandKind::PhoneMessages: return ResultIcon::Phone;
    case CommandKind::PhoneMedia: return ResultIcon::PlayPause;
    case CommandKind::PhoneFiles: return ResultIcon::Folder;
    case CommandKind::SendFileToPhone: return ResultIcon::Download;
    case CommandKind::CancelPhoneTransfers: return ResultIcon::Close;
    case CommandKind::ManageAutomation: return ResultIcon::Terminal;
    case CommandKind::PhoneScreen: return ResultIcon::Phone;
    case CommandKind::HiddenApps: return ResultIcon::EyeOff;
    case CommandKind::Hibernate: return ResultIcon::Moon;
    case CommandKind::KeepAwake: return ResultIcon::Monitor;
    case CommandKind::Settings: return ResultIcon::Gear;
    case CommandKind::Quit: return ResultIcon::Exit;
    case CommandKind::Restart:
    case CommandKind::RefreshApps: return ResultIcon::Refresh;
    case CommandKind::ClearIconCache:
    case CommandKind::EmptyRecycleBin: return ResultIcon::Trash;
    case CommandKind::ClearRecents: return ResultIcon::HistoryOff;
    case CommandKind::OpenDataFolder: return ResultIcon::FolderGear;
    case CommandKind::OpenLocalDataFolder: return ResultIcon::Database;
    case CommandKind::ReloadExtensions: return ResultIcon::PuzzleRefresh;
    case CommandKind::LockPC: return ResultIcon::Lock;
    case CommandKind::SleepPC: return ResultIcon::Moon;
    case CommandKind::MuteAudio: return ResultIcon::SpeakerOff;
    case CommandKind::ShutDown: return ResultIcon::Power;
    case CommandKind::RestartPC: return ResultIcon::PowerRefresh;
    case CommandKind::ClearClipboardHistory: return ResultIcon::ClipboardOff;
    case CommandKind::OpenSnippetsFile: return ResultIcon::Document;
    case CommandKind::ReloadSnippets: return ResultIcon::DocumentRefresh;
    case CommandKind::OpenThemeFile: return ResultIcon::Palette;
    case CommandKind::ReloadTheme: return ResultIcon::PaletteRefresh;
    case CommandKind::CheckForUpdates: return ResultIcon::Download;
    case CommandKind::ClipboardHistory: return ResultIcon::Clipboard;
    case CommandKind::EmojiPicker: return ResultIcon::Smile;
    case CommandKind::Games: return ResultIcon::Gamepad;
    case CommandKind::DiscoverFeatherCast: return ResultIcon::Compass;
    case CommandKind::VolumeControl: return ResultIcon::Sliders;
    case CommandKind::VolumeUp: return ResultIcon::SpeakerPlus;
    case CommandKind::VolumeDown: return ResultIcon::SpeakerMinus;
    case CommandKind::MediaPlayPause: return ResultIcon::PlayPause;
    case CommandKind::MediaNext: return ResultIcon::NextTrack;
    case CommandKind::MediaPrevious: return ResultIcon::PreviousTrack;
    case CommandKind::ShowDesktop: return ResultIcon::Monitor;
    case CommandKind::GenerateUuid: return ResultIcon::Code;
    case CommandKind::ScreenshotFullscreen:
    case CommandKind::ScreenshotRegion: return ResultIcon::Copy;
    case CommandKind::RecordFullscreen:
    case CommandKind::RecordRegion: return ResultIcon::Monitor;
  }
  return ResultIcon::App;
}

ResultIcon ActionIcon(app::ActionKind kind) noexcept {
  using app::ActionKind;
  switch (kind) {
    case ActionKind::PinClipboard: return ResultIcon::Pin;
    case ActionKind::UnpinClipboard: return ResultIcon::PinOff;
    case ActionKind::Open: return ResultIcon::ExternalLink;
    case ActionKind::Preview: return ResultIcon::Eye;
    case ActionKind::RunAsAdmin: return ResultIcon::Shield;
    case ActionKind::OpenLocation: return ResultIcon::Folder;
    case ActionKind::CopyPath:
    case ActionKind::CopyText: return ResultIcon::Copy;
    case ActionKind::Pin:
    case ActionKind::PinInvocation: return ResultIcon::Pin;
    case ActionKind::Unpin:
    case ActionKind::UnpinInvocation: return ResultIcon::PinOff;
    case ActionKind::Hide: return ResultIcon::EyeOff;
    case ActionKind::Unhide: return ResultIcon::Eye;
    case ActionKind::Switch: return ResultIcon::Windows;
    case ActionKind::Minimize: return ResultIcon::Minimize;
    case ActionKind::MaximizeRestore: return ResultIcon::Maximize;
    case ActionKind::CloseWindow: return ResultIcon::Close;
    case ActionKind::MoveWindowLeftHalf: return ResultIcon::WindowLeft;
    case ActionKind::MoveWindowRightHalf: return ResultIcon::WindowRight;
    case ActionKind::MoveWindowTopHalf: return ResultIcon::WindowTop;
    case ActionKind::MoveWindowBottomHalf: return ResultIcon::WindowBottom;
    case ActionKind::MoveWindowLeftThird: return ResultIcon::WindowLeft;
    case ActionKind::MoveWindowCenterThird: return ResultIcon::Center;
    case ActionKind::MoveWindowRightThird: return ResultIcon::WindowRight;
    case ActionKind::MoveWindowTopLeft: return ResultIcon::WindowTop;
    case ActionKind::MoveWindowTopRight: return ResultIcon::WindowTop;
    case ActionKind::MoveWindowBottomLeft: return ResultIcon::WindowBottom;
    case ActionKind::MoveWindowBottomRight: return ResultIcon::WindowBottom;
    case ActionKind::CenterWindow: return ResultIcon::Center;
    case ActionKind::ArrangeWindow: return ResultIcon::WindowLayout;
    case ActionKind::MoveWindowPreviousDisplay:
    case ActionKind::MoveWindowNextDisplay: return ResultIcon::MultiMonitor;
    case ActionKind::EditAppAlias:
    case ActionKind::EditAlias: return ResultIcon::Edit;
    case ActionKind::PasteText: return ResultIcon::Clipboard;
    case ActionKind::DismissPhoneNotification: return ResultIcon::Close;
    case ActionKind::OpenPhonePhoto: return ResultIcon::ExternalLink;
    case ActionKind::SavePhonePhoto:
    case ActionKind::SavePhoneFile: return ResultIcon::Download;
    case ActionKind::OpenPhoneFile: return ResultIcon::ExternalLink;
    case ActionKind::PhoneNotificationAction: return ResultIcon::Actions;
    case ActionKind::ReplyToPhoneNotification: return ResultIcon::Edit;
    case ActionKind::SendToPhone: return ResultIcon::Phone;
    case ActionKind::None: return ResultIcon::Actions;
    case ActionKind::ResetRanking: return ResultIcon::HistoryOff;
    case ActionKind::ConfigureCommandShortcut: return ResultIcon::Keyboard;
    case ActionKind::DeleteClipboard: return ResultIcon::Trash;
    case ActionKind::EndTask: return ResultIcon::Close;
    case ActionKind::ToggleAlwaysOnTop: return ResultIcon::Pin;
    case ActionKind::CopyFile: return ResultIcon::Copy;
    case ActionKind::ShowProperties: return ResultIcon::Gear;
    case ActionKind::OpenWith: return ResultIcon::ExternalLink;
    case ActionKind::ManageHiddenApps: return ResultIcon::EyeOff;
  }
  return ResultIcon::Actions;
}

}  // namespace

ResultIcon ResolveResultIcon(const app::DisplayItem& item) noexcept {
  if (item.IsSectionExpander()) return ResultIcon::Actions;
  if (item.HasTimer()) return ResultIcon::Clock;
  if (item.HasSetting()) return ResultIcon::Gear;
  if (const auto* cap = item.TryCapability()) {
    return CapabilityIcon(cap->stableId);
  }
  if (const auto* cmd = item.TryCommand()) return CommandIcon(cmd->command);
  if (const auto* act = item.TryAction()) return ActionIcon(act->action);
  if (item.IsCalculator()) return ResultIcon::Calculator;
  if (item.IsConversion()) return ResultIcon::Convert;
  if (item.IsWebSearch()) return ResultIcon::WebSearch;
  if (item.IsExtension()) return ResultIcon::Puzzle;
  if (item.IsSnippet()) return ResultIcon::Document;
  if (item.IsClipboard()) return ResultIcon::Clipboard;
  if (const auto* phone = item.TryPhone()) {
    using app::PhoneItemKind;
    switch (phone->kind) {
      case PhoneItemKind::Clip: return ResultIcon::Clipboard;
      case PhoneItemKind::Media:
        if (phone->id == L"next") return ResultIcon::NextTrack;
        if (phone->id == L"prev") return ResultIcon::PreviousTrack;
        if (phone->id == L"vol-up") return ResultIcon::SpeakerPlus;
        if (phone->id == L"vol-down") return ResultIcon::SpeakerMinus;
        return ResultIcon::PlayPause;
      case PhoneItemKind::File:
        return phone->directory ? ResultIcon::Folder : ResultIcon::File;
      case PhoneItemKind::SmsMessage: return ResultIcon::Document;
      case PhoneItemKind::Compose: return ResultIcon::Edit;
      case PhoneItemKind::Call:
        return phone->id == L"reject" ? ResultIcon::Close : ResultIcon::SpeakerOff;
      default: return ResultIcon::Phone;
    }
  }
  if (item.IsRunCommand()) return ResultIcon::Terminal;
  if (item.IsSymbol()) return ResultIcon::Symbols;
  if (const auto* utility = item.TryUtility()) {
    switch (utility->kind) {
      case app::UtilityKind::LocalTime: return ResultIcon::Clock;
      case app::UtilityKind::LocalDate: return ResultIcon::Calendar;
      case app::UtilityKind::IsoWeek: return ResultIcon::CalendarWeek;
      case app::UtilityKind::UnixTime: return ResultIcon::Code;
      case app::UtilityKind::Text: return ResultIcon::Code;
      case app::UtilityKind::Color: return ResultIcon::Palette;
    }
  }
  if (item.IsWindow()) return ResultIcon::Windows;
  const auto& app = item.App();
  if (app.isGame) return ResultIcon::Gamepad;
  if (app.source == L"quicklink") return ResultIcon::Link;
  if (app.source == L"script") return ResultIcon::Terminal;
  if (app.source == L"workspace") return ResultIcon::WindowLayout;
  if (app.source == L"file") {
    return app.fileIsDirectory ? ResultIcon::Folder : ResultIcon::File;
  }
  if (app.source == L"system-folder") return ResultIcon::Folder;
  if (app.source == L"windows-settings") return ResultIcon::Gear;
  return ResultIcon::App;
}

}  // namespace feathercast::ui
