#include "capability_catalog.hpp"

#include "core.hpp"

#include <iterator>
#include <memory>
#include <mutex>
#include <set>
#include <string_view>
#include <utility>

namespace feathercast::capabilities {
namespace {

struct RawAction {
  app::CapabilityActionKind kind = app::CapabilityActionKind::SeedQuery;
  const wchar_t* query = L"";
  app::BrowseView browseView = app::BrowseView::None;
  app::SettingsCategory settingsCategory = app::SettingsCategory::General;
  app::CommandKind command = app::CommandKind::Settings;
};

constexpr RawAction RawSeed(const wchar_t* query) {
  return {app::CapabilityActionKind::SeedQuery, query, app::BrowseView::None,
          app::SettingsCategory::General, app::CommandKind::Settings};
}

constexpr RawAction RawBrowse(app::BrowseView view) {
  return {app::CapabilityActionKind::OpenBrowse, L"", view,
          app::SettingsCategory::General, app::CommandKind::Settings};
}

constexpr RawAction RawSettings(app::SettingsCategory category) {
  return {app::CapabilityActionKind::OpenSettings, L"", app::BrowseView::None,
          category, app::CommandKind::Settings};
}

constexpr RawAction RawCommand(app::CommandKind command) {
  return {app::CapabilityActionKind::RunCommand, L"", app::BrowseView::None,
          app::SettingsCategory::General, command};
}

struct RawCapability {
  const wchar_t* stableId;
  const wchar_t* category;
  const wchar_t* title;
  const wchar_t* summary;
  const wchar_t* keywords;  // '|'-separated
  const wchar_t* example;
  RawAction action;
};

std::vector<std::wstring> SplitKeywords(std::wstring_view text) {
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

app::CapabilityAction ToAction(const RawAction& raw) {
  app::CapabilityAction action;
  action.kind = raw.kind;
  action.query = raw.query ? raw.query : L"";
  action.browseView = raw.browseView;
  action.settingsCategory = raw.settingsCategory;
  action.command = raw.command;
  return action;
}

app::CapabilityAction Browse(app::BrowseView view) {
  return ToAction(RawBrowse(view));
}

app::CapabilityAction Settings(app::SettingsCategory category) {
  return ToAction(RawSettings(category));
}

constexpr RawCapability kRawCapabilities[] = {
    {L"timers", L"PRODUCTIVITY", L"Timers and stopwatch",
     L"Save named timers, pause or resume them, and measure elapsed time.",
     L"timer|countdown|stopwatch|alarm", L"timer 10m Tea",
     RawBrowse(app::BrowseView::Timers)},
    {L"setting-search", L"CUSTOMIZE", L"Find FeatherCast settings",
     L"Search a setting and jump directly to its control.",
     L"preferences|settings|animations", L"animations",
     RawSeed(L"animations")},
    {L"hidden-apps", L"CUSTOMIZE", L"Unhide apps",
     L"List the apps you hid from results and show them again.",
     L"hidden|unhide|hide|restore|show apps", L"",
     RawCommand(app::CommandKind::HiddenApps)},
    {L"clipboard-favorites", L"PRODUCTIVITY", L"Clipboard favorites",
     L"Use an entry's actions to keep it when older history is removed.",
     L"clipboard|pin|favorites", L"", RawBrowse(app::BrowseView::Clipboard)},
    {L"apps", L"GET STARTED", L"Launch apps",
     L"Find installed desktop, Start Menu, Store, and system apps.",
     L"applications|start menu|programs|launch", L"notepad",
     RawSeed(L"notepad")},
    {L"games", L"GET STARTED", L"Browse installed games",
     L"Find locally installed games from popular Windows launchers.",
     L"steam|epic|gog|ea|ubisoft|battle.net|xbox", L"",
     RawBrowse(app::BrowseView::Games)},
    {L"windows", L"GET STARTED", L"Switch windows",
     L"Find an open window, bring it forward, keep it on top, or end its task.",
     L"open windows|switch|focus|minimize|close|always on top|end task|kill|not responding",
     L"terminal", RawSeed(L"terminal")},
    {L"window-management", L"GET STARTED", L"Arrange windows",
     L"Move an open window to a screen half, center it, or send it to the next display.",
     L"window|left half|right half|center|monitor", L"terminal",
     RawSeed(L"terminal")},
    {L"actions", L"GET STARTED", L"Result actions",
     L"Press Tab or Ctrl+K for pin, hide, administrator, file, and window actions. Ctrl+C copies the selected result; Ctrl+Shift+Enter launches an app elevated.",
     L"keyboard|tab|ctrl k|ctrl shift enter|pin|administrator|ctrl c|copy",
     L"settings", RawSeed(L"settings")},
    {L"calculator", L"SEARCH & TOOLS", L"Calculate",
     L"Type an arithmetic expression and copy the result with Enter.",
     L"math|arithmetic|expression|copy result", L"128 * 4",
     RawSeed(L"128 * 4")},
    {L"conversions", L"SEARCH & TOOLS", L"Convert units and currency",
     L"Convert measurements or cached currency rates directly in search.",
     L"units|currency|measurement|exchange", L"10 km to mi",
     RawSeed(L"10 km to mi")},
    {L"time-utilities", L"SEARCH & TOOLS", L"Check local time and date",
     L"Copy local time, date, ISO week, or the current Unix timestamp.",
     L"time|date|today|iso week|unix timestamp", L"week number",
     RawSeed(L"week number")},
    {L"uuid", L"SEARCH & TOOLS", L"Generate a UUID",
     L"Create and copy a lowercase UUID v4 without leaving the launcher.",
     L"guid|identifier|developer|random", L"generate uuid",
     RawSeed(L"generate uuid")},
    {L"web-search", L"SEARCH & TOOLS", L"Search the web",
     L"Use a configured prefix such as g, ddg, yt, gh, or w. Queries that find little end with a Search the web row.",
     L"browser|google|duckduckgo|youtube|prefix|fallback", L"g FeatherCast",
     RawSeed(L"g FeatherCast")},
    {L"run-command", L"SEARCH & TOOLS", L"Run a command or open a path",
     L"Start with > to run a shell command or open a URL, file, or folder.",
     L"shell|cmd|terminal|run|url|path", L"> notepad", RawSeed(L"> notepad")},
    {L"text-utilities", L"SEARCH & TOOLS", L"Encode, decode, and hash text",
     L"Type base64, base64d, urlencode, urldecode, md5, sha1, sha256, hash, or json followed by text, then copy the result.",
     L"developer|base64|url encode|sha256|md5|json format|minify",
     L"sha256 hello", RawSeed(L"sha256 hello")},
    {L"color-converter", L"SEARCH & TOOLS", L"Convert colors",
     L"Type a HEX, rgb(), or hsl() color to copy it in the other formats.",
     L"colour|hex|rgb|hsl|palette|swatch", L"#ff8800", RawSeed(L"#ff8800")},
    {L"screenshots", L"PRODUCTIVITY", L"Take screenshots",
     L"Capture the full screen or a region, mark it up, then save it to Pictures\\FeatherCast or copy it.",
     L"screenshot|capture|snip|print screen|region", L"screenshot",
     RawSeed(L"screenshot")},
    {L"screen-recording", L"PRODUCTIVITY", L"Record the screen",
     L"Record the full screen or a region to an MP4 file in Videos\\FeatherCast.",
     L"record|video|capture|screencast|region", L"record screen",
     RawSeed(L"record screen")},
    {L"file-preview", L"GET STARTED", L"Preview files",
     L"Select an indexed file or folder and press Ctrl+Space to preview it beside the results.",
     L"quick look|ctrl space|preview|file|keyboard", L"@files",
     RawSeed(L"@files ")},
    {L"emoji", L"SEARCH & TOOLS", L"Search emoji",
     L"Browse emoji and paste the selected character into the previous app.",
     L"picker|emoticon|smiley|paste", L"smile",
     RawBrowse(app::BrowseView::Emoji)},
    {L"symbols", L"SEARCH & TOOLS", L"Search symbols",
     L"Find common technical and typographic symbols and paste them.",
     L"characters|unicode|typography|paste", L":arrow", RawSeed(L":arrow")},
    {L"files", L"PERSONAL CONTENT", L"Find files and folders",
     L"Enable the local index and choose folders from Privacy settings.",
     L"documents|folders|index|local|privacy", L"",
     RawSettings(app::SettingsCategory::Privacy)},
    {L"file-actions", L"PERSONAL CONTENT", L"File actions",
     L"From a file's actions, copy it for Explorer, choose the app that opens it, or show its properties.",
     L"copy file|open with|properties|explorer|paste file", L"",
     RawSettings(app::SettingsCategory::Privacy)},
    {L"clipboard", L"PERSONAL CONTENT", L"Clipboard history",
     L"Search and paste locally protected clipboard text after opting in. Ctrl+Delete removes an entry.",
     L"copy|paste|history|privacy|dpapi|delete", L"",
     RawBrowse(app::BrowseView::Clipboard)},
    {L"phone-notifications", L"PERSONAL CONTENT", L"Phone notifications",
     L"Search recent notifications from your linked Android phone.",
     L"phone|android|notifications|alerts", L"notifications",
     RawCommand(app::CommandKind::PhoneNotifications)},
    {L"phone-photos", L"PERSONAL CONTENT", L"Phone photos",
     L"Browse recent phone photos as thumbnails and open them on this PC.",
     L"phone|android|photos|gallery|pictures", L"photos",
     RawCommand(app::CommandKind::PhonePhotos)},
    {L"phone-clipboard", L"PERSONAL CONTENT", L"Phone clipboard",
     L"Paste text you recently copied on your phone.",
     L"phone|android|clipboard|copied", L"phone clipboard",
     RawCommand(app::CommandKind::PhoneClipboard)},
    {L"phone-media", L"PERSONAL CONTENT", L"Phone media remote",
     L"Pause, skip, and change the volume of what plays on your phone.",
     L"phone|media|music|spotify|remote", L"phone media",
     RawCommand(app::CommandKind::PhoneMedia)},
    {L"phone-messages", L"PERSONAL CONTENT", L"Phone text messages",
     L"Read SMS conversations and reply from the keyboard.",
     L"phone|sms|texts|messages", L"phone messages",
     RawCommand(app::CommandKind::PhoneMessages)},
    {L"phone-files", L"PERSONAL CONTENT", L"Phone files",
     L"Browse the phone's storage and download files to this PC.",
     L"phone|storage|files|folders", L"phone files",
     RawCommand(app::CommandKind::PhoneFiles)},
    {L"snippets", L"PERSONAL CONTENT", L"Use snippets",
     L"Create and search reusable text snippets from the native Library manager.",
     L"text expansion|template|snippets|paste", L"",
     RawSettings(app::SettingsCategory::Library)},
    {L"quicklinks", L"PERSONAL CONTENT", L"Use quicklinks",
     L"Create and open URLs, files, and folders by keyword.",
     L"bookmark|keyword|url|folder|library", L"",
     RawSettings(app::SettingsCategory::Library)},
    {L"system-commands", L"SYSTEM & EXTENSIONS", L"Run system commands",
     L"Control power, volume, media playback, the desktop, and maintenance safely.",
     L"computer|power|volume|media|desktop|maintenance|hibernate", L"lock pc",
     RawSeed(L"lock pc")},
    {L"keep-awake", L"SYSTEM & EXTENSIONS", L"Keep the PC awake",
     L"Block sleep and the display timeout until you turn Keep Awake off again.",
     L"caffeine|awake|no sleep|prevent sleep|display", L"keep awake",
     RawSeed(L"keep awake")},
    {L"windows-settings", L"SYSTEM & EXTENSIONS", L"Open Windows settings",
     L"Search Display, Sound, Bluetooth, Installed Apps, and Windows Update directly.",
     L"ms settings|display|sound|bluetooth|windows update", L"display settings",
     RawSeed(L"display settings")},
    {L"plugins", L"SYSTEM & EXTENSIONS", L"Use native extensions",
     L"Install trusted native plugins that add searchable results and actions.",
     L"extensions|dll|plugin host|custom results", L"",
     RawSettings(app::SettingsCategory::Extensions)},
    {L"shortcut", L"SYSTEM & EXTENSIONS", L"Change the global shortcut",
     L"Record the key combination that opens FeatherCast from anywhere.",
     L"hotkey|keyboard|alt space|open launcher", L"",
     RawSettings(app::SettingsCategory::Shortcut)},
};

std::mutex g_CapabilitySearchMutex;
std::shared_ptr<const std::vector<core::PreparedSearchItem>> g_CapabilitySearchItems;

std::shared_ptr<const std::vector<core::PreparedSearchItem>>
PreparedCapabilitySearchItems() {
  {
    std::lock_guard<std::mutex> lock(g_CapabilitySearchMutex);
    if (g_CapabilitySearchItems) return g_CapabilitySearchItems;
  }
  const auto& catalog = Catalog();
  auto built = std::make_shared<std::vector<core::PreparedSearchItem>>();
  built->reserve(catalog.size());
  for (const auto& descriptor : catalog) {
    core::SearchItem item;
    item.id = descriptor.stableId;
    item.name = descriptor.title;
    item.source = descriptor.category;
    item.keywords = descriptor.keywords;
    item.keywords.push_back(descriptor.summary);
    item.keywords.push_back(descriptor.example);
    built->push_back(core::PrepareSearchItem(std::move(item)));
  }
  std::shared_ptr<const std::vector<core::PreparedSearchItem>> result;
  {
    std::lock_guard<std::mutex> lock(g_CapabilitySearchMutex);
    if (!g_CapabilitySearchItems) g_CapabilitySearchItems = built;
    result = g_CapabilitySearchItems;
  }
  return result;
}

}  // namespace

const std::vector<CapabilityDescriptor>& Catalog() {
  // Immutable for the process lifetime so raw references and pointers returned
  // by Catalog() and Search() can never dangle when FreeCapabilityMemory()
  // drops the PreparedSearchItem index on another thread.
  static const std::vector<CapabilityDescriptor> kCatalog = [] {
    std::vector<CapabilityDescriptor> list;
    list.reserve(std::size(kRawCapabilities));
    for (const auto& raw : kRawCapabilities) {
      list.push_back({
          raw.stableId,
          raw.category,
          raw.title,
          raw.summary,
          SplitKeywords(raw.keywords),
          raw.example,
          ToAction(raw.action),
      });
    }
    return list;
  }();
  return kCatalog;
}

void FreeCapabilityMemory() {
  std::shared_ptr<const std::vector<core::PreparedSearchItem>> stale;
  {
    std::lock_guard<std::mutex> lock(g_CapabilitySearchMutex);
    stale = std::move(g_CapabilitySearchItems);
  }
}

std::vector<const CapabilityDescriptor*> Search(const std::wstring& query) {
  const auto& catalog = Catalog();
  const auto prepared = PreparedCapabilitySearchItems();
  const auto matches = core::SearchPrepared(query, *prepared);
  std::vector<const CapabilityDescriptor*> results;
  results.reserve(matches.size());
  for (const auto index : matches) results.push_back(&catalog[index]);
  return results;
}

app::DisplayItem Display(const CapabilityDescriptor& descriptor) {
  app::DisplayItem item;
  auto& capability = item.MutableCapability();
  capability.stableId = descriptor.stableId;
  capability.category = descriptor.category;
  capability.title = descriptor.title;
  capability.summary = descriptor.summary;
  capability.example = descriptor.example;
  capability.action = descriptor.action;
  return item;
}

app::DisplayItem EmptyStateDisplay(EmptyStateAction action) {
  app::DisplayItem item;
  auto& capability = item.MutableCapability();
  capability.category = L"NEXT STEP";
  switch (action) {
    case EmptyStateAction::Discover:
      capability.stableId = L"empty:discover";
      capability.title = L"Open Discover FeatherCast";
      capability.summary =
          L"Browse built-in features, examples, and search scopes.";
      capability.action = Browse(app::BrowseView::Capabilities);
      break;
    case EmptyStateAction::MoreTools:
      capability.stableId = L"empty:more-tools";
      capability.title = L"More tools";
      capability.summary =
          L"Browse clipboard, snippets, capture tools, settings, and more.";
      capability.action = Browse(app::BrowseView::Capabilities);
      break;
    case EmptyStateAction::ClipboardPrivacy:
      capability.stableId = L"empty:clipboard-privacy";
      capability.title = L"Enable clipboard history in Privacy";
      capability.summary =
          L"Open Privacy settings to opt in to local clipboard history.";
      capability.action = Settings(app::SettingsCategory::Privacy);
      break;
    case EmptyStateAction::FilesPrivacy:
      capability.stableId = L"empty:files-privacy";
      capability.title = L"Enable file search in Privacy";
      capability.summary =
          L"Open Privacy settings to enable the local file index.";
      capability.action = Settings(app::SettingsCategory::Privacy);
      break;
    case EmptyStateAction::ConfigureIndexedFolders:
      capability.stableId = L"empty:configure-indexed-folders";
      capability.title = L"Configure indexed folders";
      capability.summary =
          L"Choose fixed local folders from Privacy settings.";
      capability.action = Settings(app::SettingsCategory::Privacy);
      break;
  }
  return item;
}

bool ValidateCatalog(std::wstring* error) {
  std::set<std::wstring_view> ids;
  for (const auto& capability : kRawCapabilities) {
    const std::wstring_view id = capability.stableId ? capability.stableId : L"";
    const std::wstring_view category = capability.category ? capability.category : L"";
    const std::wstring_view title = capability.title ? capability.title : L"";
    const std::wstring_view summary = capability.summary ? capability.summary : L"";
    if (id.empty() || category.empty() || title.empty() || summary.empty() ||
        !ids.insert(id).second) {
      if (error) {
        *error = L"Capability identifiers must be unique and visible metadata must be complete.";
      }
      return false;
    }
    if (capability.action.kind == app::CapabilityActionKind::OpenBrowse &&
        capability.action.browseView == app::BrowseView::None) {
      if (error) *error = L"Browse capabilities require a browse destination.";
      return false;
    }
    const std::wstring_view actionQuery =
        capability.action.query ? capability.action.query : L"";
    if (capability.action.kind == app::CapabilityActionKind::SeedQuery &&
        actionQuery.empty()) {
      if (error) *error = L"Query capabilities require a non-empty example.";
      return false;
    }
  }
  return true;
}

}  // namespace feathercast::capabilities
