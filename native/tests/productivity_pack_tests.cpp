#include "capability_catalog.hpp"
#include "clock_utilities.hpp"
#include "audio_volume.hpp"
#include "capture_service.hpp"
#include "screenshot_rasterizer.hpp"
#include "command_catalog.hpp"
#include "command_hotkeys.hpp"
#include "core.hpp"
#include "network_client.hpp"
#include "search_pipeline.hpp"
#include "shortcut.hpp"
#include "test_framework.hpp"
#include "system_settings.hpp"
#include "ui_state.hpp"
#include "window_layout.hpp"
#include "uuid_utilities.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

namespace {

using feathercast::window_layout::Layout;
using feathercast::window_layout::Rect;

bool HasAction(const std::vector<feathercast::app::DisplayItem>& actions,
               feathercast::app::ActionKind kind) {
  return std::any_of(actions.begin(), actions.end(), [&](const auto& item) {
    return item.IsAction() && item.ActionKindValue() == kind;
  });
}

void AssertTextActions(const feathercast::app::DisplayItem& item,
                       const std::wstring& expectedValue) {
  const auto actions = feathercast::commands::BuildActions(
      item, feathercast::app::Settings{});
  assert(actions.size() == (item.IsClipboard() ? 4 : (item.IsSnippet() ? 5 : 2)));
  assert(actions[0].ActionKindValue() == feathercast::app::ActionKind::CopyText);
  assert(actions[0].commandDetail.find(L"Ctrl+C") != std::wstring::npos);
  assert(actions[1].ActionKindValue() == feathercast::app::ActionKind::PasteText);
  for (const auto& action : actions) {
    const auto kind = action.ActionKindValue();
    const auto& target = action.ActionTargetValue();
    if (kind == feathercast::app::ActionKind::PinClipboard ||
        kind == feathercast::app::ActionKind::DeleteClipboard) {
      assert(std::get<feathercast::app::ClipboardEntry>(target).text == expectedValue);
      continue;
    }
    if (kind == feathercast::app::ActionKind::EditAlias ||
        kind == feathercast::app::ActionKind::ResetRanking ||
        kind == feathercast::app::ActionKind::PinInvocation) {
      const auto* aliasTarget =
          std::get_if<feathercast::app::AliasTarget>(&target);
      assert(aliasTarget && aliasTarget->invocationKey == item.InvocationKey());
      continue;
    }
    const auto* payload =
        std::get_if<feathercast::app::TextActionPayload>(&target);
    assert(payload && payload->value == expectedValue);
  }
}

// Loading saved command shortcuts keeps every chord that is still free when
// another app holds one of them; editing stays all-or-nothing.
void TestCommandHotKeysSkipTakenChords() {
  const auto spec = [](const wchar_t* text) {
    return feathercast::shortcut::ToHotKeySpec(
        feathercast::shortcut::ParseShortcut(text));
  };
  const auto takenChord = spec(L"Ctrl+Alt+Shift+F11");
  const auto freeChord = spec(L"Ctrl+Alt+Shift+F12");
  // Another program may own the probe chord on this machine.
  if (!RegisterHotKey(nullptr, 0x2F00, freeChord.modifiers, freeChord.vk)) return;
  UnregisterHotKey(nullptr, 0x2F00);
  if (!RegisterHotKey(nullptr, 0x2F01, takenChord.modifiers, takenChord.vk)) return;

  const std::map<std::wstring, std::wstring> saved = {
      {L"show-desktop", L"Ctrl+Alt+Shift+F12"},
      {L"volume-up", L"Ctrl+Alt+Shift+F11"},
  };
  {
    feathercast::commands::HotKeys hotKeys;
    const auto error = hotKeys.AssignAvailable(nullptr, saved);
    assert(error && error->find(L"F11") != std::wstring::npos);
    bool showDesktop = false;
    for (int id = 0x3000; id < 0x3002; ++id) {
      if (hotKeys.Find(id) == feathercast::app::CommandKind::ShowDesktop) showDesktop = true;
    }
    assert(showDesktop);
    // The free chord is now held by HotKeys.
    assert(!RegisterHotKey(nullptr, 0x2F00, freeChord.modifiers, freeChord.vk));

    // A transactional edit that hits the taken chord keeps what was active.
    assert(hotKeys.Assign(nullptr, {{L"volume-up", L"Ctrl+Alt+Shift+F11"}}));
    assert(hotKeys.Find(0x3000) == feathercast::app::CommandKind::ShowDesktop);
  }
  UnregisterHotKey(nullptr, 0x2F01);
}

const feathercast::app::DisplayItem* FindAction(
    const std::vector<feathercast::app::DisplayItem>& actions,
    feathercast::app::ActionKind kind) {
  const auto found = std::find_if(actions.begin(), actions.end(), [&](const auto& item) {
    return item.IsAction() && item.ActionKindValue() == kind;
  });
  return found == actions.end() ? nullptr : &*found;
}

// Clipboard delete, file actions, window task actions, hidden app listing,
// and the Ctrl+C hints that the actions panel shows.
void TestResultActionAdditions() {
  using feathercast::app::ActionKind;
  const feathercast::app::Settings noSettings;

  feathercast::app::DisplayItem clip;
  clip.MutableClipboardPayload().entry = {L"42", L"secret", L"secret", 1, false};
  const auto clipActions = feathercast::commands::BuildActions(clip, noSettings);
  const auto* remove = FindAction(clipActions, ActionKind::DeleteClipboard);
  assert(remove && remove->CommandName() == L"Delete Entry");
  assert(remove->commandDetail.find(L"Ctrl+Delete") != std::wstring::npos);
  assert(std::get<feathercast::app::ClipboardEntry>(remove->ActionTargetValue()).id == L"42");

  feathercast::app::DisplayItem file;
  {
    auto& f = file.MutableApp();
    f.id = L"file:C:\\Docs\\report.txt";
    f.name = L"report.txt";
    f.path = L"C:\\Docs\\report.txt";
    f.launchTarget = f.path;
    f.source = L"file";
    f.launchType = feathercast::app::LaunchType::Exe;
  }
  auto fileActions = feathercast::commands::BuildActions(file, noSettings);
  assert(HasAction(fileActions, ActionKind::OpenWith));
  assert(HasAction(fileActions, ActionKind::ShowProperties));
  const auto* copyFile = FindAction(fileActions, ActionKind::CopyFile);
  assert(copyFile && copyFile->CommandName() == L"Copy File");
  const auto* copyPath = FindAction(fileActions, ActionKind::CopyPath);
  assert(copyPath && copyPath->commandDetail.find(L"Ctrl+C") != std::wstring::npos);
  assert(!HasAction(fileActions, ActionKind::Pin));
  assert(!HasAction(fileActions, ActionKind::Hide));
  assert(!HasAction(fileActions, ActionKind::Unpin));
  assert(!HasAction(fileActions, ActionKind::Unhide));
  // Keys saved by older versions can still be removed.
  feathercast::app::Settings stale;
  stale.pinnedApps = {file.App().id};
  stale.hiddenApps = {file.App().path};
  fileActions = feathercast::commands::BuildActions(file, stale);
  assert(HasAction(fileActions, ActionKind::Unpin));
  assert(HasAction(fileActions, ActionKind::Unhide));
  file.MutableApp().fileIsDirectory = true;
  fileActions = feathercast::commands::BuildActions(file, noSettings);
  assert(!HasAction(fileActions, ActionKind::OpenWith));
  copyFile = FindAction(fileActions, ActionKind::CopyFile);
  assert(copyFile && copyFile->CommandName() == L"Copy Folder");
  assert(HasAction(fileActions, ActionKind::ShowProperties));

  feathercast::app::DisplayItem app;
  {
    auto& a = app.MutableApp();
    a.id = L"app:test";
    a.name = L"Test App";
    a.source = L"start-menu";
    a.launchType = feathercast::app::LaunchType::Exe;
    a.launchTarget = L"C:\\Apps\\Test App.exe";
  }
  const auto appActions = feathercast::commands::BuildActions(app, noSettings);
  assert(HasAction(appActions, ActionKind::Pin));
  assert(HasAction(appActions, ActionKind::Hide));
  assert(!HasAction(appActions, ActionKind::CopyFile));
  assert(!HasAction(appActions, ActionKind::OpenWith));

  // End Task is refused for FeatherCast and for processes Windows needs.
  feathercast::app::WindowEntry window;
  window.pid = 4242;
  window.processName = L"notepad";
  assert(feathercast::commands::CanEndTask(window, 1));
  assert(!feathercast::commands::CanEndTask(window, 4242));
  for (const auto* name : {L"explorer", L"Explorer.EXE", L"csrss", L"dwm",
                           L"winlogon", L"svchost", L"FeatherCast", L"lsass"}) {
    window.processName = name;
    assert(!feathercast::commands::CanEndTask(window, 1));
  }
  window.processName.clear();
  assert(!feathercast::commands::CanEndTask(window, 1));
  window.processName = L"notepad";
  window.pid = 0;
  assert(!feathercast::commands::CanEndTask(window, 1));
  window.pid = 4;
  assert(!feathercast::commands::CanEndTask(window, 1));

  // The Always on Top label follows the live WS_EX_TOPMOST style.
  const HWND topmost = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW, L"STATIC",
                                       L"FeatherCast topmost test", WS_POPUP,
                                       0, 0, 10, 10, nullptr, nullptr, nullptr, nullptr);
  assert(topmost);
  feathercast::app::DisplayItem windowItem;
  {
    auto& win = windowItem.MutableWindow();
    win.hwnd = topmost;
    win.pid = GetCurrentProcessId();
    win.name = L"FeatherCast topmost test";
    win.processName = L"feathercastproductivitypacktests";
  }
  auto windowActions = feathercast::commands::BuildActions(windowItem, noSettings);
  const auto* onTop = FindAction(windowActions, ActionKind::ToggleAlwaysOnTop);
  assert(onTop && onTop->CommandName() == L"Turn Off Always on Top");
  // The test process is the current process, so End Task is not offered.
  assert(!HasAction(windowActions, ActionKind::EndTask));
  assert(SetWindowPos(topmost, HWND_NOTOPMOST, 0, 0, 0, 0,
                      SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE));
  windowActions = feathercast::commands::BuildActions(windowItem, noSettings);
  onTop = FindAction(windowActions, ActionKind::ToggleAlwaysOnTop);
  assert(onTop && onTop->CommandName() == L"Always on Top");
  windowItem.MutableWindow().pid = GetCurrentProcessId() + 1;
  windowActions = feathercast::commands::BuildActions(windowItem, noSettings);
  const auto* endTask = FindAction(windowActions, ActionKind::EndTask);
  assert(endTask && std::get_if<feathercast::app::WindowEntry>(&endTask->ActionTargetValue()));
  DestroyWindow(topmost);

  // Hidden apps resolve to known apps, list unknown keys, and de-duplicate.
  std::vector<feathercast::app::AppEntry> apps(2);
  apps[0].id = L"app:alpha";
  apps[0].name = L"Alpha";
  apps[0].path = L"C:\\Alpha.lnk";
  apps[1].id = L"app:beta";
  apps[1].name = L"Beta";
  feathercast::app::Settings hidden;
  hidden.hiddenApps = {L"app:alpha", L"C:\\Alpha.lnk", L"app:gone", L"app:gone", L""};
  const auto hiddenActions = feathercast::commands::BuildHiddenAppActions(apps, hidden);
  assert(hiddenActions.size() == 2);
  assert(hiddenActions[0].ActionKindValue() == ActionKind::Unhide);
  assert(hiddenActions[0].CommandName() == L"Alpha");
  assert(std::get<feathercast::app::AppEntry>(hiddenActions[0].ActionTargetValue()).id == L"app:alpha");
  assert(hiddenActions[1].CommandName() == L"app:gone");
  assert(std::get<feathercast::app::AppEntry>(hiddenActions[1].ActionTargetValue()).id == L"app:gone");
  assert(feathercast::commands::BuildHiddenAppActions(apps, noSettings).empty());

  // The command catalog offers the new system commands.
  const auto* hibernate = feathercast::commands::Find(feathercast::app::CommandKind::Hibernate);
  assert(hibernate && hibernate->confirmation);
  assert(feathercast::commands::Find(feathercast::app::CommandKind::KeepAwake));
  assert(feathercast::commands::Find(feathercast::app::CommandKind::HiddenApps));

  // Non-app items (section expanders, phone items, timers, settings) must not
  // fall through into app actions in BuildActions.
  {
    feathercast::app::DisplayItem expander;
    {
      auto& exp = expander.MutableSectionExpander();
      exp.sectionTitle = L"Apps";
      exp.hiddenResultCount = 3;
    }
    assert(feathercast::commands::BuildActions(expander, noSettings).empty());

    feathercast::app::DisplayItem phoneItem;
    phoneItem.MutablePhone();
    assert(feathercast::commands::BuildActions(phoneItem, noSettings).empty());

    feathercast::app::DisplayItem timerItem;
    timerItem.MutableTimer().request = feathercast::timers::Request{
        feathercast::timers::Action::Open, 1};
    assert(feathercast::commands::BuildActions(timerItem, noSettings).empty());

    feathercast::app::DisplayItem settingItem;
    settingItem.MutableSetting().settingId = L"appearance.animations";
    assert(feathercast::commands::BuildActions(settingItem, noSettings).empty());
  }

  // FreeCommandCatalogMemory preserves pointer/reference stability for callers
  // holding Find()/Catalog() results across threads.
  const auto* volumeBefore = feathercast::commands::Find(L"volume-up");
  assert(volumeBefore ==
         feathercast::commands::Find(feathercast::app::CommandKind::VolumeUp));
  feathercast::commands::FreeCommandCatalogMemory();
  assert(feathercast::commands::Find(L"volume-up") == volumeBefore);
  assert(volumeBefore->stableId == L"volume-up");
  assert(!feathercast::commands::Catalog().empty());

  // "Search symbols" capability seeds ":arrow" (required by symbol search),
  // and FreeCapabilityMemory releases only the prepared search cache without
  // invalidating pointers into Catalog() or concurrent Search() results.
  const auto& capCatalog = feathercast::capabilities::Catalog();
  const auto symCap = std::find_if(capCatalog.begin(), capCatalog.end(),
                                   [](const auto& c) { return c.stableId == L"symbols"; });
  assert(symCap != capCatalog.end());
  const auto* symCapPtr = &*symCap;
  assert(symCapPtr->example == L":arrow");
  assert(symCapPtr->action.kind == feathercast::app::CapabilityActionKind::SeedQuery);
  assert(symCapPtr->action.query == L":arrow");
  const auto capHitsBefore = feathercast::capabilities::Search(L"unicode");
  assert(std::find(capHitsBefore.begin(), capHitsBefore.end(), symCapPtr) !=
         capHitsBefore.end());
  feathercast::capabilities::FreeCapabilityMemory();
  assert(symCapPtr->stableId == L"symbols");
  assert(&feathercast::capabilities::Catalog() == &capCatalog);
  const auto capHits = feathercast::capabilities::Search(L"unicode");
  assert(!capHits.empty());
  assert(std::find(capHits.begin(), capHits.end(), symCapPtr) != capHits.end());
}

}  // namespace

int main() {
  using feathercast::ui::CapturePhase;
  using feathercast::ui::CaptureKey;
  using feathercast::ui::CaptureKeyboardResult;
  using feathercast::ui::CaptureShortcutTarget;
  using feathercast::ui::CaptureUiController;
  using feathercast::ui::CaptureUiState;
  using feathercast::ui::PixelPoint;
  using feathercast::ui::PixelRect;

  TestCommandHotKeysSkipTakenChords();
  TestResultActionAdditions();

  {
    const auto printScreen = feathercast::shortcut::ParseShortcut(L"Print Screen");
    assert(printScreen.valid && printScreen.vk == VK_SNAPSHOT);
    assert(printScreen.display == L"Print Screen");
    assert(!feathercast::shortcut::ToHotKeySpec(printScreen).supported);

    feathercast::shortcut::ShortcutRecorder recorder;
    const auto recorded = recorder.Handle(VK_SNAPSHOT, true, false);
    assert(recorded.done && recorded.shortcut == L"Print Screen");

    feathercast::shortcut::ShortcutRuntime runtime;
    const auto down = runtime.Handle(printScreen, VK_SNAPSHOT, true, false, {});
    assert(down.consume && down.toggle);
    const auto up = runtime.Handle(printScreen, VK_SNAPSHOT, false, true, {});
    assert(up.consume && !up.toggle);
  }

  CaptureUiState capture;
  assert(CaptureUiController::Begin(
      capture, CaptureShortcutTarget::ScreenshotRegion));
  assert(capture.phase == CapturePhase::SelectingScreenshot);
  assert(!CaptureUiController::Begin(
      capture, CaptureShortcutTarget::RecordFullscreen));
  assert(CaptureUiController::BeginSelection(capture, PixelPoint{100, 80}));
  assert(CaptureUiController::UpdateSelection(capture, PixelPoint{-50, -20}));
  assert(CaptureUiController::SelectionRect(capture) ==
         (PixelRect{-50, -20, 100, 80}));
  assert(CaptureUiController::FinishSelection(capture, PixelPoint{-60, 90}));
  assert(capture.phase == CapturePhase::StartingScreenshot);
  assert(CaptureUiController::Complete(capture));
  assert(CaptureUiController::Complete(capture));
  assert(capture.phase == CapturePhase::Idle &&
         capture.target == CaptureShortcutTarget::None);

  assert(CaptureUiController::Begin(
      capture, CaptureShortcutTarget::RecordRegion));
  assert(CaptureUiController::CancelSelection(capture));
  assert(CaptureUiController::CancelSelection(capture));
  assert(capture.phase == CapturePhase::Idle);

  assert(CaptureUiController::Begin(
      capture, CaptureShortcutTarget::RecordFullscreen));
  assert(capture.phase == CapturePhase::StartingRecording);
  assert(!CaptureUiController::RecordingControlsEnabled(capture));
  assert(!CaptureUiController::Pause(capture));
  assert(CaptureUiController::RecordingStarted(capture));
  assert(CaptureUiController::RecordingStarted(capture));
  // Starting a recording must not take the keyboard from the recorded app.
  assert(!CaptureUiController::RecordingControlsEnabled(capture));
  assert(CaptureUiController::RecordingControlsAvailable(capture));
  capture.controlFocusActive = true;
  assert(CaptureUiController::RecordingControlsEnabled(capture));
  assert(CaptureUiController::NextControlFocus(0) == 1);
  assert(CaptureUiController::NextControlFocus(1) == 0);
  assert(CaptureUiController::NextControlFocus(0, true) == 1);
  assert(CaptureUiController::NextControlFocus(1, true) == 0);
  assert(CaptureUiController::AddElapsed(capture, 1000));
  assert(CaptureUiController::Pause(capture));
  assert(CaptureUiController::Pause(capture));
  assert(!CaptureUiController::AddElapsed(capture, 500));
  assert(CaptureUiController::Resume(capture));
  assert(CaptureUiController::Resume(capture));
  assert(CaptureUiController::AddElapsed(capture, 250));
  assert(capture.elapsedMilliseconds == 1250);
  CaptureUiController::SetControlFocus(capture, 9);
  CaptureUiController::SetControlHover(capture, -9);
  assert(capture.controlFocus == 1 && capture.controlHover == -1);
  assert(CaptureUiController::Stop(capture));
  assert(CaptureUiController::Stop(capture));
  assert(capture.phase == CapturePhase::Stopping);
  assert(!CaptureUiController::RecordingControlsEnabled(capture));
  assert(!CaptureUiController::Resume(capture));
  assert(CaptureUiController::Complete(capture));
  assert(capture.phase == CapturePhase::Idle &&
         capture.elapsedMilliseconds == 0);

  assert(CaptureUiController::Begin(
      capture, CaptureShortcutTarget::ScreenshotFullscreen));
  assert(!CaptureUiController::RecordingStarted(capture));
  assert(CaptureUiController::Fail(capture));
  assert(CaptureUiController::Fail(capture));
  assert(capture.phase == CapturePhase::Idle);

  {
    using namespace feathercast::screenshot;
    using ScreenshotRect = feathercast::screenshot::Rect;
    for (const auto [width, height] : std::vector<std::pair<float, float>>{
             {280.0f, 384.0f}, {683.0f, 384.0f}, {1366.0f, 768.0f}}) {
      const auto layout = BuildToolbarLayout(width, height);
      assert(layout.buttons.size() == 22);
      assert(layout.buttons[19].action == ToolbarAction::Copy);
      assert(layout.buttons[20].action == ToolbarAction::SaveCopy);
      assert(layout.buttons[21].action == ToolbarAction::Cancel);
      assert(std::wstring(ToolbarActionAccessibleName(ToolbarAction::Save)) == L"Save (Ctrl+S)");
      assert(std::wstring(ToolbarActionAccessibleName(ToolbarAction::Redo)) == L"Redo (Ctrl+Y)");
      assert(std::wstring(ToolbarActionHint(ToolbarAction::Save)).find(L"Pictures\\FeatherCast") != std::wstring::npos);
      assert(layout.rows > 0);
      assert(layout.bar.left >= 0.0f && layout.bar.right <= width &&
             layout.bar.top >= 0.0f && layout.bar.bottom <= height);
      assert(layout.footer.left >= 0.0f && layout.footer.right <= width &&
             layout.footer.top >= 0.0f && layout.footer.bottom <= height);
      for (const auto& button : layout.buttons) {
        assert(button.rect.left >= 0.0f && button.rect.right <= width);
        assert(button.rect.top >= 0.0f && button.rect.bottom <= height);
        assert(button.rect.right > button.rect.left);
        assert(button.rect.bottom > button.rect.top);
        assert(ToolbarContains(
            button, {button.rect.left + 0.01f, button.rect.top + 0.01f}));
        assert(!ToolbarContains(button, {button.rect.right, button.rect.bottom}));
      }
      std::vector<bool> enabled(layout.buttons.size(), false);
      enabled[0] = true;
      enabled[2] = true;
      const auto focusOrder = ToolbarFocusableIndices(layout, enabled);
      assert((focusOrder == std::vector<int>{0, 2}));
    }

    assert(PixelToDip(ScreenshotRect{-1920, -200, -1600, 200},
                      {-1920, -200}, 2.0f) ==
           (DipRect{0.0f, 0.0f, 160.0f, 200.0f}));
    assert(DipToPixel(DipRect{0.0f, 0.0f, 160.0f, 200.0f},
                      {-1920, -200}, 2.0f) ==
           (ScreenshotRect{-1920, -200, -1600, 200}));

    EditorState keyboardEditor;
    assert(EditorController::Begin(keyboardEditor, {0, 0, 500, 400}));
    assert(EditorController::HandleKeyboard(keyboardEditor, EditorKey::Right) ==
           KeyboardResult::Moved);
    const ScreenshotRect movedSelection = *keyboardEditor.selection;
    assert(movedSelection.left == 91 && movedSelection.Width() == 320);
    assert(EditorController::HandleKeyboard(keyboardEditor, EditorKey::Right,
                                             true) == KeyboardResult::Moved);
    assert(keyboardEditor.selection->Width() == movedSelection.Width() + 1);
    assert(EditorController::HandleKeyboard(keyboardEditor, EditorKey::Down,
                                             false, true) == KeyboardResult::Moved);
    assert(keyboardEditor.selection->top == movedSelection.top + 10);
    assert(EditorController::HandleKeyboard(keyboardEditor, EditorKey::Enter) ==
           KeyboardResult::Confirmed);
    assert(keyboardEditor.phase == Phase::Editing);
    assert(AnnotationTextBounds(
               Annotation{Tool::Text, {10, 20, 110, 60}, {}, L"Note", {}, 2,
                           24, L"Segoe UI"}) ==
           (ScreenshotRect{12, 22, 108, 58}));

    CaptureUiState keyboardCapture;
    assert(CaptureUiController::Begin(
        keyboardCapture, CaptureShortcutTarget::ScreenshotRegion,
        {0, 0, 500, 400}));
    assert(CaptureUiController::HandleSelectionKey(
               keyboardCapture, CaptureKey::Left) ==
           CaptureKeyboardResult::Moved);
    const auto captureSelection = CaptureUiController::SelectionRect(
        keyboardCapture);
    assert(captureSelection && captureSelection->Width() == 320);
    assert(CaptureUiController::HandleSelectionKey(
               keyboardCapture, CaptureKey::Down, true) ==
           CaptureKeyboardResult::Moved);
    assert(CaptureUiController::HandleSelectionKey(
               keyboardCapture, CaptureKey::Enter) ==
           CaptureKeyboardResult::Confirmed);
    assert(keyboardCapture.phase == CapturePhase::StartingScreenshot);
  }

  using feathercast::capture::CaptureOperation;
  using CaptureRect = feathercast::capture::PixelRect;

  const CaptureRect normalized =
      feathercast::capture::NormalizeRect({100, 80, -50, -20});
  assert(normalized.left == -50 && normalized.top == -20 &&
         normalized.right == 100 && normalized.bottom == 80);

  const auto leftSlice = feathercast::capture::IntersectRects(
      {-2000, -100, 100, 1200}, {-1920, -200, 0, 1080});
  const auto rightSlice = feathercast::capture::IntersectRects(
      {-2000, -100, 100, 1200}, {0, 0, 1920, 1080});
  assert(leftSlice && leftSlice->left == -1920 && leftSlice->top == -100 &&
         leftSlice->right == 0 && leftSlice->bottom == 1080);
  assert(rightSlice && rightSlice->left == 0 && rightSlice->top == 0 &&
         rightSlice->right == 100 && rightSlice->bottom == 1080);
  assert(!feathercast::capture::IntersectRects(
      {1920, 0, 3000, 500}, {0, 0, 1920, 1080}));
  assert(!feathercast::capture::IntersectRects(
      {1920, 0, 3000, 500}, {1920, 500, 3000, 1580}));
  assert(!feathercast::capture::IntersectRects(
      {0, 0, 100, 100}, {100, 0, 200, 100}));

  assert((feathercast::capture::EvenRecordingSize({0, 0, 100, 100}) ==
          std::pair<std::uint32_t, std::uint32_t>{100, 100}));
  assert((feathercast::capture::EvenRecordingSize({101, 99, 0, 0}) ==
          std::pair<std::uint32_t, std::uint32_t>{102, 100}));
  assert(feathercast::capture::RecordingTimestamp(0) ==
         std::chrono::nanoseconds::zero());
  assert(feathercast::capture::RecordingTimestamp(30) ==
         std::chrono::seconds(1));
  assert(feathercast::capture::RecordingTimestamp(31) >
         feathercast::capture::RecordingTimestamp(30));
  assert(feathercast::capture::RecordingTimestamp(60) ==
         std::chrono::seconds(2));
  {
    // Sample times follow the capture clock relative to the start and skip
    // paused intervals; they never repeat or go backwards.
    feathercast::capture::RecordingClock clock(1000);  // 1 tick = 1 ms
    assert(clock.SampleTime(5000) == 0);
    assert(clock.Elapsed(5000) == std::chrono::nanoseconds::zero());
    clock.Start(1000);
    assert(clock.SampleTime(1000) == 0);
    assert(clock.SampleTime(1000) == 1);
    assert(clock.SampleTime(1100) == 1'000'000);
    clock.Pause(1200);
    assert(clock.Paused());
    assert(clock.Elapsed(1700) == std::chrono::milliseconds(200));
    clock.Pause(1300);  // a second pause keeps the original start
    clock.Resume(1700);
    assert(!clock.Paused());
    assert(clock.SampleTime(1800) == 3'000'000);
    assert(clock.Elapsed(1800) == std::chrono::milliseconds(300));
    clock.Resume(1900);  // resuming twice has no effect
    assert(clock.SampleTime(1700) == 3'000'001);
    assert(clock.SampleTime(2000) == 5'000'000);
    feathercast::capture::RecordingClock coarse(3);
    coarse.Start(0);
    assert(coarse.SampleTime(1) == 3'333'333);
    assert(coarse.SampleTime(3) == 10'000'000);
  }
  {
    // Stop() while the screenshot editor owns the draft must cancel it
    // instead of leaving the service in Stopping with no worker to finish.
    using namespace feathercast::capture;
    std::mutex eventsMutex;
    std::condition_variable eventsChanged;
    std::vector<CaptureEventKind> events;
    CaptureService service([&](CaptureEvent event) {
      std::lock_guard lock(eventsMutex);
      events.push_back(event.kind);
      eventsChanged.notify_all();
    });
    const auto waitForPreparation = [&] {
      std::unique_lock lock(eventsMutex);
      eventsChanged.wait_for(lock, std::chrono::seconds(10), [&] {
        return std::any_of(events.begin(), events.end(), [](auto kind) {
          return kind == CaptureEventKind::ScreenshotReady ||
                 kind == CaptureEventKind::Failed;
        });
      });
    };
    assert(service.PrepareScreenshot({0, 0, 32, 32}));
    waitForPreparation();
    // Desktop capture can be unavailable on headless agents; the state
    // machine checks only apply when a draft was produced.
    if (service.State() == CaptureState::ScreenshotEditing) {
      assert(service.Stop());
      assert(service.State() == CaptureState::Idle);
      assert(!service.Stop());
      {
        std::lock_guard lock(eventsMutex);
        assert(events.size() >= 2);
        assert(events[events.size() - 2] == CaptureEventKind::Stopping);
        assert(events.back() == CaptureEventKind::Completed);
        events.clear();
      }
      assert(service.PrepareScreenshot({0, 0, 32, 32}));
      waitForPreparation();
      if (service.State() == CaptureState::ScreenshotEditing) {
        assert(service.CancelScreenshot());
        assert(service.State() == CaptureState::Idle);
        assert(!service.CancelScreenshot());
      }
    }
    service.Shutdown();
    assert(service.State() == CaptureState::Idle);
  }

  SYSTEMTIME captureTime{};
  captureTime.wYear = 2026;
  captureTime.wMonth = 7;
  captureTime.wDay = 29;
  captureTime.wHour = 14;
  captureTime.wMinute = 5;
  captureTime.wSecond = 6;
  const std::filesystem::path captureFolder = LR"(C:\Captures)";
  assert(feathercast::capture::CaptureOutputPath(
             captureFolder, CaptureOperation::Screenshot, captureTime)
             .filename() ==
         L"FeatherCast Screenshot 2026-07-29 14-05-06.png");
  assert(feathercast::capture::CaptureOutputPath(
             captureFolder, CaptureOperation::Screenshot, captureTime, 2)
             .filename() ==
         L"FeatherCast Screenshot 2026-07-29 14-05-06 (2).png");
  assert(feathercast::capture::CaptureOutputPath(
             captureFolder, CaptureOperation::Recording, captureTime)
             .filename() ==
         L"FeatherCast Recording 2026-07-29 14-05-06.mp4");
  assert(feathercast::capture::CaptureOutputPath(
             captureFolder, CaptureOperation::Recording, captureTime, 3, true)
             .filename() ==
         L"FeatherCast Recording 2026-07-29 14-05-06 (3).partial.mp4");

  feathercast::capture::CaptureService invalidCapture;
  assert(!invalidCapture.PrepareScreenshot({0, 0, 1, 100}));
  assert(!invalidCapture.StartRecording({0, 0, 47, 100}));
  assert(!invalidCapture.StartRecording({0, 0, 100, 47}));
  assert(!invalidCapture.StartRecording({0, 0, 4097, 100}));
  assert(!invalidCapture.StartRecording({0, 0, 100, 2305}));
  assert(invalidCapture.State() == feathercast::capture::CaptureState::Idle);

  {
  using namespace feathercast::screenshot;
  EditorState screenshotEditor;
  assert(EditorController::BeginPreparing(screenshotEditor,
                                           {-1920, -200, 1920, 1080}));
  assert(screenshotEditor.phase == Phase::Preparing);
  assert(!EditorController::BeginPreparing(screenshotEditor,
                                            {-1920, -200, 1920, 1080}));
  assert(EditorController::SetReady(screenshotEditor));
  assert(screenshotEditor.phase == Phase::Selecting);
  assert(EditorController::BeginSelection(screenshotEditor, {-2500, -500}));
  assert(EditorController::UpdateSelection(screenshotEditor, {-100, 100}));
  assert(EditorController::FinishSelection(screenshotEditor, {-100, 100}));
  assert(screenshotEditor.phase == Phase::Editing);
  assert(screenshotEditor.selection ==
         (feathercast::screenshot::Rect{-1920, -200, -100, 100}));
  assert(EditorController::HitTestHandle(screenshotEditor, {-1920, -200}) ==
         Handle::TopLeft);
  assert(EditorController::HitTestHandle(screenshotEditor, {-1010, -50}) ==
         Handle::Move);
  assert(EditorController::BeginSelectionEdit(screenshotEditor, {-1010, -50}));
  assert(EditorController::UpdateSelectionEdit(screenshotEditor, {1800, 900}));
  assert(EditorController::FinishSelectionEdit(screenshotEditor));
  assert(screenshotEditor.selection &&
         screenshotEditor.selection->right <= screenshotEditor.sourceBounds.right &&
         screenshotEditor.selection->bottom <= screenshotEditor.sourceBounds.bottom);
  assert(EditorController::BeginSelectionEdit(
      screenshotEditor, {screenshotEditor.selection->left,
                         screenshotEditor.selection->top}));
  assert(EditorController::UpdateSelectionEdit(screenshotEditor,
                                                {-2500, -500}));
  assert(EditorController::FinishSelectionEdit(screenshotEditor));
  assert(screenshotEditor.selection &&
         screenshotEditor.selection->left >= screenshotEditor.sourceBounds.left &&
         screenshotEditor.selection->top >= screenshotEditor.sourceBounds.top);
  assert(EditorController::SetTool(screenshotEditor, Tool::Rectangle));
  assert(EditorController::BeginAnnotation(screenshotEditor, {-1000, 0}));
  assert(EditorController::CommitAnnotation(screenshotEditor, {-800, 100}));
  assert(screenshotEditor.annotations.size() == 1);
  assert(EditorController::Undo(screenshotEditor));
  assert(screenshotEditor.annotations.empty() && screenshotEditor.redo.size() == 1);
  assert(EditorController::Redo(screenshotEditor));
  assert(screenshotEditor.annotations.size() == 1);
  assert(EditorController::SetTool(screenshotEditor, Tool::Text));
  assert(EditorController::BeginAnnotation(screenshotEditor, {-700, 150}));
  assert(EditorController::UpdateAnnotation(screenshotEditor, {-400, 210}));
  assert(EditorController::CommitText(screenshotEditor, L"Note"));
  assert(screenshotEditor.annotations.size() == 2);
  assert(EditorController::SetTool(screenshotEditor, Tool::Line));
  assert(EditorController::BeginAnnotation(screenshotEditor, {-700, 260}));
  assert(EditorController::CommitAnnotation(screenshotEditor, {-400, 260}));
  assert(screenshotEditor.annotations.size() == 3);
  assert(EditorController::BeginOutput(screenshotEditor, Destination::File));
  assert(screenshotEditor.phase == Phase::Saving);
  assert(EditorController::OutputFailed(screenshotEditor));
  assert(screenshotEditor.phase == Phase::Editing);
  assert(EditorController::BeginOutput(screenshotEditor, Destination::Clipboard));
  assert(screenshotEditor.phase == Phase::Copying);
  assert(EditorController::Complete(screenshotEditor));
  assert(screenshotEditor.phase == Phase::Idle);

  Draft draft;
  draft.sourceBounds = {-2, -3, 16, 13};
  draft.width = 18;
  draft.height = 16;
  draft.stride = draft.width * 4;
  auto draftPixels = std::make_shared<std::vector<std::uint8_t>>(
      static_cast<std::size_t>(draft.stride) * draft.height,
      static_cast<std::uint8_t>(255));
  for (std::uint32_t y = 0; y < draft.height; ++y) {
    for (std::uint32_t x = 0; x < draft.width; ++x) {
      auto* pixel = draftPixels->data() +
                    static_cast<std::size_t>(y) * draft.stride + x * 4;
      pixel[0] = static_cast<std::uint8_t>(x * 7);
      pixel[1] = static_cast<std::uint8_t>(y * 9);
      pixel[2] = static_cast<std::uint8_t>(x + y);
      pixel[3] = 255;
    }
  }
  draft.pixels = draftPixels;
  const feathercast::screenshot::Rect crop{-1, -1, 7, 5};
  const auto rendered = Render(draft, crop, {});
  assert(rendered && rendered->Valid());
  assert(rendered->width == 8 && rendered->height == 6 &&
         rendered->stride == 32);
  const auto* firstRendered = rendered->pixels.data();
  const auto* firstSource = draft.pixels->data() +
                            static_cast<std::size_t>(2) * draft.stride + 4;
  assert(firstRendered[0] == firstSource[0] &&
         firstRendered[1] == firstSource[1] &&
         firstRendered[2] == firstSource[2] && firstRendered[3] == 255);
  const auto untouched = Render(draft, crop,
                                {Annotation{Tool::Rectangle,
                                            {-100, -100, -50, -50}, {}, {},
                                            {255, 0, 0, 255}, 2, 24}});
  assert(untouched && untouched->pixels == rendered->pixels);
  const auto clippedRectangle = Render(
      draft, crop,
      {Annotation{Tool::Rectangle, {-4, -5, 3, 1}, {}, {},
                  {255, 0, 0, 255}, 1, 24}});
  assert(clippedRectangle && clippedRectangle->pixels != rendered->pixels);
  const auto* untouchedCorner = rendered->pixels.data();
  const auto* clippedCorner = clippedRectangle->pixels.data();
  assert(std::equal(untouchedCorner, untouchedCorner + 4, clippedCorner));
  Annotation pixelate;
  pixelate.tool = Tool::Pixelate;
  pixelate.bounds = {-1, -1, 5, 5};
  const auto pixelated = Render(draft, crop, {pixelate});
  assert(pixelated && pixelated->pixels != rendered->pixels);
  for (int y = 0; y < 6; ++y) {
    const auto* originalPixel = rendered->pixels.data() +
                                static_cast<std::size_t>(y) * rendered->stride +
                                7 * 4;
    const auto* pixelatedPixel = pixelated->pixels.data() +
                                 static_cast<std::size_t>(y) * pixelated->stride +
                                 7 * 4;
    assert(std::equal(originalPixel, originalPixel + 4, pixelatedPixel));
  }
  Annotation blur;
  blur.tool = Tool::Blur;
  blur.bounds = {-1, -1, 5, 5};
  const auto blurred = Render(draft, crop, {blur});
  assert(blurred && blurred->pixels != rendered->pixels);
  for (std::size_t index = 3; index < blurred->pixels.size(); index += 4) {
    assert(blurred->pixels[index] == 255);
  }
  {
    // A remainder narrower than a pixelate block joins the previous block,
    // so no thin, nearly original sliver survives at the right edge.
    const feathercast::screenshot::Rect fullCrop = draft.sourceBounds;
    Annotation wide;
    wide.tool = Tool::Pixelate;
    wide.bounds = fullCrop;  // 18 px wide: blocks [0, 8) and [8, 18)
    const auto pixelatedWide = Render(draft, fullCrop, {wide});
    assert(pixelatedWide);
    const auto pixelAt = [](const RenderedImage& image, int x, int y) {
      return image.pixels.data() + static_cast<std::size_t>(y) * image.stride +
             static_cast<std::size_t>(x) * 4;
    };
    assert(std::equal(pixelAt(*pixelatedWide, 8, 0),
                      pixelAt(*pixelatedWide, 8, 0) + 4,
                      pixelAt(*pixelatedWide, 17, 0)));
    assert(!std::equal(pixelAt(*pixelatedWide, 0, 0),
                       pixelAt(*pixelatedWide, 0, 0) + 4,
                       pixelAt(*pixelatedWide, 17, 0)));

    // Effect strength scales with the capture DPI: at 200% the block is
    // 16 px, so the whole 18 px row collapses into a single block.
    Draft scaledDraft = draft;
    scaledDraft.pixelScale = 2.0f;
    const auto pixelatedScaled = Render(scaledDraft, fullCrop, {wide});
    assert(pixelatedScaled);
    assert(std::equal(pixelAt(*pixelatedScaled, 0, 0),
                      pixelAt(*pixelatedScaled, 0, 0) + 4,
                      pixelAt(*pixelatedScaled, 17, 0)));
    Annotation wideBlur = wide;
    wideBlur.tool = Tool::Blur;
    const auto blurredNormal = Render(draft, fullCrop, {wideBlur});
    const auto blurredScaled = Render(scaledDraft, fullCrop, {wideBlur});
    assert(blurredNormal && blurredScaled &&
           blurredNormal->pixels != blurredScaled->pixels);
    // Invalid scales fall back to the 100% strength.
    scaledDraft.pixelScale = 0.0f;
    const auto blurredFallback = Render(scaledDraft, fullCrop, {wideBlur});
    assert(blurredFallback && blurredFallback->pixels == blurredNormal->pixels);
  }
  }

  // Regression coverage: screenshot responsive toolbar layout, focus traversal,
  // keyboard navigation, text editing commands, and DIP/physical geometry.
  {
    using namespace feathercast::screenshot;
    using Rect = feathercast::screenshot::Rect;

    // 1. Responsive toolbar layout at wide, narrow, and synthetic DIP widths.
    {
      const auto extraWide = BuildToolbarLayout(1920.0f, 800.0f);
      assert(extraWide.rows == 1);
      assert(extraWide.bar.right < 1920.0f);
      assert(extraWide.footer.left >= extraWide.bar.left);
      assert(extraWide.footer.right <= extraWide.bar.right);

      const auto wide = BuildToolbarLayout(1200.0f, 800.0f);
      assert(!wide.buttons.empty());
      assert(wide.bar.Width() > 0.0f && wide.bar.Height() > 0.0f);
      assert(wide.footer.top >= wide.bar.bottom);
      assert(wide.footer.bottom <= 800.0f);
      for (const auto& btn : wide.buttons) {
        assert(btn.rect.left >= 0.0f && btn.rect.right <= 1200.0f);
        assert(btn.rect.top >= 0.0f && btn.rect.bottom <= 800.0f);
        assert(btn.rect.Width() > 0.0f && btn.rect.Height() > 0.0f);
      }

      // 1366x768 at 200% DPI = 683 x 384 DIPs
      const auto medium = BuildToolbarLayout(683.0f, 384.0f);
      assert(medium.rows >= 2);
      assert(medium.bar.right <= 683.0f);
      assert(medium.footer.bottom <= 384.0f);
      assert(medium.footer.top >= medium.bar.bottom);
      for (const auto& btn : medium.buttons) {
        assert(btn.rect.left >= 0.0f && btn.rect.right <= 683.0f);
        assert(btn.rect.top >= 0.0f && btn.rect.bottom <= 384.0f);
        assert(btn.rect.Width() > 0.0f && btn.rect.Height() > 0.0f);
      }

      // Narrow DIP width (400x300 DIPs)
      const auto narrow = BuildToolbarLayout(400.0f, 300.0f);
      assert(narrow.rows >= 3);
      for (const auto& btn : narrow.buttons) {
        assert(btn.rect.left >= 0.0f && btn.rect.right <= 400.0f);
        assert(btn.rect.top >= 0.0f && btn.rect.bottom <= 300.0f);
        assert(btn.rect.Width() > 0.0f && btn.rect.Height() > 0.0f);
      }

      // Synthetic tiny width (120x80 DIPs)
      const auto tiny = BuildToolbarLayout(120.0f, 80.0f);
      assert(tiny.rows > 1);
      for (const auto& btn : tiny.buttons) {
        assert(btn.rect.left >= 0.0f && btn.rect.right <= 120.0f);
        assert(btn.rect.top >= 0.0f && btn.rect.bottom <= 80.0f);
      }

      // Hit testing agrees with button rect
      const auto& selectBtn = wide.buttons.front();
      assert(ToolbarContains(selectBtn, {selectBtn.rect.left + 1.0f, selectBtn.rect.top + 1.0f}));
      assert(!ToolbarContains(selectBtn, {selectBtn.rect.right + 5.0f, selectBtn.rect.bottom + 5.0f}));
    }

    // 2. Disabled-control focus traversal
    {
      const auto layout = BuildToolbarLayout(800.0f, 600.0f);
      std::vector<bool> enabled(layout.buttons.size(), true);
      // Disable Undo (index 9) and Redo (index 10)
      assert(layout.buttons[9].action == ToolbarAction::Undo);
      assert(layout.buttons[10].action == ToolbarAction::Redo);
      enabled[9] = false;
      enabled[10] = false;

      const auto focusable = ToolbarFocusableIndices(layout, enabled);
      assert(std::find(focusable.begin(), focusable.end(), 9) == focusable.end());
      assert(std::find(focusable.begin(), focusable.end(), 10) == focusable.end());
      assert(std::find(focusable.begin(), focusable.end(), 8) != focusable.end());
      assert(std::find(focusable.begin(), focusable.end(), 11) != focusable.end());

      // Focus sequence skips 9 and 10
      const auto it8 = std::find(focusable.begin(), focusable.end(), 8);
      assert(it8 != focusable.end());
      const auto nextIt = std::next(it8);
      assert(nextIt != focusable.end() && *nextIt == 11);
    }

    // 3. Selection keyboard movement and resizing (Editor)
    {
      EditorState state;
      const Rect bounds{0, 0, 1000, 800};
      assert(EditorController::Begin(state, bounds));
      assert(state.phase == Phase::Selecting);

      // EnsureKeyboardSelection creates a centered default selection
      assert(EditorController::EnsureKeyboardSelection(state));
      assert(state.selection.has_value());
      const Rect initial = *state.selection;
      assert(initial.Width() == 320 && initial.Height() == 200);

      // Arrow keys move by 1 pixel
      assert(EditorController::HandleKeyboard(state, EditorKey::Right, false, false) == KeyboardResult::Moved);
      assert(state.selection->left == initial.left + 1);
      assert(state.selection->right == initial.right + 1);
      assert(state.selection->Width() == initial.Width());

      // Arrow keys with Ctrl move by 10 pixels
      assert(EditorController::HandleKeyboard(state, EditorKey::Down, false, true) == KeyboardResult::Moved);
      assert(state.selection->top == initial.top + 10);
      assert(state.selection->bottom == initial.bottom + 10);

      // Shift + arrow resizes trailing edge by 1 pixel
      const Rect beforeResize = *state.selection;
      assert(EditorController::HandleKeyboard(state, EditorKey::Right, true, false) == KeyboardResult::Moved);
      assert(state.selection->left == beforeResize.left);
      assert(state.selection->right == beforeResize.right + 1);
      assert(state.selection->Width() == beforeResize.Width() + 1);

      // Shift + Ctrl + arrow resizes trailing edge by 10 pixels
      assert(EditorController::HandleKeyboard(state, EditorKey::Down, true, true) == KeyboardResult::Moved);
      assert(state.selection->bottom == beforeResize.bottom + 10);

      // Enter confirms selection and moves to Phase::Editing
      assert(EditorController::HandleKeyboard(state, EditorKey::Enter) == KeyboardResult::Confirmed);
      assert(state.phase == Phase::Editing);
      assert(state.tool == Tool::Select);

      // Escape cancels
      assert(EditorController::HandleKeyboard(state, EditorKey::Escape) == KeyboardResult::Cancelled);

      // Boundary clamping: cannot move past right edge
      state.selection = Rect{990, 790, 1000, 800};
      assert(EditorController::HandleKeyboard(state, EditorKey::Right, false, true) == KeyboardResult::Ignored);
      assert(state.selection->right == 1000);

      // Cannot resize below minimum size (2x2)
      state.selection = Rect{100, 100, 102, 102};
      assert(EditorController::HandleKeyboard(state, EditorKey::Left, true, false) == KeyboardResult::Ignored);
      assert(state.selection->Width() >= 2);
    }

    // 4. Region selector keyboard movement and resizing (CaptureUiState)
    {
      using feathercast::ui::CaptureKey;
      using feathercast::ui::CaptureKeyboardResult;
      using feathercast::ui::CaptureUiController;
      using feathercast::ui::CaptureUiState;

      CaptureUiState captureState;
      assert(CaptureUiController::Begin(
          captureState, feathercast::ui::CaptureShortcutTarget::ScreenshotRegion,
          {0, 0, 1920, 1080}));
      assert(CaptureUiController::EnsureKeyboardSelection(captureState));
      assert(captureState.selectionStart && captureState.selectionEnd);
      const auto initialRect = *CaptureUiController::SelectionRect(captureState);

      // Move right 1px
      assert(CaptureUiController::HandleSelectionKey(
                 captureState, CaptureKey::Right, false, false) ==
             CaptureKeyboardResult::Moved);
      assert(CaptureUiController::SelectionRect(captureState)->left ==
             initialRect.left + 1);

      // Move down 10px with Ctrl
      assert(CaptureUiController::HandleSelectionKey(
                 captureState, CaptureKey::Down, false, true) ==
             CaptureKeyboardResult::Moved);
      assert(CaptureUiController::SelectionRect(captureState)->top ==
             initialRect.top + 10);

      // Resize with Shift
      const auto beforeResize = *CaptureUiController::SelectionRect(captureState);
      assert(CaptureUiController::HandleSelectionKey(
                 captureState, CaptureKey::Right, true, false) ==
             CaptureKeyboardResult::Moved);
      assert(CaptureUiController::SelectionRect(captureState)->Width() ==
             beforeResize.Width() + 1);

      // Confirm with Enter
      assert(CaptureUiController::HandleSelectionKey(
                 captureState, CaptureKey::Enter) ==
             CaptureKeyboardResult::Confirmed);
      assert(captureState.phase ==
             feathercast::ui::CapturePhase::StartingScreenshot);

      // Escape cancels
      assert(CaptureUiController::HandleSelectionKey(
                 captureState, CaptureKey::Escape) ==
             CaptureKeyboardResult::Cancelled);
    }

    // 5. Text editing commands
    {
      EditorState state;
      assert(EditorController::Begin(
          state, {0, 0, 800, 600}, Rect{50, 50, 400, 300}));
      assert(EditorController::SetTool(state, Tool::Text));
      assert(EditorController::BeginAnnotation(state, {100, 100}));
      assert(EditorController::UpdateAnnotation(state, {300, 150}));

      // Committing empty text fails and cancels gesture
      assert(!EditorController::CommitText(state, L""));
      assert(state.annotations.empty());
      assert(!state.gestureStart.has_value());

      // Valid text commit succeeds
      assert(EditorController::BeginAnnotation(state, {100, 100}));
      assert(EditorController::UpdateAnnotation(state, {300, 150}));
      assert(EditorController::CommitText(state, L"Sample note"));
      assert(state.annotations.size() == 1);
      assert(state.annotations.front().tool == Tool::Text);
      assert(state.annotations.front().text == L"Sample note");
      assert(!state.gestureStart.has_value());

      // Cancel gesture resets without committing
      assert(EditorController::BeginAnnotation(state, {150, 150}));
      assert(EditorController::CancelGesture(state));
      assert(!state.gestureStart.has_value());
      assert(state.annotations.size() == 1);
    }

    // 6. Preview/final annotation geometry & DIP/physical conversions
    {
      // AnnotationTextBounds padding
      Annotation textAnno;
      textAnno.bounds = {10, 20, 110, 70};
      const Rect textBounds = AnnotationTextBounds(textAnno);
      assert(textBounds.left == 12 && textBounds.top == 22 &&
             textBounds.right == 108 && textBounds.bottom == 68);

      // DIP <-> Physical pixel conversions across 100%, 150%, 200%
      const float scales[] = {1.0f, 1.5f, 2.0f};
      for (const float scale : scales) {
        const Point origin{-1920, -200};
        const Rect physicalRect{-1800, -100, -1400, 300};
        const DipRect dipRect = PixelToDip(physicalRect, origin, scale);
        const Rect roundtrip = DipToPixel(dipRect, origin, scale);
        assert(std::abs(roundtrip.left - physicalRect.left) <= 1);
        assert(std::abs(roundtrip.top - physicalRect.top) <= 1);
        assert(std::abs(roundtrip.right - physicalRect.right) <= 1);
        assert(std::abs(roundtrip.bottom - physicalRect.bottom) <= 1);
      }

      // ClampRect bounds checking
      const Rect bounds{0, 0, 500, 500};
      const Rect outOfBounds{-50, -50, 600, 600};
      const Rect clamped = ClampRect(outOfBounds, bounds);
      assert(clamped.left >= 0 && clamped.top >= 0 &&
             clamped.right <= 500 && clamped.bottom <= 500);
    }
  }

  assert(feathercast::audio::ClampPercent(-1) == 0);
  assert(feathercast::audio::ClampPercent(42) == 42);
  assert(feathercast::audio::ClampPercent(101) == 100);
  assert(feathercast::audio::AdjustPercent(0, -1) == 0);
  assert(feathercast::audio::AdjustPercent(50, -10) == 40);
  assert(feathercast::audio::AdjustPercent(50, 10) == 60);
  assert(feathercast::audio::AdjustPercent(100, 1) == 100);
  assert(feathercast::audio::PercentFromTrack(-10.0f, 0.0f, 200.0f) == 0);
  assert(feathercast::audio::PercentFromTrack(100.0f, 0.0f, 200.0f) == 50);
  assert(feathercast::audio::PercentFromTrack(210.0f, 0.0f, 200.0f) == 100);
  assert(feathercast::audio::PercentFromTrack(10.0f, 10.0f, 10.0f) == 0);

  const Rect work{-1920, 0, 1, 1081};
  const Rect window{-1700, 100, -700, 800};
  assert(feathercast::window_layout::Compute(Layout::LeftHalf, window, work,
                                              work) ==
         (Rect{-1920, 0, -960, 1081}));
  assert(feathercast::window_layout::Compute(Layout::RightHalf, window, work,
                                              work) ==
         (Rect{-960, 0, 1, 1081}));
  assert(feathercast::window_layout::Compute(Layout::TopHalf, window, work,
                                              work) ==
         (Rect{-1920, 0, 1, 540}));
  assert(feathercast::window_layout::Compute(Layout::BottomHalf, window, work,
                                              work) ==
         (Rect{-1920, 540, 1, 1081}));
  assert(feathercast::window_layout::Compute(Layout::LeftThird, window, work,
                                              work) ==
         (Rect{-1920, 0, -1280, 1081}));
  assert(feathercast::window_layout::Compute(Layout::CenterThird, window, work,
                                              work) ==
         (Rect{-1280, 0, -640, 1081}));
  assert(feathercast::window_layout::Compute(Layout::RightThird, window, work,
                                              work) ==
         (Rect{-640, 0, 1, 1081}));
  assert(feathercast::window_layout::Compute(Layout::TopLeft, window, work,
                                              work) ==
         (Rect{-1920, 0, -960, 540}));
  assert(feathercast::window_layout::Compute(Layout::BottomRight, window, work,
                                              work) ==
         (Rect{-960, 540, 1, 1081}));
  assert(feathercast::window_layout::Compute(
             Layout::Center, Rect{0, 0, 3000, 2000}, work, work) == work);

  const Rect nextWork{0, -200, 1280, 824};
  const Rect moved = feathercast::window_layout::Compute(
      Layout::NextDisplay, window, work, nextWork);
  assert(moved.Width() == window.Width());
  assert(moved.Height() == window.Height());
  assert(moved.left >= nextWork.left && moved.right <= nextWork.right);
  assert(moved.top >= nextWork.top && moved.bottom <= nextWork.bottom);
  assert(feathercast::window_layout::PositionLess(
      Rect{-1920, 0, 0, 1080}, Rect{0, -200, 1280, 824}));
  assert(feathercast::window_layout::NextIndex(0, 3) == 1);
  assert(feathercast::window_layout::NextIndex(2, 3) == 0);
  assert(feathercast::window_layout::NextIndex(0, 0) == 0);
  assert(feathercast::window_layout::PreviousIndex(0, 3) == 2);
  assert(feathercast::window_layout::PreviousIndex(2, 3) == 1);
  assert(feathercast::window_layout::PreviousIndex(0, 0) == 0);
  assert(feathercast::window_layout::Compute(
             Layout::NextDisplay, Rect{200, 200, 400, 400},
             Rect{0, 0, 1000, 1000}, Rect{1000, 100, 3000, 1100}) ==
         (Rect{1500, 300, 1700, 500}));
  assert(feathercast::network::IsSuccessfulStatusQuery(true, 200));
  assert(feathercast::network::IsSuccessfulStatusQuery(true, 299));
  assert(!feathercast::network::IsSuccessfulStatusQuery(true, 300));
  assert(!feathercast::network::IsSuccessfulStatusQuery(true, 404));
  assert(!feathercast::network::IsSuccessfulStatusQuery(false, 204));

  feathercast::clock_utilities::ClockSnapshot clock;
  clock.localDate = std::chrono::year{2026} / std::chrono::July / 17;
  clock.localHour = 9;
  clock.localMinute = 5;
  clock.localSecond = 7;
  clock.epochSeconds = 1784288707;
  assert(feathercast::clock_utilities::Evaluate(L" time ", clock)->value ==
         L"09:05:07");
  assert(feathercast::clock_utilities::Evaluate(L"today", clock)->value ==
         L"2026-07-17");
  assert(feathercast::clock_utilities::Evaluate(L"week number", clock)->value ==
         L"2026-W29");
  assert(feathercast::clock_utilities::Evaluate(L"unix timestamp", clock)->value ==
         L"1784288707");
  assert(!feathercast::clock_utilities::Evaluate(L"not a utility", clock));

  GUID knownGuid{0x00112233, 0x4455, 0x4677,
                 {0x88, 0x99, 0xaa, 0xbb, 0xcc, 0xdd, 0xee, 0xff}};
  assert(feathercast::uuid_utilities::Format(knownGuid) ==
         L"00112233-4455-4677-8899-aabbccddeeff");

  clock.localDate = std::chrono::year{2021} / std::chrono::January / 1;
  assert(feathercast::clock_utilities::Evaluate(L"iso week", clock)->value ==
         L"2020-W53");
  clock.localDate = std::chrono::year{2024} / std::chrono::February / 29;
  assert(feathercast::clock_utilities::Evaluate(L"date", clock)->value ==
         L"2024-02-29");

  const std::vector<std::tuple<feathercast::app::CommandKind, std::wstring,
                               std::wstring>> expectedCommands = {
      {feathercast::app::CommandKind::VolumeControl, L"volume-control",
       L"volume"},
      {feathercast::app::CommandKind::VolumeUp, L"volume-up", L"audio"},
      {feathercast::app::CommandKind::VolumeDown, L"volume-down", L"audio"},
      {feathercast::app::CommandKind::MediaPlayPause, L"media-play-pause",
       L"media"},
      {feathercast::app::CommandKind::MediaNext, L"media-next", L"next"},
      {feathercast::app::CommandKind::MediaPrevious, L"media-previous",
       L"previous"},
      {feathercast::app::CommandKind::ShowDesktop, L"show-desktop",
       L"desktop"},
      {feathercast::app::CommandKind::GenerateUuid, L"generate-uuid", L"uuid"},
  };
  for (const auto& [kind, stableId, keyword] : expectedCommands) {
    const auto* descriptor = feathercast::commands::Find(kind);
    assert(descriptor && descriptor->stableId == stableId);
    assert(!descriptor->confirmation);
    assert(std::find(descriptor->keywords.begin(), descriptor->keywords.end(),
                     keyword) != descriptor->keywords.end());
  }
  assert(feathercast::commands::Find(L"volume-up") ==
         feathercast::commands::Find(feathercast::app::CommandKind::VolumeUp));

  const std::map<std::wstring, std::wstring> commandAliases = {
      {L"volume-up", L"Louder Now"},
  };
  const auto aliasedCommands =
      feathercast::commands::BuildCommandItems(commandAliases);
  const auto aliasedVolume = std::find_if(
      aliasedCommands.begin(), aliasedCommands.end(), [](const auto& item) {
        return item.CommandKindValue() == feathercast::app::CommandKind::VolumeUp;
      });
  assert(aliasedVolume != aliasedCommands.end());
  assert(aliasedVolume->CommandStableId() == L"volume-up");
  assert(aliasedVolume->InvocationKey() == L"command:volume-up");
  assert(std::find(aliasedVolume->CommandKeywords().begin(),
                   aliasedVolume->CommandKeywords().end(), L"Louder Now") !=
         aliasedVolume->CommandKeywords().end());
  const auto aliasedVolumeSearch =
      feathercast::commands::BuildSearchItem(*aliasedVolume, commandAliases);
  assert(aliasedVolumeSearch.id == L"command:volume-up");
  assert(aliasedVolumeSearch.aliases ==
         std::vector<std::wstring>{L"Louder Now"});
  const auto preparedAliasedVolume =
      feathercast::core::PrepareSearchItem(aliasedVolumeSearch);
  assert(feathercast::core::ScorePreparedItem(
             L"louder now", feathercast::core::Tokens(L"louder now"),
             preparedAliasedVolume, {}) > 0.0);

  feathercast::app::Settings invocationSettings;
  invocationSettings.commandAliases = commandAliases;
  invocationSettings.pinnedItems = {L"command:volume-up"};
  const auto commandActions = feathercast::commands::BuildActions(
      *aliasedVolume, invocationSettings);
  assert(HasAction(commandActions, feathercast::app::ActionKind::EditAlias));
  assert(HasAction(commandActions,
                   feathercast::app::ActionKind::UnpinInvocation));
  const auto editAlias = std::find_if(
      commandActions.begin(), commandActions.end(), [](const auto& item) {
        return item.ActionKindValue() == feathercast::app::ActionKind::EditAlias;
      });
  assert(editAlias != commandActions.end());
  const auto* aliasTarget = std::get_if<feathercast::app::AliasTarget>(
      &editAlias->ActionTargetValue());
  assert(aliasTarget && aliasTarget->stableId == L"volume-up" &&
         aliasTarget->invocationKey == L"command:volume-up" &&
         aliasTarget->currentAlias == L"Louder Now");
  assert(feathercast::commands::IsPersonalizableInvocation(*aliasedVolume));
  assert(feathercast::commands::RecordsRecentActivation(*aliasedVolume));
  for (const auto& command : feathercast::commands::BuildCommandItems()) {
    const auto* descriptor = feathercast::commands::Find(command.CommandStableId());
    assert(descriptor);
    // Commands that ask for confirmation never enter the Recent section.
    assert(feathercast::commands::RequiresConfirmation(command) ==
           descriptor->confirmation.has_value());
    if (descriptor->confirmation) {
      assert(!feathercast::commands::RecordsRecentActivation(command));
    }
  }

  const auto settingsTargets = feathercast::system_settings::Catalog();
  assert(settingsTargets.size() >= 100);
  std::set<std::wstring> settingsIds;
  std::vector<feathercast::core::SearchItem> settingsSearchItems;
  for (const auto& target : settingsTargets) {
    assert(target.id.starts_with(L"windows-settings:"));
    assert(settingsIds.insert(target.id).second);
    assert(target.source == L"windows-settings");
    assert(target.launchType == feathercast::app::LaunchType::Shell);
    if (feathercast::system_settings::IsAdvanced(target)) {
      assert(!target.launchTarget.starts_with(L"ms-settings:"));
      assert(std::find(target.keywords.begin(), target.keywords.end(),
                       L"advanced") != target.keywords.end());
    } else {
      assert(target.launchTarget.starts_with(L"ms-settings:"));
      assert(feathercast::system_settings::RequiredFile(target).empty());
    }
    assert(target.systemEssential);
    feathercast::core::SearchItem searchItem;
    searchItem.id = target.id;
    searchItem.name = target.name;
    searchItem.keywords = target.keywords;
    settingsSearchItems.push_back(std::move(searchItem));
  }
  for (const auto& [query, expectedId] :
       std::vector<std::pair<std::wstring, std::wstring>>{
           {L"display", L"windows-settings:display"},
           {L"sound", L"windows-settings:sound"},
           {L"bluetooth", L"windows-settings:bluetooth"},
           {L"installed apps", L"windows-settings:installed-apps"},
           {L"windows update", L"windows-settings:windows-update"},
           {L"wifi", L"windows-settings:wifi"},
           {L"dark mode", L"windows-settings:colors"},
           {L"advanced system settings",
            L"windows-settings:advanced-system-settings"},
           {L"environment variables",
            L"windows-settings:advanced-environment-variables"},
           {L"device manager", L"windows-settings:advanced-device-manager"},
           {L"gpedit", L"windows-settings:advanced-group-policy"},
       }) {
    const auto matches = feathercast::core::Search(query, settingsSearchItems);
    assert(!matches.empty());
    assert(settingsSearchItems[matches.front()].id == expectedId);
  }

  feathercast::app::DisplayItem windowItem;
  {
    auto& win = windowItem.MutableWindow();
    win.hwnd = reinterpret_cast<HWND>(0x1234);
    win.name = L"Test Window";
  }
  const auto windowActions = feathercast::commands::BuildActions(
      windowItem, feathercast::app::Settings{});
  assert(HasAction(windowActions,
                   feathercast::app::ActionKind::ArrangeWindow));
  const auto arrange = std::find_if(
      windowActions.begin(), windowActions.end(), [](const auto& item) {
        return item.ActionKindValue() == feathercast::app::ActionKind::ArrangeWindow;
      });
  assert(arrange != windowActions.end());
  const auto arrangeActions = feathercast::commands::BuildActions(
      *arrange, feathercast::app::Settings{});
  for (const auto kind : {
           feathercast::app::ActionKind::MoveWindowLeftHalf,
           feathercast::app::ActionKind::MoveWindowRightHalf,
           feathercast::app::ActionKind::MoveWindowTopHalf,
           feathercast::app::ActionKind::MoveWindowBottomHalf,
           feathercast::app::ActionKind::MoveWindowLeftThird,
           feathercast::app::ActionKind::MoveWindowCenterThird,
           feathercast::app::ActionKind::MoveWindowRightThird,
           feathercast::app::ActionKind::MoveWindowTopLeft,
           feathercast::app::ActionKind::MoveWindowTopRight,
           feathercast::app::ActionKind::MoveWindowBottomLeft,
           feathercast::app::ActionKind::MoveWindowBottomRight,
           feathercast::app::ActionKind::CenterWindow,
           feathercast::app::ActionKind::MoveWindowPreviousDisplay,
           feathercast::app::ActionKind::MoveWindowNextDisplay,
  }) {
    assert(HasAction(arrangeActions, kind));
  }
  for (const auto& action : arrangeActions) {
    const auto* target =
        std::get_if<feathercast::app::WindowEntry>(&action.ActionTargetValue());
    assert(target && target->hwnd == windowItem.Window().hwnd);
  }

  feathercast::app::DisplayItem appItem;
  {
    auto& a = appItem.MutableApp();
    a.id = L"app:test";
    a.name = L"Test App";
    a.source = L"start-menu";
    a.launchType = feathercast::app::LaunchType::Exe;
    a.launchTarget = L"C:\\Apps\\Test App.exe";
  }
  const auto appActions = feathercast::commands::BuildActions(
      appItem, feathercast::app::Settings{});
  assert(HasAction(appActions, feathercast::app::ActionKind::RunAsAdmin));
  const auto runAsAdmin = std::find_if(
      appActions.begin(), appActions.end(), [](const auto& item) {
        return item.ActionKindValue() == feathercast::app::ActionKind::RunAsAdmin;
      });
  assert(runAsAdmin != appActions.end());
  assert(runAsAdmin->commandDetail.find(L"Ctrl+Shift+Enter") !=
         std::wstring::npos);
  appItem.MutableApp().launchType = feathercast::app::LaunchType::Shell;
  appItem.MutableApp().launchTarget = L"example://open";
  appItem.MutableApp().adminSupported = true;  // A stale flag must not expose admin.
  assert(!HasAction(feathercast::commands::BuildActions(
                        appItem, feathercast::app::Settings{}),
                    feathercast::app::ActionKind::RunAsAdmin));
  appItem.MutableApp().launchType = feathercast::app::LaunchType::AppsFolder;
  appItem.MutableApp().launchTarget = L"Publisher.App!Main";
  appItem.MutableApp().adminSupported = false;
  assert(HasAction(feathercast::commands::BuildActions(
                       appItem, feathercast::app::Settings{}),
                   feathercast::app::ActionKind::RunAsAdmin));
  assert(HasAction(appActions,
                   feathercast::app::ActionKind::EditAppAlias));

  feathercast::app::DisplayItem calculation;
  {
    auto& calc = calculation.MutableCalculation();
    calc.isConversion = false;
    calc.expression = L"6 * 7";
    calc.result = L"42";
  }
  const auto calculationActions = feathercast::commands::BuildActions(
      calculation, feathercast::app::Settings{});
  assert(calculationActions.size() == 3);
  assert(HasAction(calculationActions,
                   feathercast::app::ActionKind::CopyText));
  assert(HasAction(calculationActions,
                   feathercast::app::ActionKind::PasteText));
  const auto* complete = std::get_if<feathercast::app::TextActionPayload>(
      &calculationActions[1].ActionTargetValue());
  assert(complete && complete->value == L"6 * 7 = 42");

  feathercast::app::DisplayItem conversion = calculation;
  {
    auto& conv = conversion.MutableCalculation();
    conv.isConversion = true;
    conv.expression = L"1 km to m";
    conv.result = L"1,000 m";
  }
  const auto conversionActions = feathercast::commands::BuildActions(
      conversion, feathercast::app::Settings{});
  assert(conversionActions.size() == 3);
  const auto* conversionComplete =
      std::get_if<feathercast::app::TextActionPayload>(
          &conversionActions[1].ActionTargetValue());
  assert(conversionComplete &&
         conversionComplete->value == L"1 km to m = 1,000 m");

  feathercast::app::DisplayItem snippet;
  {
    auto& s = snippet.MutableSnippetPayload().snippet;
    s.keyword = L"reuse";
    s.name = L"Reusable text";
    s.text = L"Reusable text";
  }
  AssertTextActions(snippet, snippet.Snippet().text);
  assert(snippet.InvocationKey() == L"snippet:reuse");
  assert(feathercast::commands::RecordsRecentActivation(snippet));
  feathercast::app::DisplayItem quicklink;
  {
    auto& q = quicklink.MutableApp();
    q.id = L"quicklink:docs";
    q.name = L"Documentation";
    q.source = L"quicklink";
  }
  const auto quicklinkActions = feathercast::commands::BuildActions(
      quicklink, feathercast::app::Settings{});
  assert(HasAction(quicklinkActions,
                   feathercast::app::ActionKind::EditAlias));
  assert(HasAction(quicklinkActions,
                   feathercast::app::ActionKind::PinInvocation));
  assert(quicklink.InvocationKey() == L"quicklink:docs");
  assert(feathercast::commands::RecordsRecentActivation(quicklink));
  feathercast::app::DisplayItem clipboard;
  clipboard.MutableClipboardPayload().entry.text = L"Clipboard text";
  AssertTextActions(clipboard, clipboard.Clipboard().text);
  feathercast::app::DisplayItem symbol;
  symbol.MutableSymbolPayload().symbol.value = L"\u221e";
  AssertTextActions(symbol, symbol.Symbol().value);
  feathercast::app::DisplayItem utility;
  utility.MutableUtility() = feathercast::app::UtilityResult{
      feathercast::app::UtilityKind::LocalTime, L"local-time", L"Local Time",
      L"12:34:56", {L"time"}};
  AssertTextActions(utility, utility.Utility().value);

  auto snapshot = std::make_shared<feathercast::app::SearchSnapshot>();
  feathercast::app::DisplayItem notepad;
  {
    auto& n = notepad.MutableApp();
    n.id = L"app:notepad";
    n.name = L"Notepad";
    n.source = L"shortcut";
  }
  snapshot->pool.push_back(notepad);
  feathercast::core::SearchItem searchItem;
  searchItem.id = notepad.App().id;
  searchItem.name = notepad.App().name;
  searchItem.source = notepad.App().source;
  searchItem.kind = L"app";
  snapshot->searchItems.push_back(
      feathercast::core::PrepareSearchItem(searchItem));

  auto emptySnapshot = std::make_shared<feathercast::app::SearchSnapshot>();
  feathercast::app::DisplayItem pinnedApp;
  {
    auto& a = pinnedApp.MutableApp();
    a.id = L"app:pinned";
    a.name = L"Pinned Launcher";
    a.source = L"shortcut";
  }
  feathercast::app::DisplayItem recentApp;
  {
    auto& a = recentApp.MutableApp();
    a.id = L"app:recent";
    a.name = L"Recent Launcher";
    a.source = L"shortcut";
  }
  feathercast::app::DisplayItem remainingApp;
  {
    auto& a = remainingApp.MutableApp();
    a.id = L"app:remaining";
    a.name = L"Remaining Launcher";
    a.source = L"shortcut";
  }
  feathercast::app::DisplayItem indexedFile;
  {
    auto& a = indexedFile.MutableApp();
    a.id = L"file:indexed";
    a.name = L"Indexed file";
    a.source = L"file";
  }
  feathercast::app::DisplayItem windowsSetting;
  {
    auto& a = windowsSetting.MutableApp();
    a.id = L"windows-settings:test";
    a.name = L"Windows Settings";
    a.source = L"windows-settings";
  }
  const auto volIdx = emptySnapshot->AddToPool(*aliasedVolume);
  const auto pinnedIdx = emptySnapshot->AddToPool(pinnedApp);
  const auto snippetIdx = emptySnapshot->AddToPool(snippet);
  const auto recentIdx = emptySnapshot->AddToPool(recentApp);
  const auto quicklinkIdx = emptySnapshot->AddToPool(quicklink);
  const auto remainingIdx = emptySnapshot->AddToPool(remainingApp);
  const auto indexedFileIdx = emptySnapshot->AddToPool(indexedFile);
  const auto windowsSettingIdx = emptySnapshot->AddToPool(windowsSetting);
  emptySnapshot->pinned = {volIdx, pinnedIdx};
  emptySnapshot->recent = {snippetIdx, recentIdx, volIdx, quicklinkIdx};
  emptySnapshot->appItems = {
      pinnedIdx, recentIdx, remainingIdx, indexedFileIdx, windowsSettingIdx,
      quicklinkIdx};

  feathercast::app::QueryRequest emptyRequest;
  emptyRequest.empty = true;
  emptyRequest.limit = 20;
  emptyRequest.snapshot = emptySnapshot;
  const auto emptyResults =
      feathercast::search_pipeline::ComputeResults(emptyRequest);
  assert(!emptyResults.sections.empty());
  assert(emptyResults.sections[0].title == L"Favorites");
  assert(emptyResults.sections[0].items.size() == 2);
  assert(emptyResults.sections[0].items[0].CommandStableId() == L"volume-up");
  assert(emptyResults.sections[0].items[1].App().id == L"app:pinned");
  assert(emptyResults.sections[1].title == L"Recent");
  assert(emptyResults.sections[1].items.size() == 3);
  assert(emptyResults.sections[1].items[0].Snippet().keyword == L"reuse");
  assert(emptyResults.sections[1].items[1].App().id == L"app:recent");
  assert(emptyResults.sections[1].items[2].App().id == L"quicklink:docs");
  assert(emptyResults.sections[2].title == L"Apps");
  assert(emptyResults.sections[2].items.size() == 1);
  assert(emptyResults.sections[2].items[0].App().id == L"app:remaining");
  assert(emptyResults.sections[3].title == L"More tools");
  assert(emptyResults.sections[3].items.size() == 1);
  assert(emptyResults.sections[3].items[0].IsCapability());
  assert(emptyResults.sections[3].items[0].Capability().stableId ==
         L"empty:more-tools");

  const auto hasSection = [](const auto& results, const std::wstring& title) {
    return std::any_of(results.sections.begin(), results.sections.end(),
                       [&](const auto& section) { return section.title == title; });
  };
  assert(hasSection(emptyResults, L"Favorites"));
  assert(hasSection(emptyResults, L"Recent"));
  assert(hasSection(emptyResults, L"More tools"));
  assert(!hasSection(emptyResults, L"Snippets"));
  assert(!hasSection(emptyResults, L"Commands"));

  feathercast::app::DisplayItem volumeCommand = *aliasedVolume;
  snapshot->pool.push_back(volumeCommand);
  const auto commandSearchItem = feathercast::commands::BuildSearchItem(
      volumeCommand, commandAliases);
  snapshot->searchItems.push_back(
      feathercast::core::PrepareSearchItem(commandSearchItem));

  feathercast::app::DisplayItem volumeControlCommand;
  {
    auto& cmd = volumeControlCommand.MutableCommand();
    cmd.command = feathercast::app::CommandKind::VolumeControl;
    cmd.name = L"Volume Control";
  }
  snapshot->pool.push_back(volumeControlCommand);
  feathercast::core::SearchItem volumeControlSearchItem;
  volumeControlSearchItem.id = L"cmd:volume-control";
  volumeControlSearchItem.name = volumeControlCommand.CommandName();
  volumeControlSearchItem.keywords = {L"adjust", L"output", L"volume",
                                      L"audio", L"speaker"};
  volumeControlSearchItem.source = L"command";
  volumeControlSearchItem.kind = L"command";
  snapshot->searchItems.push_back(
      feathercast::core::PrepareSearchItem(volumeControlSearchItem));

  feathercast::app::DisplayItem muteCommand;
  {
    auto& cmd = muteCommand.MutableCommand();
    cmd.command = feathercast::app::CommandKind::MuteAudio;
    cmd.name = L"Mute Audio";
  }
  snapshot->pool.push_back(muteCommand);
  snapshot->searchItems.push_back(feathercast::core::PrepareSearchItem(
      feathercast::commands::BuildSearchItem(muteCommand, {})));

  snapshot->pool.push_back(utility);
  feathercast::core::SearchItem utilitySearchItem;
  utilitySearchItem.id = utility.Key();
  utilitySearchItem.name = utility.Name();
  utilitySearchItem.keywords = utility.Utility().keywords;
  utilitySearchItem.source = L"utility";
  utilitySearchItem.kind = L"utility";
  snapshot->searchItems.push_back(
      feathercast::core::PrepareSearchItem(utilitySearchItem));
  snapshot->pool.push_back(notepad);
  snapshot->searchItems.push_back(
      feathercast::core::PrepareSearchItem(searchItem));

  auto typedSnapshot =
      std::make_shared<feathercast::app::SearchSnapshot>();
  const auto addSearchable =
      [&](feathercast::app::DisplayItem item, const std::wstring& kind,
          const std::wstring& source) {
        feathercast::core::SearchItem searchable;
        searchable.id = item.Key();
        searchable.name = item.Name();
        searchable.kind = kind;
        searchable.source = source;
        typedSnapshot->pool.push_back(std::move(item));
        typedSnapshot->searchItems.push_back(
            feathercast::core::PrepareSearchItem(searchable));
      };
  feathercast::app::DisplayItem updateApp;
  {
    auto& a = updateApp.MutableApp();
    a.id = L"app:update-tool";
    a.name = L"Update Tool";
    a.source = L"shortcut";
  }
  addSearchable(updateApp, L"app", L"shortcut");
  feathercast::app::DisplayItem storeApp;
  {
    auto& a = storeApp.MutableApp();
    a.id = L"app:store-update-tool";
    a.name = L"Store Update Tool";
    a.source = L"appx";
    a.launchType = feathercast::app::LaunchType::AppsFolder;
  }
  addSearchable(storeApp, L"app", L"appx");
  feathercast::app::DisplayItem updateGame;
  {
    auto& a = updateGame.MutableApp();
    a.id = L"game:update";
    a.name = L"Update Game";
    a.source = L"game";
    a.isGame = true;
  }
  addSearchable(updateGame, L"game", L"game");
  feathercast::app::DisplayItem updateSetting;
  {
    auto& a = updateSetting.MutableApp();
    a.id = L"windows-settings:update";
    a.name = L"Windows Update";
    a.source = L"windows-settings";
  }
  addSearchable(updateSetting, L"app", L"windows-settings");
  feathercast::app::DisplayItem updateCommand;
  {
    auto& cmd = updateCommand.MutableCommand();
    cmd.command = feathercast::app::CommandKind::VolumeUp;
    cmd.name = L"Update Command";
  }
  addSearchable(updateCommand, L"command", L"command");

  feathercast::app::QueryRequest typedRequest;
  typedRequest.query = L"update";
  typedRequest.limit = 20;
  typedRequest.snapshot = typedSnapshot;
  const auto typedResults =
      feathercast::search_pipeline::ComputeResults(typedRequest);
  assert(!typedResults.sections.empty());
  assert(typedResults.sections.front().title == L"Apps");
  const auto appsSection = std::find_if(
      typedResults.sections.begin(), typedResults.sections.end(),
      [](const auto& section) { return section.title == L"Apps"; });
  const auto gamesSection = std::find_if(
      typedResults.sections.begin(), typedResults.sections.end(),
      [](const auto& section) { return section.title == L"Games"; });
  const auto settingsSection = std::find_if(
      typedResults.sections.begin(), typedResults.sections.end(),
      [](const auto& section) {
        return section.title == L"FeatherCast Settings";
      });
  assert(appsSection != typedResults.sections.end());
  assert(gamesSection != typedResults.sections.end());
  assert(appsSection < gamesSection);
  // Whole-phrase command prefixes are offered after strong app matches.
  assert(settingsSection == typedResults.sections.end());
  assert(std::any_of(typedResults.flatItems.begin(), typedResults.flatItems.end(),
                      [](const auto& item) { return item.IsCommand(); }));
  assert(std::any_of(appsSection->items.begin(), appsSection->items.end(),
                     [](const auto& item) {
                       return item.App().id == L"app:store-update-tool";
                     }));
  assert(std::any_of(gamesSection->items.begin(), gamesSection->items.end(),
                     [](const auto& item) { return item.App().isGame; }));

  typedRequest.query = L"automatic update che";
  const auto settingResults =
      feathercast::search_pipeline::ComputeResults(typedRequest);
  assert(std::any_of(settingResults.sections.begin(), settingResults.sections.end(),
                     [](const auto& section) {
                       return section.title == L"FeatherCast Settings";
                     }));
  typedRequest.query = L"update comman";
  const auto nearCommandResults =
      feathercast::search_pipeline::ComputeResults(typedRequest);
  assert(std::any_of(nearCommandResults.flatItems.begin(), nearCommandResults.flatItems.end(),
                     [](const auto& item) { return item.IsCommand(); }));

  // Modern and advanced Windows settings use the same prefix and near-complete name,
  // keyword, and alias matching as FeatherCast features in general search.
  auto windowsSettingsSnapshot =
      std::make_shared<feathercast::app::SearchSnapshot>();
  for (const auto& entry : feathercast::system_settings::Catalog()) {
    feathercast::app::DisplayItem item;
    item.MutableApp() = entry;
    feathercast::core::SearchItem searchable;
    searchable.id = item.Key();
    searchable.name = entry.name;
    searchable.kind = L"app";
    searchable.source = entry.source;
    searchable.keywords = entry.keywords;
    searchable.launchTarget = entry.launchTarget;
    if (entry.id == L"windows-settings:advanced-device-manager") {
      searchable.aliases = {L"hardware tools"};
    }
    windowsSettingsSnapshot->pool.push_back(std::move(item));
    windowsSettingsSnapshot->searchItems.push_back(
        feathercast::core::PrepareSearchItem(searchable));
  }
  feathercast::app::QueryRequest windowsSettingsRequest;
  windowsSettingsRequest.limit = 200;
  windowsSettingsRequest.snapshot = windowsSettingsSnapshot;
  windowsSettingsRequest.expandedSections.insert(L"Windows Settings");
  const auto findsWindowsSetting = [&](const wchar_t* query, const wchar_t* id) {
    windowsSettingsRequest.query = query;
    const auto results =
        feathercast::search_pipeline::ComputeResults(windowsSettingsRequest);
    return std::any_of(results.flatItems.begin(), results.flatItems.end(),
                       [&](const auto& item) { return item.App().id == id; });
  };
  assert(findsWindowsSetting(L"disp", L"windows-settings:display"));
  assert(findsWindowsSetting(L"res", L"windows-settings:display"));
  assert(!findsWindowsSetting(L"dev man", L"windows-settings:advanced-device-manager"));
  assert(findsWindowsSetting(L"hard", L"windows-settings:advanced-device-manager"));
  assert(!findsWindowsSetting(L"devmgmt.msc", L"windows-settings:advanced-device-manager"));
  assert(findsWindowsSetting(L"display setting", L"windows-settings:display"));
  assert(findsWindowsSetting(L"resolution", L"windows-settings:display"));
  assert(findsWindowsSetting(L"device manage", L"windows-settings:advanced-device-manager"));
  assert(findsWindowsSetting(L"hardware tool", L"windows-settings:advanced-device-manager"));
  // Explicit settings browsing retains fuzzy matching and the full catalog.
  windowsSettingsRequest.scope = feathercast::search_scope::Scope::Settings;
  assert(findsWindowsSetting(L"disp", L"windows-settings:display"));
  assert(findsWindowsSetting(L"dev man", L"windows-settings:advanced-device-manager"));
  windowsSettingsRequest.empty = true;
  assert(findsWindowsSetting(L"", L"windows-settings:display"));
  assert(findsWindowsSetting(L"", L"windows-settings:advanced-device-manager"));

  // Clipboard history content never shows up in the general search, only in
  // its own view and scope.
  feathercast::app::DisplayItem copiedText;
  {
    auto& clip = copiedText.MutableClipboardPayload().entry;
    clip.id = L"clip-42";
    clip.preview = L"update notes";
    clip.text = L"update notes";
  }
  addSearchable(copiedText, L"clipboard", L"clipboard");
  typedRequest.query = L"update notes";
  const auto clipboardResults =
      feathercast::search_pipeline::ComputeResults(typedRequest);
  assert(std::none_of(clipboardResults.flatItems.begin(),
                      clipboardResults.flatItems.end(),
                      [](const auto& item) { return item.IsClipboard(); }));
  typedRequest.scope = feathercast::search_scope::Scope::Clipboard;
  const auto clipboardScopeResults =
      feathercast::search_pipeline::ComputeResults(typedRequest);
  assert(std::any_of(clipboardScopeResults.flatItems.begin(),
                     clipboardScopeResults.flatItems.end(),
                     [](const auto& item) { return item.IsClipboard(); }));
  typedRequest.scope = feathercast::search_scope::Scope::All;

  auto manyAppsSnapshot = std::make_shared<feathercast::app::SearchSnapshot>();
  for (int index = 0; index < 7; ++index) {
    feathercast::app::DisplayItem item;
    auto& a = item.MutableApp();
    a.id = L"app:launcher-" + std::to_wstring(index);
    a.name = L"Launcher " + std::to_wstring(index);
    a.source = L"shortcut";
    feathercast::core::SearchItem searchable;
    searchable.id = a.id;
    searchable.name = a.name;
    searchable.kind = L"app";
    searchable.source = L"shortcut";
    manyAppsSnapshot->pool.push_back(std::move(item));
    manyAppsSnapshot->searchItems.push_back(
        feathercast::core::PrepareSearchItem(searchable));
  }
  feathercast::app::QueryRequest collapsedRequest;
  collapsedRequest.query = L"launcher";
  collapsedRequest.limit = 20;
  collapsedRequest.snapshot = manyAppsSnapshot;
  const auto collapsedResults =
      feathercast::search_pipeline::ComputeResults(collapsedRequest);
  assert(!collapsedResults.sections.empty());
  assert(collapsedResults.sections.front().title == L"Apps");
  const auto collapsedAppsSection = std::find_if(
      collapsedResults.sections.begin(), collapsedResults.sections.end(),
      [](const auto& section) { return section.title == L"Apps"; });
  assert(collapsedAppsSection != collapsedResults.sections.end());
  assert(collapsedAppsSection->items.size() == 6);
  assert(collapsedAppsSection->items.back().IsSectionExpander());
  assert(collapsedAppsSection->items.back().HiddenResultCount() == 2);

  collapsedRequest.expandedSections.insert(L"Apps");
  const auto expandedResults =
      feathercast::search_pipeline::ComputeResults(collapsedRequest);
  const auto expandedAppsSection = std::find_if(
      expandedResults.sections.begin(), expandedResults.sections.end(),
      [](const auto& section) { return section.title == L"Apps"; });
  assert(expandedAppsSection != expandedResults.sections.end());
  assert(expandedAppsSection->items.size() == 7);
  assert(!expandedAppsSection->items.back().IsSectionExpander());

  auto manyGamesSnapshot = std::make_shared<feathercast::app::SearchSnapshot>();
  for (int index = 0; index < 7; ++index) {
    feathercast::app::DisplayItem item;
    auto& a = item.MutableApp();
    a.id = L"game:launcher-" + std::to_wstring(index);
    a.name = L"Launcher Game " + std::to_wstring(index);
    a.source = L"game";
    a.isGame = true;
    manyGamesSnapshot->gameItems.push_back(
        manyGamesSnapshot->AddToPool(std::move(item)));
  }
  feathercast::app::QueryRequest gamesRequest;
  gamesRequest.empty = true;
  gamesRequest.snapshot = manyGamesSnapshot;
  gamesRequest.browseView = feathercast::app::BrowseView::Games;
  const auto browseGames =
      feathercast::search_pipeline::ComputeResults(gamesRequest);
  assert(browseGames.sections.size() == 1);
  assert(browseGames.sections.front().items.size() == 6);
  assert(browseGames.sections.front().items.back().IsSectionExpander());
  gamesRequest.expandedSections.insert(L"Games");
  const auto expandedGames =
      feathercast::search_pipeline::ComputeResults(gamesRequest);
  assert(expandedGames.sections.front().items.size() == 7);
  assert(!expandedGames.sections.front().items.back().IsSectionExpander());

  auto noAppSnapshot =
      std::make_shared<feathercast::app::SearchSnapshot>();
  feathercast::app::DisplayItem onlyCommand;
  {
    auto& cmd = onlyCommand.MutableCommand();
    cmd.command = feathercast::app::CommandKind::VolumeDown;
    cmd.name = L"Settings Command";
  }
  feathercast::core::SearchItem onlyCommandSearch;
  onlyCommandSearch.id = onlyCommand.Key();
  onlyCommandSearch.name = onlyCommand.Name();
  onlyCommandSearch.kind = L"command";
  onlyCommandSearch.source = L"command";
  noAppSnapshot->pool.push_back(onlyCommand);
  noAppSnapshot->searchItems.push_back(
      feathercast::core::PrepareSearchItem(onlyCommandSearch));
  feathercast::app::QueryRequest noAppRequest;
  noAppRequest.query = L"settings comma";
  noAppRequest.limit = 20;
  noAppRequest.snapshot = noAppSnapshot;
  const auto noAppResults =
      feathercast::search_pipeline::ComputeResults(noAppRequest);
  assert(!noAppResults.sections.empty());
  assert(noAppResults.sections.front().title == L"Best match");
  assert(noAppResults.flatItems.front().IsCommand());
  assert(!hasSection(noAppResults, L"Apps"));
  assert(!hasSection(noAppResults, L"Games"));

  feathercast::app::QueryRequest request;
  request.generation = 44;
  request.limit = 200;
  request.snapshot = snapshot;
  request.query = L"time";
  request.clock = clock;
  request.clock.localDate =
      std::chrono::year{2026} / std::chrono::December / 31;
  request.clock.localHour = 23;
  request.clock.localMinute = 59;
  request.clock.localSecond = 58;
  const auto utilityResults =
      feathercast::search_pipeline::ComputeResults(request);
  assert(utilityResults.generation == request.generation);
  assert(!utilityResults.sections.empty());
  assert(utilityResults.sections.front().title == L"Utilities");
  assert(utilityResults.flatItems.front().HasUtility());
  assert(utilityResults.flatItems.front().Utility().value == L"23:59:58");
  assert(std::count_if(utilityResults.flatItems.begin(),
                       utilityResults.flatItems.end(), [](const auto& item) {
                         return item.Key() == L"utility:local-time";
                       }) == 1);
  const auto repeated = feathercast::search_pipeline::ComputeResults(request);
  assert(repeated.flatItems.front().Utility().value == L"23:59:58");

  for (const auto& [query, expected] :
       std::vector<std::pair<std::wstring, std::wstring>>{
           {L"date", L"2026-12-31"},
           {L"iso week", L"2026-W53"},
           {L"unix time", L"1784288707"},
       }) {
    request.query = query;
    const auto results = feathercast::search_pipeline::ComputeResults(request);
    assert(!results.flatItems.empty() && results.flatItems.front().HasUtility());
    assert(results.flatItems.front().Utility().value == expected);
  }

  request.query = L"notepad";
  const auto appResults = feathercast::search_pipeline::ComputeResults(request);
  assert(std::count_if(appResults.flatItems.begin(), appResults.flatItems.end(),
                       [](const auto& item) {
                         return item.App().id == L"app:notepad";
                       }) == 1);

  request.query = L"volume up";
  const auto commandResults =
      feathercast::search_pipeline::ComputeResults(request);
  assert(!commandResults.flatItems.empty());
  assert(commandResults.flatItems.front().IsCommand());
  assert(commandResults.flatItems.front().CommandKindValue() ==
         feathercast::app::CommandKind::VolumeUp);

  request.query = L"increase volume";
  const auto increaseResults =
      feathercast::search_pipeline::ComputeResults(request);
  assert(!increaseResults.flatItems.empty());
  assert(increaseResults.flatItems.front().CommandKindValue() ==
         feathercast::app::CommandKind::VolumeUp);

  request.query = L"volume control";
  const auto volumeControlResults =
      feathercast::search_pipeline::ComputeResults(request);
  assert(!volumeControlResults.flatItems.empty());
  assert(volumeControlResults.flatItems.front().IsCommand());
  assert(volumeControlResults.flatItems.front().CommandKindValue() ==
         feathercast::app::CommandKind::VolumeControl);

  request.query = L"adjust output";
  const auto adjustResults =
      feathercast::search_pipeline::ComputeResults(request);
  assert(!adjustResults.flatItems.empty());
  assert(adjustResults.flatItems.front().CommandKindValue() ==
         feathercast::app::CommandKind::VolumeControl);

  request.query = L"unmute";
  const auto unmuteResults =
      feathercast::search_pipeline::ComputeResults(request);
  assert(!unmuteResults.flatItems.empty());
  assert(unmuteResults.flatItems.front().CommandKindValue() ==
         feathercast::app::CommandKind::MuteAudio);

  request.query = L"louder now";
  const auto rootAliasResults =
      feathercast::search_pipeline::ComputeResults(request);
  assert(!rootAliasResults.flatItems.empty());
  assert(rootAliasResults.flatItems.front().CommandStableId() == L"volume-up");
  request.scope = feathercast::search_scope::Scope::Commands;
  const auto scopedAliasResults =
      feathercast::search_pipeline::ComputeResults(request);
  assert(!scopedAliasResults.flatItems.empty());
  assert(scopedAliasResults.flatItems.front().CommandStableId() == L"volume-up");
  request.scope = feathercast::search_scope::Scope::All;

  request.searchEngines = {
      {L"docs", L"https://example.com/search?q=%s"},
  };
  request.query = L"docs overlay crash";
  const auto webResults =
      feathercast::search_pipeline::ComputeResults(request);
  const auto webResult = std::find_if(
      webResults.flatItems.begin(), webResults.flatItems.end(),
      [](const auto& item) { return item.IsWebSearch(); });
  assert(webResult != webResults.flatItems.end());
  assert(webResult->WebSearchUrl() ==
         L"https://example.com/search?q=overlay+crash");

  std::atomic<unsigned long long> newest{request.generation + 1};
  request.query = L"notepad";
  request.latestGeneration = &newest;
  const auto staleResults = feathercast::search_pipeline::ComputeResults(request);
  assert(std::none_of(staleResults.flatItems.begin(), staleResults.flatItems.end(),
                      [](const auto& item) {
                        return item.App().id == L"app:notepad";
                      }));

  return 0;
}
