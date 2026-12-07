#include "app_types.hpp"
#include "file_content.hpp"
#include "file_index_service.hpp"
#include "file_search_service.hpp"
#include "preview_service.hpp"
#include "search_scope.hpp"
#include "search_pipeline.hpp"
#include "storage.hpp"
#include "test_framework.hpp"

#include <sqlite3.h>
#include <windows.h>

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace {

void WriteBytes(const std::filesystem::path& path,
                const std::vector<unsigned char>& bytes) {
  std::ofstream output(path, std::ios::binary);
  assert(output.good());
  output.write(reinterpret_cast<const char*>(bytes.data()),
               static_cast<std::streamsize>(bytes.size()));
  assert(output.good());
}

int Scalar(sqlite3* database, const char* sql) {
  sqlite3_stmt* statement = nullptr;
  assert(sqlite3_prepare_v2(database, sql, -1, &statement, nullptr) == SQLITE_OK);
  assert(sqlite3_step(statement) == SQLITE_ROW);
  const int value = sqlite3_column_int(statement, 0);
  sqlite3_finalize(statement);
  return value;
}

std::string ScalarText(sqlite3* database, const char* sql) {
  sqlite3_stmt* statement = nullptr;
  assert(sqlite3_prepare_v2(database, sql, -1, &statement, nullptr) == SQLITE_OK);
  assert(sqlite3_step(statement) == SQLITE_ROW);
  const auto* value = sqlite3_column_text(statement, 0);
  const std::string text = value ? reinterpret_cast<const char*>(value) : "";
  sqlite3_finalize(statement);
  return text;
}

feathercast::storage::FileIndexEntry Entry(
    const std::filesystem::path& path, std::wstring content,
    long long indexedAt, long long writeTime) {
  feathercast::storage::FileIndexEntry entry;
  entry.path = path.wstring();
  entry.name = path.filename().wstring();
  entry.iconKey = L"file:" + entry.path;
  entry.lastWriteTime = writeTime;
  entry.size = 64;
  entry.indexedAt = indexedAt;
  entry.root = path.parent_path().wstring();
  entry.contentState = static_cast<int>(
      feathercast::file_content::State::Indexed);
  entry.contentBytes = static_cast<long long>(content.size());
  entry.scanGeneration = 9;
  entry.contentText = std::move(content);
  return entry;
}

feathercast::app::AppEntry App(const std::filesystem::path& path,
                               long long writeTime) {
  feathercast::app::AppEntry app;
  app.id = L"file:" + path.wstring();
  app.name = path.filename().wstring();
  app.path = path.wstring();
  app.source = L"file";
  app.fileLastWriteTime = writeTime;
  return app;
}

}  // namespace

int main() {
  namespace content = feathercast::file_content;
  namespace scope = feathercast::search_scope;

  {
    const auto plain = scope::Parse(L"  report  ");
    assert(plain.scope == scope::Scope::All);
    assert(!plain.recognized);
    assert(plain.terms == L"report");

    const auto files = scope::Parse(L" @FiLeS\t quarterly report ");
    assert(files.scope == scope::Scope::Files);
    assert(files.recognized);
    assert(files.token == L"@files");
    assert(files.terms == L"quarterly report");
    assert(scope::Parse(L"@files").terms.empty());
    assert(scope::Token(scope::Scope::Files) == L"@files");
    assert(scope::Token(scope::Scope::All).empty());

    const auto allSuggestions = scope::Suggestions(L"@");
    assert(allSuggestions.size() == 8);
    const auto fileSuggestions = scope::Suggestions(L"@fi");
    assert(fileSuggestions.size() == 1);
    assert(fileSuggestions.front()->scope == scope::Scope::Files);
    assert(scope::Parse(L"@fi").suggestionMode);
    assert(scope::Suggestions(L"@filesx").empty());
    const auto incompleteWithTerms = scope::Parse(L"@fi report");
    assert(!incompleteWithTerms.suggestionMode);
    assert(incompleteWithTerms.terms == L"@fi report");
  }

  {
    auto snapshot = std::make_shared<feathercast::app::SearchSnapshot>();
    feathercast::app::DisplayItem app;
    {
      auto& entry = app.MutableApp();
      entry.id = L"app:common";
      entry.name = L"Common App";
      entry.source = L"shortcut";
    }
    feathercast::core::SearchItem appSearch;
    appSearch.id = app.App().id;
    appSearch.name = app.App().name;
    appSearch.kind = L"app";
    appSearch.source = app.App().source;
    snapshot->pool.push_back(app);
    snapshot->searchItems.push_back(
        feathercast::core::PrepareSearchItem(appSearch));

    feathercast::app::DisplayItem command;
    {
      auto& cmd = command.MutableCommand();
      cmd.command = feathercast::app::CommandKind::Settings;
      cmd.name = L"Common Command";
    }
    feathercast::core::SearchItem commandSearch;
    commandSearch.id = L"command:common";
    commandSearch.name = command.CommandName();
    commandSearch.kind = L"command";
    commandSearch.source = L"command";
    snapshot->pool.push_back(command);
    snapshot->searchItems.push_back(
        feathercast::core::PrepareSearchItem(commandSearch));

    feathercast::app::QueryRequest request;
    request.generation = 3;
    request.query = L"common";
    request.limit = 20;
    request.snapshot = snapshot;
    request.scope = scope::Scope::Apps;
    auto scopedResults = feathercast::search_pipeline::ComputeResults(request);
    assert(scopedResults.flatItems.size() == 1);
    assert(scopedResults.flatItems.front().App().id == app.App().id);
    request.scope = scope::Scope::Commands;
    scopedResults = feathercast::search_pipeline::ComputeResults(request);
    assert(scopedResults.flatItems.size() == 1);
    assert(scopedResults.flatItems.front().IsCommand());

    request.scope = scope::Scope::All;
    request.query = L"@";
    scopedResults = feathercast::search_pipeline::ComputeResults(request);
    assert(scopedResults.sections.size() == 1);
    assert(scopedResults.sections.front().title == L"Search scopes");
    assert(scopedResults.flatItems.size() == 6);
    assert(scopedResults.flatItems.back().IsSectionExpander());
  }

  wchar_t temporary[MAX_PATH]{};
  assert(GetTempPathW(MAX_PATH, temporary) > 0);
  const auto root = std::filesystem::path(temporary) /
                    (L"FeatherCastSearchFilesTests-" +
                     std::to_wstring(GetCurrentProcessId()) + L"-" +
                     std::to_wstring(GetTickCount64()));
  std::error_code error;
  std::filesystem::create_directories(root, error);
  assert(!error);

  {
    assert(content::Supports(root / L"NOTE.TXT"));
    assert(!content::Supports(root / L"image.PNG"));
    assert(content::IsImage(root / L"image.PNG"));
    assert(!content::Supports(root / L"binary.exe"));

    const auto utf8 = root / L"utf8.txt";
    WriteBytes(utf8, {0xef, 0xbb, 0xbf, 'G', 'r', 0xc3, 0xbc, 0xc3, 0x9f,
                      'e'});
    const auto utf8Result = content::Extract(utf8);
    assert(utf8Result.state == content::State::Indexed);
    assert(utf8Result.text == L"Gr\u00fc\u00dfe");

    const auto utf16Le = root / L"utf16-le.txt";
    WriteBytes(utf16Le, {0xff, 0xfe, 'A', 0, 'B', 0});
    assert(content::Extract(utf16Le).text == L"AB");
    const auto utf16Be = root / L"utf16-be.txt";
    WriteBytes(utf16Be, {0xfe, 0xff, 0, 'A', 0, 'B'});
    assert(content::Extract(utf16Be).text == L"AB");

    const auto binary = root / L"binary.txt";
    WriteBytes(binary, {'A', 0, 'B'});
    assert(content::Extract(binary).state == content::State::Binary);
    assert(content::Extract(utf8, 3).state == content::State::TooLarge);
    assert(content::Extract(root / L"missing.txt").state ==
           content::State::Unavailable);
    assert(content::Extract(root / L"binary.exe").state ==
           content::State::Unsupported);
  }

  {
    using feathercast::files::MatchesRelativePathExclusion;
    assert(MatchesRelativePathExclusion(
        L"Private\\Secret.TXT", {L"private/**"}));
    assert(MatchesRelativePathExclusion(L"draft.TMP", {L"**/*.tmp"}));
    assert(MatchesRelativePathExclusion(
        L"src\\generated/cache.txt", {L"src/*/cache.txt"}));
    assert(!MatchesRelativePathExclusion(
        L"src/generated/nested/cache.txt", {L"src/*/cache.txt"}));
    assert(MatchesRelativePathExclusion(L"cache", {L"cache/**"}));
    assert(!MatchesRelativePathExclusion(
        L"public/secret.txt", {L"private/**"}));

    feathercast::storage::FileIndexEntry oldOnline;
    oldOnline.path = L"C:\\Online\\old.txt";
    oldOnline.name = L"old.txt";
    oldOnline.root = L"C:\\Online";
    oldOnline.lastWriteTime = 1;
    feathercast::storage::FileIndexEntry oldOffline;
    oldOffline.path = L"C:\\Offline\\keep.txt";
    oldOffline.name = L"keep.txt";
    oldOffline.root = L"C:\\Offline";
    oldOffline.lastWriteTime = 2;
    oldOffline.contentText = L"preserved offline content";
    feathercast::storage::FileIndexEntry removed;
    removed.path = L"C:\\Removed\\drop.txt";
    removed.name = L"drop.txt";
    removed.root = L"C:\\Removed";
    removed.lastWriteTime = 3;
    feathercast::storage::FileIndexEntry excludedOffline;
    excludedOffline.path = L"C:\\Offline\\private\\drop.txt";
    excludedOffline.name = L"drop.txt";
    excludedOffline.root = L"C:\\Offline";
    excludedOffline.lastWriteTime = 5;
    feathercast::storage::FileIndexEntry newOnline;
    newOnline.path = L"C:\\Online\\new.txt";
    newOnline.name = L"new.txt";
    newOnline.root = L"C:\\Online";
    newOnline.lastWriteTime = 4;
    newOnline.indexedAt = 100;
    const auto merged = feathercast::files::MergeFileIndexEntries(
        {oldOnline, oldOffline, removed, excludedOffline}, {newOnline},
        {L"C:\\Online", L"C:\\Offline"}, {L"C:\\Online"}, 100,
        {L"private/**"});
    assert(merged.size() == 2);
    assert(std::any_of(merged.begin(), merged.end(), [](const auto& entry) {
      return entry.path == L"C:\\Online\\new.txt";
    }));
    assert(std::any_of(merged.begin(), merged.end(), [](const auto& entry) {
      return entry.path == L"C:\\Offline\\keep.txt" &&
             entry.contentText == L"preserved offline content";
    }));
    assert(std::none_of(merged.begin(), merged.end(), [](const auto& entry) {
      return entry.path.find(L"old.txt") != std::wstring::npos ||
             entry.path.find(L"drop.txt") != std::wstring::npos;
    }));

    // Roots in another spelling (slashes, case, trailing separator) still
    // identify the same folders: the offline folder keeps its entries and the
    // online folder drops its stale ones.
    const auto respelled = feathercast::files::MergeFileIndexEntries(
        {oldOnline, oldOffline, removed}, {newOnline},
        {L"c:/online/", L"C:/OFFLINE"}, {L"C:\\ONLINE\\"}, 100);
    assert(respelled.size() == 2);
    assert(std::any_of(respelled.begin(), respelled.end(), [](const auto& entry) {
      return entry.path == L"C:\\Online\\new.txt";
    }));
    assert(std::any_of(respelled.begin(), respelled.end(), [](const auto& entry) {
      return entry.path == L"C:\\Offline\\keep.txt";
    }));

    {
      using feathercast::filesystem_semantics::PathKey;
      using feathercast::filesystem_semantics::SamePath;
      assert(SamePath(L"D:/Notes/./", L"d:\\notes"));
      assert(SamePath(L"D:\\NOTES\\", L"d:/notes"));
      assert(SamePath(L"C:\\Gr\u00dc\u00dfe", L"c:\\gr\u00fc\u00dfe"));
      assert(!SamePath(L"D:\\Notes", L"D:\\Notes2"));
      assert(PathKey(L"C:\\") == L"c:\\");
      assert(PathKey(L"C:/Users//x/../y/") == L"c:\\users\\y");
    }

    const auto cleanupDatabase = root / L"exclusion-cleanup.db";
    feathercast::storage::Storage cleanupStorage;
    assert(cleanupStorage.Open(cleanupDatabase));
    assert(cleanupStorage.UpdateFileIndex(
        {oldOnline, oldOffline, excludedOffline}));
    assert(cleanupStorage.UpdateFileIndex(merged, {L"C:\\Offline"}));
    const auto persisted = cleanupStorage.LoadFileIndex(100);
    assert(std::none_of(persisted.begin(), persisted.end(), [](const auto& entry) {
      return entry.path == L"C:\\Offline\\private\\drop.txt";
    }));
    assert(std::any_of(persisted.begin(), persisted.end(), [](const auto& entry) {
      return entry.path == L"C:\\Offline\\keep.txt";
    }));
    cleanupStorage.Close();
    assert(!feathercast::files::IsFixedLocalIndexRoot(
        std::filesystem::path(L"\\\\server\\share")));
  }

  {
    // Broken watches back off exponentially up to a minute, with the first
    // retry as quick as the normal change debounce.
    using feathercast::files::WatchRetryDelay;
    using std::chrono::milliseconds;
    static_assert(WatchRetryDelay(0) == milliseconds(250));
    static_assert(WatchRetryDelay(1) == milliseconds(250));
    static_assert(WatchRetryDelay(2) == milliseconds(500));
    static_assert(WatchRetryDelay(3) == milliseconds(1000));
    static_assert(WatchRetryDelay(8) == milliseconds(32000));
    static_assert(WatchRetryDelay(9) == milliseconds(60000));
    static_assert(WatchRetryDelay(1000) == milliseconds(60000));
    std::chrono::milliseconds total{0};
    for (std::size_t attempt = 1;
         attempt <= feathercast::files::kMaxWatchRetries; ++attempt) {
      assert(WatchRetryDelay(attempt) >= WatchRetryDelay(attempt - 1));
      total += WatchRetryDelay(attempt);
    }
    // A watch that keeps failing gives up after about a minute, instead of
    // rescanning its roots forever.
    assert(total < std::chrono::minutes(2));
  }

  {
    const auto indexedRoot = root / L"indexed-root";
    auto deep = indexedRoot;
    for (int level = 0; level < 6; ++level) {
      deep /= L"level-" + std::to_wstring(level);
    }
    std::filesystem::create_directories(deep, error);
    assert(!error);
    const auto deepFile = deep / L"deep.txt";
    WriteBytes(deepFile, {'d', 'e', 'e', 'p'});
    const auto generated = indexedRoot / L"build" / L"generated.txt";
    std::filesystem::create_directories(generated.parent_path(), error);
    assert(!error);
    WriteBytes(generated, {'g', 'e', 'n'});
    const auto privateFile = indexedRoot / L"private" / L"secret.txt";
    std::filesystem::create_directories(privateFile.parent_path(), error);
    assert(!error);
    WriteBytes(privateFile, {'s', 'e', 'c', 'r', 'e', 't'});
    const auto temporaryFile = indexedRoot / L"level-0" / L"draft.tmp";
    WriteBytes(temporaryFile, {'t', 'm', 'p'});

    std::mutex mutex;
    std::condition_variable ready;
    feathercast::files::IndexStatus latest;
    feathercast::files::FileIndexService index(
        [&](feathercast::files::IndexStatus status) {
          {
            std::lock_guard lock(mutex);
            latest = std::move(status);
          }
          ready.notify_all();
        });
    const auto contains = [&](const std::filesystem::path& path) {
      return std::any_of(latest.entries.begin(), latest.entries.end(),
                         [&](const auto& entry) {
                           return std::filesystem::path(entry.path) == path;
                         });
    };
    index.Start();
    assert(index.Reconfigure({11, {indexedRoot.wstring()}, 100, false,
                              {L"private/**", L"**/*.tmp"}}));
    {
      std::unique_lock lock(mutex);
      assert(ready.wait_for(lock, std::chrono::seconds(5),
                            [&] { return contains(deepFile); }));
    }
    assert(!contains(generated));
    assert(!contains(privateFile));
    assert(!contains(temporaryFile));

    assert(index.Reconfigure({12, {indexedRoot.wstring()}, 100, false,
                              {L"private/**", L"**/*.tmp",
                               L"**/deep.txt"}}));
    {
      std::unique_lock lock(mutex);
      assert(ready.wait_for(lock, std::chrono::seconds(5),
                            [&] { return latest.generation == 12; }));
    }
    assert(!contains(deepFile));

    const auto watched = deep / L"watched.txt";
    WriteBytes(watched, {'n', 'e', 'w'});
    {
      std::unique_lock lock(mutex);
      assert(ready.wait_for(lock, std::chrono::seconds(5),
                            [&] { return contains(watched); }));
    }
    const auto renamed = deep / L"renamed.txt";
    std::filesystem::rename(watched, renamed, error);
    assert(!error);
    {
      std::unique_lock lock(mutex);
      assert(ready.wait_for(lock, std::chrono::seconds(5), [&] {
        return contains(renamed) && !contains(watched);
      }));
    }
    std::filesystem::remove(renamed, error);
    assert(!error);
    {
      std::unique_lock lock(mutex);
      assert(ready.wait_for(lock, std::chrono::seconds(5),
                            [&] { return !contains(renamed); }));
    }
    index.Stop();
  }

  {
    const auto limitedRoot = root / L"limited-root";
    std::filesystem::create_directories(limitedRoot, error);
    assert(!error);
    const auto oldFile = limitedRoot / L"old.txt";
    const auto middleFile = limitedRoot / L"middle.txt";
    const auto newestFile = limitedRoot / L"newest.txt";
    WriteBytes(oldFile, {'o'});
    WriteBytes(middleFile, {'m'});
    WriteBytes(newestFile, {'n'});
    const auto baseTime = std::filesystem::file_time_type::clock::now();
    std::filesystem::last_write_time(
        oldFile, baseTime - std::chrono::seconds(3), error);
    assert(!error);
    std::filesystem::last_write_time(
        middleFile, baseTime - std::chrono::seconds(2), error);
    assert(!error);
    std::filesystem::last_write_time(newestFile, baseTime, error);
    assert(!error);

    std::mutex mutex;
    std::condition_variable ready;
    feathercast::files::IndexStatus latest;
    feathercast::files::FileIndexService index(
        [&](feathercast::files::IndexStatus status) {
          {
            std::lock_guard lock(mutex);
            latest = std::move(status);
          }
          ready.notify_all();
        });
    index.Start();
    assert(index.Reconfigure({30, {limitedRoot.wstring()}, 2, false}));
    {
      std::unique_lock lock(mutex);
      assert(ready.wait_for(lock, std::chrono::seconds(5),
                            [&] { return latest.generation == 30; }));
    }
    assert(latest.entries.size() == 2);
    const auto contains = [&](const std::filesystem::path& path) {
      return std::any_of(latest.entries.begin(), latest.entries.end(),
                         [&](const auto& entry) {
                           return std::filesystem::path(entry.path) == path;
                         });
    };
    assert(contains(middleFile));
    assert(contains(newestFile));
    assert(!contains(oldFile));
    index.Stop();
  }

  {
    // A follow-up scan reuses what the last scan learned about files that kept
    // their size and write time, and reads changed files again.
    const auto carryRoot = root / L"carry-root";
    std::filesystem::create_directories(carryRoot, error);
    assert(!error);
    const auto stableFile = carryRoot / L"stable.txt";
    const std::string stableText = "stable text content";
    WriteBytes(stableFile, {stableText.begin(), stableText.end()});

    std::mutex mutex;
    std::condition_variable ready;
    feathercast::files::IndexStatus latest;
    feathercast::files::FileIndexService index(
        [&](feathercast::files::IndexStatus status) {
          {
            std::lock_guard lock(mutex);
            latest = std::move(status);
          }
          ready.notify_all();
        });
    const auto find = [&](const std::filesystem::path& path)
        -> const feathercast::storage::FileIndexEntry* {
      for (const auto& entry : latest.entries) {
        if (std::filesystem::path(entry.path) == path) return &entry;
      }
      return nullptr;
    };
    constexpr int kIndexed = static_cast<int>(content::State::Indexed);
    index.Start();
    assert(index.Reconfigure({60, {carryRoot.wstring()}, 100, true}));
    {
      std::unique_lock lock(mutex);
      assert(ready.wait_for(lock, std::chrono::seconds(5),
                            [&] { return find(stableFile) != nullptr; }));
      const auto* stable = find(stableFile);
      assert(stable->contentState == kIndexed);
      assert(stable->contentText == L"stable text content");
      assert(!stable->contentUnchanged);
    }

    // The watcher may not be armed yet when the first scan has just been
    // delivered, so a change is repeated until a scan reports it.
    const auto changeUntil = [&](const auto& write, const auto& reported) {
      for (int attempt = 0; attempt < 5; ++attempt) {
        write();
        std::unique_lock lock(mutex);
        if (ready.wait_for(lock, std::chrono::seconds(2), reported)) {
          return true;
        }
      }
      return false;
    };

    const auto addedFile = carryRoot / L"added.txt";
    assert(changeUntil(
        [&] { WriteBytes(addedFile, {'a', 'd', 'd', 'e', 'd'}); },
        [&] {
          const auto* stable = find(stableFile);
          return find(addedFile) != nullptr && stable != nullptr &&
                 stable->contentUnchanged && stable->contentState == kIndexed &&
                 stable->contentBytes ==
                     static_cast<long long>(stableText.size()) &&
                 stable->contentText.empty();
        }));

    const std::string changedText = "changed stable text content, longer";
    assert(changeUntil(
        [&] { WriteBytes(stableFile, {changedText.begin(), changedText.end()}); },
        [&] {
          const auto* stable = find(stableFile);
          return stable != nullptr && !stable->contentUnchanged &&
                 stable->contentText == L"changed stable text content, longer";
        }));
    index.Stop();
  }

  {
    const auto previewPath = root / L"preview.txt";
    std::vector<unsigned char> previewBytes(18000, 'x');
    constexpr std::string_view marker = "needle";
    std::copy(marker.begin(), marker.end(), previewBytes.begin() + 9000);
    WriteBytes(previewPath, previewBytes);

    std::mutex mutex;
    std::condition_variable ready;
    bool received = false;
    feathercast::preview::Result result;
    feathercast::preview::PreviewService preview(
        [&](feathercast::preview::Result value) {
          {
            std::lock_guard lock(mutex);
            result = std::move(value);
            received = true;
          }
          ready.notify_one();
        });
    preview.Start();
    assert(preview.Load({20, previewPath, L"needle"}));
    {
      std::unique_lock lock(mutex);
      assert(ready.wait_for(lock, std::chrono::seconds(3),
                            [&] { return received; }));
    }
    assert(result.generation == 20);
    assert(result.kind == feathercast::preview::Kind::Text);
    assert(result.text.size() <= 16 * 1024 / sizeof(wchar_t));
    assert(result.text.find(L"needle") != std::wstring::npos);

    std::filesystem::remove(previewPath, error);
    assert(!error);
    {
      std::lock_guard lock(mutex);
      received = false;
    }
    assert(preview.Load({21, previewPath, L""}));
    {
      std::unique_lock lock(mutex);
      assert(ready.wait_for(lock, std::chrono::seconds(3),
                            [&] { return received; }));
    }
    assert(result.generation == 21);
    assert(result.kind == feathercast::preview::Kind::Error);
    preview.Stop();
  }

  {
    // A throwing result sink and a throwing error sink must not end the
    // worker thread (which would terminate the app): the next request still
    // gets an answer.
    const auto previewPath = root / L"preview-sink.txt";
    WriteBytes(previewPath, {'o', 'k'});
    std::mutex mutex;
    std::condition_variable ready;
    int calls = 0;
    int errors = 0;
    feathercast::preview::PreviewService preview(
        [&](feathercast::preview::Result) {
          int call = 0;
          {
            std::lock_guard lock(mutex);
            call = ++calls;
          }
          ready.notify_one();
          if (call == 1) throw std::runtime_error("sink failed");
        },
        [&](std::exception_ptr) {
          {
            std::lock_guard lock(mutex);
            ++errors;
          }
          throw std::runtime_error("error sink failed");
        });
    preview.Start();
    assert(preview.Load({30, previewPath, L""}));
    {
      std::unique_lock lock(mutex);
      assert(ready.wait_for(lock, std::chrono::seconds(3),
                            [&] { return calls == 1; }));
    }
    assert(preview.Load({31, previewPath, L""}));
    {
      std::unique_lock lock(mutex);
      assert(ready.wait_for(lock, std::chrono::seconds(3),
                            [&] { return calls == 2; }));
      assert(errors == 1);
    }
    preview.Stop();
    std::filesystem::remove(previewPath, error);
  }

  {
    const auto legacyPath = root / L"legacy-v2.db";
    sqlite3* database = nullptr;
    assert(sqlite3_open16(legacyPath.c_str(), &database) == SQLITE_OK);
    assert(sqlite3_exec(
               database,
               "CREATE TABLE file_index (path TEXT PRIMARY KEY,name TEXT NOT NULL,"
               "is_directory INTEGER NOT NULL,icon_key TEXT NOT NULL,"
               "last_write_time INTEGER NOT NULL,size INTEGER NOT NULL,"
               "indexed_at INTEGER NOT NULL);"
               "INSERT INTO file_index VALUES"
               "('C:/legacy.txt','legacy.txt',0,'legacy',7,12,9);"
               "CREATE TABLE clipboard_history (id INTEGER PRIMARY KEY AUTOINCREMENT,"
               "text TEXT NOT NULL,preview TEXT NOT NULL,captured_at INTEGER NOT NULL,"
               "content_hash TEXT NOT NULL DEFAULT '',encrypted INTEGER NOT NULL DEFAULT 0);"
               "INSERT INTO clipboard_history(text,preview,captured_at,content_hash,encrypted) "
               "VALUES('preserved clipboard','preserved',42,'hash',0);"
               "PRAGMA user_version=2;",
               nullptr, nullptr, nullptr) == SQLITE_OK);
    sqlite3_close(database);

    feathercast::storage::Storage migrated;
    assert(migrated.Open(legacyPath));
    const auto migratedFiles = migrated.LoadFileIndex();
    assert(migratedFiles.size() == 1);
    assert(migratedFiles.front().id > 0);
    assert(migratedFiles.front().name == L"legacy.txt");
    const auto migratedClipboard = migrated.LoadClipboardHistory();
    assert(migratedClipboard.size() == 1);
    assert(migratedClipboard.front().text == L"preserved clipboard");
    migrated.Close();
    assert(std::filesystem::exists(legacyPath.wstring() + L".pre-v3.bak"));

    const auto futurePath = root / L"future.db";
    assert(sqlite3_open16(futurePath.c_str(), &database) == SQLITE_OK);
    assert(sqlite3_exec(database, "PRAGMA user_version=5;", nullptr, nullptr,
                        nullptr) == SQLITE_OK);
    sqlite3_close(database);
    feathercast::storage::Storage future;
    assert(!future.Open(futurePath));
    assert(sqlite3_open16(futurePath.c_str(), &database) == SQLITE_OK);
    assert(Scalar(database, "PRAGMA user_version;") == 5);
    sqlite3_close(database);
  }

  {
    // Entries the scanner did not read again keep their stored full-text row,
    // but only while that row still describes the same file version.
    const auto carryDatabase = root / L"carry-forward.db";
    const auto keptPath = root / L"carry-kept.txt";
    const auto stalePath = root / L"carry-stale.txt";
    const auto neverPath = root / L"carry-never.txt";
    feathercast::storage::Storage storage;
    assert(storage.Open(carryDatabase));
    const auto keptFirst = Entry(keptPath, L"keptterm alpha", 100, 20);
    const auto staleFirst = Entry(stalePath, L"staleterm beta", 100, 10);
    assert(storage.UpdateFileIndex({keptFirst, staleFirst}));

    auto keptCarried = keptFirst;
    keptCarried.indexedAt = 200;
    keptCarried.contentText.clear();
    keptCarried.contentUnchanged = true;
    auto staleCarried = staleFirst;
    staleCarried.indexedAt = 200;
    staleCarried.lastWriteTime += 1;
    staleCarried.contentText.clear();
    staleCarried.contentUnchanged = true;
    auto neverCarried = Entry(neverPath, L"", 200, 5);
    neverCarried.contentBytes = 3;
    neverCarried.contentUnchanged = true;
    const auto rescanned =
        Entry(root / L"carry-new.txt", L"newterm gamma", 200, 30);
    const std::vector<feathercast::storage::FileIndexEntry> next = {
        keptCarried, staleCarried, neverCarried, rescanned};
    assert((storage.EntriesWithoutStoredContent(next) ==
            std::vector<std::size_t>{1, 2}));
    assert(storage.UpdateFileIndex(next));
    storage.Close();

    constexpr int kIndexed = static_cast<int>(content::State::Indexed);
    sqlite3* database = nullptr;
    assert(sqlite3_open16(carryDatabase.c_str(), &database) == SQLITE_OK);
    assert(Scalar(database, "SELECT count(*) FROM file_index;") == 4);
    assert(Scalar(database,
                  "SELECT count(*) FROM file_content_fts WHERE "
                  "file_content_fts MATCH 'alpha';") == 1);
    assert(Scalar(database,
                  "SELECT count(*) FROM file_content_fts WHERE "
                  "file_content_fts MATCH 'beta';") == 0);
    assert(Scalar(database,
                  "SELECT count(*) FROM file_content_fts WHERE "
                  "file_content_fts MATCH 'gamma';") == 1);
    assert(Scalar(database,
                  "SELECT content_state FROM file_index "
                  "WHERE name='carry-kept.txt';") == kIndexed);
    assert(Scalar(database,
                  "SELECT content_bytes FROM file_index "
                  "WHERE name='carry-kept.txt';") ==
           static_cast<int>(keptFirst.contentBytes));
    // No matching stored row: the entry does not claim content it lacks.
    assert(Scalar(database,
                  "SELECT content_state FROM file_index "
                  "WHERE name='carry-stale.txt';") == 0);
    assert(Scalar(database,
                  "SELECT content_state FROM file_index "
                  "WHERE name='carry-never.txt';") == 0);
    assert(Scalar(database,
                  "SELECT content_bytes FROM file_index "
                  "WHERE name='carry-never.txt';") == 0);
    assert(Scalar(database,
                  "SELECT count(*) FROM file_content_fts WHERE rowid="
                  "(SELECT id FROM file_index WHERE name='carry-never.txt');") ==
           0);
    sqlite3_close(database);
  }

  const auto databasePath = root / L"feathercast.db";
  const auto metadataMatch = root / L"sharedterm-name.txt";
  const auto contentOnly = root / L"content-only.txt";
  {
    feathercast::storage::Storage storage;
    assert(storage.Open(databasePath));
    auto first = Entry(metadataMatch, L"sharedterm alpha unique", 100, 20);
    auto second = Entry(contentOnly, L"sharedterm orphan content", 100, 10);
    assert(storage.UpdateFileIndex({first, second}));
    storage.Close();

    sqlite3* database = nullptr;
    assert(sqlite3_open16(databasePath.c_str(), &database) == SQLITE_OK);
    assert(Scalar(database, "PRAGMA user_version;") == 4);
    const auto createSql = ScalarText(
        database,
        "SELECT sql FROM sqlite_master WHERE name='file_content_fts';");
    assert(createSql.find("contentless_delete=1") != std::string::npos);
    assert(Scalar(database,
                  "SELECT count(*) FROM file_content_fts WHERE "
                  "file_content_fts MATCH 'alpha';") == 1);
    assert(Scalar(database, "SELECT content IS NULL FROM file_content_fts LIMIT 1;") ==
           1);
    sqlite3_close(database);

    assert(storage.Open(databasePath));
    first.contentText = L"sharedterm beta replacement";
    first.contentBytes = static_cast<long long>(first.contentText.size());
    assert(storage.UpdateFileIndex({first, second}));
    storage.Close();

    assert(sqlite3_open16(databasePath.c_str(), &database) == SQLITE_OK);
    assert(Scalar(database,
                  "SELECT count(*) FROM file_content_fts WHERE "
                  "file_content_fts MATCH 'alpha';") == 0);
    assert(Scalar(database,
                  "SELECT count(*) FROM file_content_fts WHERE "
                  "file_content_fts MATCH 'beta';") == 1);
    sqlite3_close(database);
  }

  {
    std::mutex mutex;
    std::condition_variable ready;
    bool received = false;
    feathercast::app::ResultsCollection results;
    feathercast::files::FileSearchService service(
        databasePath,
        [&](feathercast::app::ResultsCollection value) {
          {
            std::lock_guard lock(mutex);
            results = std::move(value);
            received = true;
          }
          ready.notify_one();
        });
    service.Start();
    service.UpdateFiles({App(metadataMatch, 20), App(contentOnly, 10)});
    assert(service.Query({7, L"sharedterm", 20, true}));
    {
      std::unique_lock lock(mutex);
      assert(ready.wait_for(lock, std::chrono::seconds(3),
                            [&] { return received; }));
    }
    service.Stop();
    assert(results.generation == 7);
    assert(results.sections.size() == 2);
    assert(results.sections[0].title == L"Names & paths");
    assert(results.sections[1].title == L"Content matches");
    assert(results.flatItems.size() == 2);
    assert(!results.flatItems[0].App().fileContentMatch);
    assert(results.flatItems[1].App().fileContentMatch);
    assert(results.flatItems[0].App().path != results.flatItems[1].App().path);
  }

  {
    std::mutex mutex;
    std::condition_variable ready;
    std::shared_ptr<const std::vector<feathercast::app::AppEntry>> projected;
    std::uint64_t projectedGeneration = 0;
    feathercast::files::FileSearchService service(
        databasePath, {}, {},
        [&](feathercast::files::PreparedFileIndex value) {
          {
            std::lock_guard lock(mutex);
            projectedGeneration = value.generation;
            projected = std::move(value.files);
          }
          ready.notify_one();
        });
    service.Start();
    assert(service.UpdateStorageFilesAsync(
        {Entry(root / L"projected.txt", L"immutable", 50, 50)}, 44));
    {
      std::unique_lock lock(mutex);
      assert(ready.wait_for(lock, std::chrono::seconds(3), [&] {
        return projectedGeneration == 44 && projected != nullptr;
      }));
    }
    assert(projected->size() == 1);
    assert((*projected)[0].name == L"projected.txt");
    service.Stop();
  }

  {
    std::mutex mutex;
    std::condition_variable ready;
    feathercast::app::ResultsCollection received;
    feathercast::files::FileSearchService service(databasePath,
        [&](feathercast::app::ResultsCollection result) {
          {
            std::lock_guard lock(mutex);
            received = std::move(result);
          }
          ready.notify_one();
        });
    service.Start();
    service.UpdateFiles({App(metadataMatch, 20), App(contentOnly, 10)});
    const auto query = [&](unsigned long long generation,
                            std::wstring terms, int limit) {
      assert(service.Query({generation, std::move(terms), limit, true}));
      std::unique_lock lock(mutex);
      assert(ready.wait_for(lock, std::chrono::seconds(3), [&] {
        return received.generation == generation;
      }));
      return received;
    };
    assert(query(50, L"sharedterm", 0).flatItems.empty());
    assert(query(51, L"sharedterm", -10).flatItems.empty());
    const auto capped = query(52, L"sharedterm", 1);
    assert(capped.sections.size() == 1 && capped.flatItems.size() == 1);
    assert(!capped.flatItems.front().App().fileContentMatch);
    assert(query(53, L"sharedterm", 20).flatItems.size() == 2);
    // Rebinding a cached statement must not reuse a previous term, and an
    // empty query must keep the newest-first metadata view without FTS.
    const auto orphan = query(54, L"orphan", 20);
    assert(orphan.sections.size() == 1 && orphan.flatItems.size() == 1);
    assert(orphan.flatItems.front().App().fileContentMatch);
    assert(orphan.flatItems.front().App().path == contentOnly.wstring());
    const auto empty = query(55, L"  ", 1);
    assert(empty.sections.front().title == L"Recently modified");
    assert(empty.flatItems.front().App().path == metadataMatch.wstring());
    service.Invalidate(56);
    assert(query(57, L"sharedterm", 20).flatItems.size() == 2);
    service.Stop();
    service.Start();
    assert(query(58, L"orphan", 20).flatItems.size() == 1);
    service.Stop();
  }

  {
    feathercast::storage::Storage storage;
    assert(storage.Open(databasePath));
    assert(storage.ClearFileIndex());
    storage.Close();
    sqlite3* database = nullptr;
    assert(sqlite3_open16(databasePath.c_str(), &database) == SQLITE_OK);
    assert(Scalar(database, "SELECT count(*) FROM file_index;") == 0);
    assert(Scalar(database, "SELECT count(*) FROM file_content_fts;") == 0);
    sqlite3_close(database);
  }

  {
    // FileSearchService::Invalidate must not drop pending storage projections,
    // and UpdateFilesAsync({}) clears synchronously without blocking/spawning.
    std::mutex mutex;
    std::condition_variable ready;
    std::uint64_t projectedGeneration = 0;
    std::size_t projectedCount = 0;
    feathercast::app::ResultsCollection queryResult;
    feathercast::files::FileSearchService service(
        databasePath,
        [&](feathercast::app::ResultsCollection value) {
          {
            std::lock_guard lock(mutex);
            queryResult = std::move(value);
          }
          ready.notify_all();
        },
        {},
        [&](feathercast::files::PreparedFileIndex value) {
          {
            std::lock_guard lock(mutex);
            projectedGeneration = value.generation;
            projectedCount = value.files ? value.files->size() : 0;
          }
          ready.notify_all();
        });
    service.Start(std::chrono::milliseconds(50));
    assert(service.UpdateStorageFilesAsync(
        {Entry(root / L"survives-invalidate.txt", L"body", 50, 50)}, 70));
    service.Invalidate(999);
    {
      std::unique_lock lock(mutex);
      assert(ready.wait_for(lock, std::chrono::seconds(3), [&] {
        return projectedGeneration == 70 && projectedCount == 1;
      }));
    }
    // Wait for short idle exit so worker self-detaches, then clear
    // synchronously with UpdateFilesAsync({}).
    std::this_thread::sleep_for(std::chrono::milliseconds(120));
    assert(service.UpdateFilesAsync({}, 71));
    assert(service.Query({1000, L"", 20, false}));
    {
      std::unique_lock lock(mutex);
      assert(ready.wait_for(lock, std::chrono::seconds(3), [&] {
        return queryResult.generation == 1000;
      }));
      assert(queryResult.flatItems.empty());
    }
    service.Stop();
  }

  {
    // FileIndexService caps newly decoded contentText per batch and finishes
    // remaining files across continuation batches, and reloads dropped
    // content records from SQLite after idle timeout.
    const auto batchRoot = root / L"batch-root";
    std::filesystem::create_directories(batchRoot, error);
    assert(!error);
    const std::string payload(40, 'z');
    const auto fileA = batchRoot / L"a.txt";
    const auto fileB = batchRoot / L"b.txt";
    const auto fileC = batchRoot / L"c.txt";
    WriteBytes(fileA, {payload.begin(), payload.end()});
    WriteBytes(fileB, {payload.begin(), payload.end()});
    WriteBytes(fileC, {payload.begin(), payload.end()});

    const auto batchDb = root / L"batch-reload.db";
    std::mutex mutex;
    std::condition_variable ready;
    std::size_t batches = 0;
    std::size_t maxBatchContentChars = 0;
    feathercast::files::IndexStatus latest;
    feathercast::files::FileIndexService index(
        [&](feathercast::files::IndexStatus status) {
          std::size_t chars = 0;
          for (const auto& entry : status.entries) {
            chars += entry.contentText.size();
          }
          {
            std::lock_guard lock(mutex);
            ++batches;
            maxBatchContentChars = std::max(maxBatchContentChars, chars);
            latest = std::move(status);
          }
          ready.notify_all();
        },
        {}, batchDb);
    index.Start(std::chrono::milliseconds(80));
    // Cap each scan pass to 50 chars so the three 40-byte files span multiple
    // batches rather than holding all content in RAM at once.
    assert(index.Reconfigure({80, {batchRoot.wstring()}, 100, true, {}, 50}));
    std::vector<feathercast::storage::FileIndexEntry> persisted;
    {
      std::unique_lock lock(mutex);
      assert(ready.wait_for(lock, std::chrono::seconds(5), [&] {
        return latest.generation == 80 && latest.indexedContentFiles == 3;
      }));
      assert(batches >= 2);
      assert(maxBatchContentChars <= 50);
      persisted = latest.entries;
    }

    // Persist the indexed files to SQLite, let the worker idle out (dropping
    // in-memory contentRecords_), then add a file and confirm untouched files
    // reload from SQLite as contentUnchanged.
    {
      feathercast::storage::Storage db;
      assert(db.Open(batchDb));
      for (auto& entry : persisted) {
        entry.contentUnchanged = false;
        entry.contentText = L"persisted";
      }
      assert(db.UpdateFileIndex(persisted));
      db.Close();
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    const auto fileD = batchRoot / L"d.txt";
    WriteBytes(fileD, {'n', 'e', 'w'});
    {
      std::unique_lock lock(mutex);
      assert(ready.wait_for(lock, std::chrono::seconds(5), [&] {
        return std::any_of(
            latest.entries.begin(), latest.entries.end(),
            [&](const auto& entry) {
              return std::filesystem::path(entry.path) == fileD;
            });
      }));
      const auto itA = std::find_if(
          latest.entries.begin(), latest.entries.end(),
          [&](const auto& entry) {
            return std::filesystem::path(entry.path) == fileA;
          });
      assert(itA != latest.entries.end());
      assert(itA->contentUnchanged && itA->contentText.empty());
    }
    index.Stop();
  }

  {
    // PreviewService::Excerpt does case-insensitive matching without splitting
    // UTF-16 surrogate pairs, and idles/restarts cleanly without MTA COM init.
    const auto surrogatePath = root / L"surrogate-preview.txt";
    std::vector<unsigned char> bytes;
    bytes.reserve(20000);
    // Place a 4-byte UTF-8 emoji (2 UTF-16 code units: D83D DE00) so it
    // straddles the 8192-wchar excerpt boundary (at wchar index 8191..8192).
    bytes.insert(bytes.end(), 8191, 'a');
    bytes.insert(bytes.end(), {0xF0, 0x9F, 0x98, 0x80});
    const std::string tail = "NEEDLE";
    bytes.insert(bytes.end(), 4000, 'b');
    bytes.insert(bytes.end(), tail.begin(), tail.end());
    bytes.insert(bytes.end(), 4000, 'c');
    WriteBytes(surrogatePath, bytes);

    std::mutex mutex;
    std::condition_variable ready;
    feathercast::preview::Result received;
    feathercast::preview::PreviewService preview(
        [&](feathercast::preview::Result value) {
          {
            std::lock_guard lock(mutex);
            received = std::move(value);
          }
          ready.notify_all();
        });
    preview.Start(std::chrono::milliseconds(50));
    assert(preview.Load({90, surrogatePath, L""}));
    {
      std::unique_lock lock(mutex);
      assert(ready.wait_for(lock, std::chrono::seconds(3),
                            [&] { return received.generation == 90; }));
      assert(received.kind == feathercast::preview::Kind::Text);
      assert(received.text.size() <= 16 * 1024 / sizeof(wchar_t));
      assert(!received.text.empty());
      assert(!IS_HIGH_SURROGATE(received.text.back()));
      assert(!IS_LOW_SURROGATE(received.text.front()));
    }
    // Wait for worker idle self-detach, then issue a case-insensitive query.
    std::this_thread::sleep_for(std::chrono::milliseconds(120));
    assert(preview.Load({91, surrogatePath, L"needle"}));
    {
      std::unique_lock lock(mutex);
      assert(ready.wait_for(lock, std::chrono::seconds(3),
                            [&] { return received.generation == 91; }));
      assert(received.kind == feathercast::preview::Kind::Text);
      assert(received.text.find(L"NEEDLE") != std::wstring::npos);
      assert(!IS_HIGH_SURROGATE(received.text.back()));
      assert(!IS_LOW_SURROGATE(received.text.front()));
    }
    preview.Stop();
  }

  std::filesystem::remove_all(root, error);
  assert(!error);
  return 0;
}
