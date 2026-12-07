#pragma once

#include "dpapi_scope.hpp"
#include "filesystem_semantics.hpp"
#include "sqlite3.h"
#include "timers.hpp"

#include <windows.h>
#include <bcrypt.h>
#include <wincrypt.h>

#include <algorithm>
#include <chrono>
#include <climits>
#include <cwctype>
#include <filesystem>
#include <limits>
#include <optional>
#include <stop_token>
#include <string_view>
#include <string>
#include <tuple>
#include <type_traits>
#include <unordered_set>
#include <vector>

namespace feathercast::storage {

struct FileIndexEntry {
  std::wstring path;
  std::wstring name;
  bool isDirectory = false;
  std::wstring iconKey;
  long long lastWriteTime = 0;
  long long size = 0;
  long long indexedAt = 0;
  long long id = 0;
  std::wstring root;
  int contentState = 0;
  long long contentBytes = 0;
  long long scanGeneration = 0;
  std::wstring contentText;
  // Set by the file index scanner when the file kept its size and write time
  // since the previous scan, so it reused contentState/contentBytes instead of
  // reading the file again and left contentText empty. UpdateFileIndex then
  // keeps the stored full-text row rather than rewriting it.
  bool contentUnchanged = false;
};

struct ClipboardEntry {
  long long id = 0;
  std::wstring text;
  std::wstring preview;
  long long capturedAt = 0;
  bool pinned = false;
};

struct StorageError {
  int code = SQLITE_OK;
  std::string message;
};

class Statement {
 public:
  Statement() = default;
  ~Statement() { if (stmt_) sqlite3_finalize(stmt_); }
  Statement(const Statement&) = delete;
  Statement& operator=(const Statement&) = delete;

  bool Prepare(sqlite3* db, const char* sql) {
    if (stmt_) {
      sqlite3_finalize(stmt_);
      stmt_ = nullptr;
    }
    return sqlite3_prepare_v2(db, sql, -1, &stmt_, nullptr) == SQLITE_OK;
  }

  sqlite3_stmt* get() const { return stmt_; }

 private:
  sqlite3_stmt* stmt_ = nullptr;
};

class Storage {
 public:
  Storage() = default;
  ~Storage() { Close(); }
  Storage(const Storage&) = delete;
  Storage& operator=(const Storage&) = delete;

  bool Open(const std::filesystem::path& path,
            bool skipIntegrityCheck = false) {
    Close();
    recoveredFromCorruption_ = false;
    quarantinedPath_.clear();
    lastError_ = {};
    std::error_code ec;
    std::filesystem::create_directories(path.parent_path(), ec);

    if (OpenOnce(path, skipIntegrityCheck)) return true;
    const int failureCode = lastError_.code;
    Close();
    if (failureCode != SQLITE_CORRUPT && failureCode != SQLITE_NOTADB) return false;

    const auto timestamp = std::chrono::duration_cast<std::chrono::seconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
    quarantinedPath_ = path;
    quarantinedPath_ += L".corrupt-" + std::to_wstring(timestamp);
    std::filesystem::rename(path, quarantinedPath_, ec);
    if (ec) {
      SetError(failureCode, "database integrity check failed and the file could not be quarantined");
      quarantinedPath_.clear();
      return false;
    }
    for (const wchar_t* suffix : {L"-wal", L"-shm"}) {
      std::filesystem::path sidecar = path;
      sidecar += suffix;
      std::filesystem::path quarantinedSidecar = quarantinedPath_;
      quarantinedSidecar += suffix;
      ec.clear();
      if (std::filesystem::exists(sidecar, ec)) {
        ec.clear();
        std::filesystem::rename(sidecar, quarantinedSidecar, ec);
      }
    }

    lastError_ = {};
    if (!OpenOnce(path, false)) return false;
    recoveredFromCorruption_ = true;
    return true;
  }

  bool RecoveredFromCorruption() const { return recoveredFromCorruption_; }
  const std::filesystem::path& QuarantinedPath() const { return quarantinedPath_; }
  const StorageError& LastError() const { return lastError_; }

 private:
  bool OpenOnce(const std::filesystem::path& path, bool skipIntegrityCheck) {
    if (sqlite3_open16(path.c_str(), &db_) != SQLITE_OK) {
      CaptureError();
      Close();
      return false;
    }

    sqlite3_db_config(db_, SQLITE_DBCONFIG_LOOKASIDE, nullptr, 512, 64);
    sqlite3_busy_timeout(db_, 3000);
    // Bound SQLite's per-connection page cache and WAL file retention so idle
    // memory stays compact while active queries remain fast.
    Exec("PRAGMA cache_size=-512;");
    Exec("PRAGMA journal_size_limit=2097152;");
    Exec("PRAGMA temp_store=MEMORY;");
    Exec("PRAGMA mmap_size=0;");
    if (!skipIntegrityCheck && !IntegrityCheck()) {
      Close();
      return false;
    }
    if (!IsWalJournalMode() && !Exec("PRAGMA journal_mode=WAL;")) {
      Close();
      return false;
    }
    if (!Exec("PRAGMA synchronous=NORMAL;")) {
      Close();
      return false;
    }
    const int schemaVersion = ReadSchemaVersion();
    if (schemaVersion < 0 || schemaVersion > 4) {
      if (schemaVersion > 4) {
        SetError(SQLITE_ERROR, "database schema is newer than this FeatherCast build");
      }
      Close();
      return false;
    }
    // Fast read-only startup path: skip BEGIN IMMEDIATE + DDL write transaction
    // when the v4 schema and performance indexes are already present.
    if (schemaVersion == 4 &&
        HasTable("file_index") &&
        HasTable("clipboard_history") &&
        HasTable("file_content_fts") &&
        HasTable("timers") &&
        HasTable("stopwatch")) {
      const bool hasPerfIndexes =
          HasIndex("idx_clipboard_history_hash") &&
          HasIndex("idx_file_index_name");
      if (!hasPerfIndexes) {
        if (!Exec("BEGIN IMMEDIATE;") ||
            !EnsurePerformanceIndexes() ||
            !Exec("COMMIT;")) {
          Exec("ROLLBACK;");
          Close();
          return false;
        }
      }
      ReleaseMemory();
      return true;
    }
    if (schemaVersion < 4 &&
        (HasTable("clipboard_history") || HasTable("file_index")) &&
        !BackupBeforeMigration(path, schemaVersion < 2 ? 2 : schemaVersion < 3 ? 3 : 4)) {
      Close();
      return false;
    }
    if (!Exec("BEGIN IMMEDIATE;")) {
      Close();
      return false;
    }
    if (!Exec("CREATE TABLE IF NOT EXISTS file_index ("
              "path TEXT PRIMARY KEY,"
              "name TEXT NOT NULL,"
              "is_directory INTEGER NOT NULL,"
              "icon_key TEXT NOT NULL,"
              "last_write_time INTEGER NOT NULL,"
              "size INTEGER NOT NULL,"
              "indexed_at INTEGER NOT NULL"
              ");") ||
        !Exec("CREATE TABLE IF NOT EXISTS clipboard_history ("
              "id INTEGER PRIMARY KEY AUTOINCREMENT,"
              "text TEXT NOT NULL,"
              "preview TEXT NOT NULL,"
              "captured_at INTEGER NOT NULL"
              ");") ||
        !Exec("CREATE INDEX IF NOT EXISTS idx_clipboard_history_recent "
              "ON clipboard_history(captured_at DESC, id DESC);") ||
        !MigrateSchema(schemaVersion) ||
        !Exec("CREATE VIRTUAL TABLE IF NOT EXISTS file_content_fts USING fts5("
              "content, content='', contentless_delete=1, "
              "tokenize='unicode61 remove_diacritics 2');") ||
        !EnsurePerformanceIndexes() ||
        !Exec("PRAGMA user_version=4;") ||
        !Exec("COMMIT;")) {
      Exec("ROLLBACK;");
      Close();
      return false;
    }
    ReleaseMemory();
    return true;
  }

 public:
  void Close() {
    FinalizeCachedStatements();
    if (db_) {
      sqlite3_close(db_);
      db_ = nullptr;
    }
  }

  // Release cached SQLite page buffers and passively checkpoint WAL so hidden
  // idle sessions keep minimal heap memory.
  void ReleaseMemory() const {
    if (!db_) return;
    sqlite3_wal_checkpoint_v2(db_, nullptr, SQLITE_CHECKPOINT_PASSIVE, nullptr,
                              nullptr);
    sqlite3_db_release_memory(db_);
    sqlite3_release_memory(INT_MAX);
  }

  bool IsOpen() const { return db_ != nullptr; }

  std::vector<FileIndexEntry> LoadFileIndex(size_t limit = 20000) const {
    std::vector<FileIndexEntry> out;
    if (!db_) return out;

    Statement stmt;
    if (!stmt.Prepare(db_,
                      "SELECT id, path, name, is_directory, icon_key, last_write_time, size, "
                      "indexed_at, root, content_state, content_bytes, scan_generation "
                      "FROM file_index ORDER BY name COLLATE NOCASE LIMIT ?;")) {
      return out;
    }
    sqlite3_bind_int64(stmt.get(), 1, static_cast<sqlite3_int64>(limit));
    out.reserve(std::min<size_t>(limit, 1024));

    while (sqlite3_step(stmt.get()) == SQLITE_ROW) {
      FileIndexEntry entry;
      entry.id = sqlite3_column_int64(stmt.get(), 0);
      entry.path = ColumnText(stmt.get(), 1);
      entry.name = ColumnText(stmt.get(), 2);
      entry.isDirectory = sqlite3_column_int(stmt.get(), 3) != 0;
      entry.iconKey = ColumnText(stmt.get(), 4);
      entry.lastWriteTime = sqlite3_column_int64(stmt.get(), 5);
      entry.size = sqlite3_column_int64(stmt.get(), 6);
      entry.indexedAt = sqlite3_column_int64(stmt.get(), 7);
      entry.root = ColumnText(stmt.get(), 8);
      entry.contentState = sqlite3_column_int(stmt.get(), 9);
      entry.contentBytes = sqlite3_column_int64(stmt.get(), 10);
      entry.scanGeneration = sqlite3_column_int64(stmt.get(), 11);
      out.push_back(std::move(entry));
    }
    return out;
  }

  // Positions of entries marked contentUnchanged whose stored row no longer
  // holds the same file version and content state, for example after a failed
  // write or when the row fell out of the index limit. UpdateFileIndex stores
  // such entries without text, so callers read those files again first.
  std::vector<std::size_t> EntriesWithoutStoredContent(
      const std::vector<FileIndexEntry>& entries) {
    std::vector<std::size_t> missing;
    Statement stored;
    const bool prepared =
        db_ && stored.Prepare(db_,
                              "SELECT last_write_time, size, content_state "
                              "FROM file_index WHERE path=?;");
    for (std::size_t index = 0; index < entries.size(); ++index) {
      if (!entries[index].contentUnchanged) continue;
      if (!prepared || !StoredContentMatches(stored.get(), entries[index])) {
        missing.push_back(index);
      }
    }
    return missing;
  }

  static std::wstring DeriveClipboardPreview(std::wstring_view value,
                                             std::size_t maxChars = 96) {
    std::wstring text(value);
    for (auto& ch : text) {
      if (ch == L'\r' || ch == L'\n' || ch == L'\t') ch = L' ';
    }
    auto first = std::find_if_not(text.begin(), text.end(), [](wchar_t ch) {
      return std::iswspace(ch) != 0;
    });
    auto last = std::find_if_not(text.rbegin(), text.rend(), [](wchar_t ch) {
      return std::iswspace(ch) != 0;
    }).base();
    if (first >= last) return L"";
    text.assign(first, last);
    if (text.size() <= maxChars) return text;
    std::size_t cut = maxChars > 3 ? maxChars - 3 : 0;
    if (cut > 0 && IS_HIGH_SURROGATE(text[cut - 1])) --cut;
    return text.substr(0, cut) + L"...";
  }

  bool UpdateFileIndex(
      const std::vector<FileIndexEntry>& entries,
      const std::vector<std::wstring>& preserveContentRoots = {},
      std::stop_token cancelToken = {}) {
    return UpdateFileIndexImpl(entries, preserveContentRoots,
                               std::move(cancelToken), false);
  }

  // Same as UpdateFileIndex, additionally freeing each entry's decoded
  // contentText immediately after it is written to SQLite so callers never
  // retain up to hundreds of megabytes of raw text after persistence.
  bool UpdateFileIndexAndReleaseContent(
      std::vector<FileIndexEntry>& entries,
      const std::vector<std::wstring>& preserveContentRoots = {},
      std::stop_token cancelToken = {}) {
    return UpdateFileIndexImpl(entries, preserveContentRoots,
                               std::move(cancelToken), true);
  }

  bool ReplaceFileIndex(const std::vector<FileIndexEntry>& entries) {
    return UpdateFileIndex(entries);
  }

  bool ClearFileIndex() {
    if (!Exec("BEGIN IMMEDIATE;")) return false;
    if (!Exec("DELETE FROM file_content_fts;") ||
        !Exec("DELETE FROM file_index;") || !Exec("COMMIT;")) {
      Exec("ROLLBACK;");
      return false;
    }
    ReleaseMemory();
    return true;
  }

  std::vector<ClipboardEntry> LoadClipboardHistory(size_t limit = 50) const {
    std::vector<ClipboardEntry> out;
    if (!db_) return out;

    Statement stmt;
    if (!stmt.Prepare(db_,
                      "SELECT id, text, preview, captured_at, encrypted, pinned FROM clipboard_history "
                      "WHERE pinned=1 OR id IN (SELECT id FROM clipboard_history WHERE pinned=0 "
                      "ORDER BY captured_at DESC, id DESC LIMIT ?) "
                      "ORDER BY pinned DESC, captured_at DESC, id DESC;")) {
      return out;
    }
    sqlite3_bind_int64(stmt.get(), 1, static_cast<sqlite3_int64>(limit));

    while (sqlite3_step(stmt.get()) == SQLITE_ROW) {
      ClipboardEntry entry;
      entry.id = sqlite3_column_int64(stmt.get(), 0);
      const std::wstring storedText = ColumnText(stmt.get(), 1);
      const std::wstring storedPreview = ColumnText(stmt.get(), 2);
      const bool encrypted = sqlite3_column_int(stmt.get(), 4) != 0;
      if (encrypted) {
        const auto text = UnprotectText(storedText);
        if (!text) continue;
        entry.text = *text;
        if (storedPreview.empty()) {
          entry.preview = DeriveClipboardPreview(entry.text);
        } else {
          const auto preview = UnprotectText(storedPreview);
          if (!preview) continue;
          entry.preview = *preview;
        }
      } else {
        entry.text = storedText;
        entry.preview =
            storedPreview.empty() ? DeriveClipboardPreview(entry.text)
                                  : storedPreview;
      }
      entry.capturedAt = sqlite3_column_int64(stmt.get(), 3);
      entry.pinned = sqlite3_column_int(stmt.get(), 5) != 0;
      out.push_back(std::move(entry));
    }
    return out;
  }

  std::optional<ClipboardEntry> AddClipboardEntry(const std::wstring& text,
                                                  const std::wstring& preview,
                                                  long long capturedAt,
                                                  size_t limit = 50,
                                                  size_t retentionDays = 0) {
    if (!db_ || text.empty()) return std::nullopt;
    const std::wstring derivedPreview = DeriveClipboardPreview(text);
    const std::wstring effectivePreview =
        preview.empty() ? derivedPreview : preview;
    const bool storeSeparatePreview =
        !preview.empty() && preview != derivedPreview;
    const auto protectedText = ProtectText(text);
    std::optional<std::wstring> protectedPreview;
    if (storeSeparatePreview) {
      protectedPreview = ProtectText(preview);
    } else {
      protectedPreview = std::wstring{};
    }
    const auto contentHash = ContentHash(text);
    if (!protectedText || !protectedPreview || !contentHash) {
      SetError(SQLITE_ERROR, "failed to protect clipboard data");
      return std::nullopt;
    }
    if (!Exec("BEGIN IMMEDIATE;")) return std::nullopt;

    long long id = 0;
    bool pinned = false;
    {
      sqlite3_stmt* read = EnsurePersistentStmt(
          stmtClipFindHash_,
          "SELECT id,pinned FROM clipboard_history WHERE content_hash=? LIMIT 1;");
      if (!read) {
        CaptureError();
        Exec("ROLLBACK;");
        return std::nullopt;
      }
      sqlite3_reset(read);
      BindTextStatic(read, 1, *contentHash);
      const int result = sqlite3_step(read);
      if (result == SQLITE_ROW) {
        id = sqlite3_column_int64(read, 0);
        pinned = sqlite3_column_int(read, 1) != 0;
      } else if (result != SQLITE_DONE) {
        sqlite3_reset(read);
        sqlite3_clear_bindings(read);
        CaptureError();
        Exec("ROLLBACK;");
        return std::nullopt;
      }
      sqlite3_reset(read);
      sqlite3_clear_bindings(read);
    }

    {
      sqlite3_stmt* insert = EnsurePersistentStmt(
          stmtClipUpsert_,
          "INSERT INTO clipboard_history "
          "(text, preview, captured_at, content_hash, encrypted, id, pinned) "
          "VALUES (?, ?, ?, ?, 1, ?, ?) ON CONFLICT(id) DO UPDATE SET "
          "text=excluded.text,preview=excluded.preview,captured_at=excluded.captured_at;");
      if (!insert) {
        CaptureError();
        Exec("ROLLBACK;");
        return std::nullopt;
      }
      sqlite3_reset(insert);
      BindTextStatic(insert, 1, *protectedText);
      BindTextStatic(insert, 2, *protectedPreview);
      sqlite3_bind_int64(insert, 3, capturedAt);
      BindTextStatic(insert, 4, *contentHash);
      if (id) sqlite3_bind_int64(insert, 5, id);
      else sqlite3_bind_null(insert, 5);
      sqlite3_bind_int(insert, 6, pinned ? 1 : 0);
      if (sqlite3_step(insert) != SQLITE_DONE) {
        sqlite3_reset(insert);
        sqlite3_clear_bindings(insert);
        CaptureError();
        Exec("ROLLBACK;");
        return std::nullopt;
      }
      sqlite3_reset(insert);
      sqlite3_clear_bindings(insert);
    }

    if (!id) id = sqlite3_last_insert_rowid(db_);

    if (!PruneClipboardHistory(limit, retentionDays)) {
      Exec("ROLLBACK;");
      return std::nullopt;
    }

    if (!Exec("COMMIT;")) {
      Exec("ROLLBACK;");
      return std::nullopt;
    }

    return ClipboardEntry{id, text, effectivePreview, capturedAt, pinned};
  }

  bool PinClipboard(long long id, bool pinned, std::size_t limit,
                    std::size_t retentionDays = 0) {
    if (!db_ || !Exec("BEGIN IMMEDIATE;")) return false;
    Statement update;
    if (!update.Prepare(db_, "UPDATE clipboard_history SET pinned=? WHERE id=? AND "
        "(?=0 OR pinned=1 OR (SELECT COUNT(*) FROM clipboard_history WHERE pinned=1)<100);")) {
      CaptureError(); Exec("ROLLBACK;"); return false;
    }
    sqlite3_bind_int(update.get(), 1, pinned ? 1 : 0);
    sqlite3_bind_int64(update.get(), 2, id);
    sqlite3_bind_int(update.get(), 3, pinned ? 1 : 0);
    if (sqlite3_step(update.get()) != SQLITE_DONE) {
      CaptureError(); Exec("ROLLBACK;"); return false;
    }
    if (sqlite3_changes(db_) == 0) {
      SetError(SQLITE_CONSTRAINT, "The entry is unavailable or the limit of 100 favorites has been reached.");
      Exec("ROLLBACK;"); return false;
    }
    if (!PruneClipboardHistory(limit, retentionDays) || !Exec("COMMIT;")) { Exec("ROLLBACK;"); return false; }
    return true;
  }

  // Removes one clipboard history entry. Deleting an id that is already gone
  // succeeds, so a repeated delete is harmless.
  bool DeleteClipboardEntry(long long id) {
    if (!db_) return false;
    Statement remove;
    if (!remove.Prepare(db_, "DELETE FROM clipboard_history WHERE id=?;")) { CaptureError(); return false; }
    sqlite3_bind_int64(remove.get(), 1, id);
    if (sqlite3_step(remove.get()) != SQLITE_DONE) { CaptureError(); return false; }
    lastError_ = {};
    return true;
  }

  timers::State LoadTimers() {
    timers::State state;
    if (!db_) return state;
    Statement read;
    if (!read.Prepare(db_, "SELECT id,name,duration,deadline,remaining,phase FROM timers ORDER BY id;")) { CaptureError(); return state; }
    int result;
    while ((result = sqlite3_step(read.get())) == SQLITE_ROW) {
      timers::Timer timer;
      timer.id = sqlite3_column_int64(read.get(), 0);
      timer.name = ColumnText(read.get(), 1);
      timer.duration = sqlite3_column_int64(read.get(), 2);
      timer.deadline = sqlite3_column_int64(read.get(), 3);
      timer.remaining = sqlite3_column_int64(read.get(), 4);
      const int phase = sqlite3_column_int(read.get(), 5);
      if (timer.id <= 0 || timer.duration <= 0 || timer.remaining < 0 ||
          timer.remaining > timer.duration || phase < 0 || phase > 2 ||
          timer.deadline < 0 || timer.deadline > 900000000000000LL ||
          timer.duration > 900000000000000LL) {
        SetError(SQLITE_ERROR, "Invalid saved timer state."); return {};
      }
      timer.phase = static_cast<timers::Phase>(phase);
      state.timers.push_back(std::move(timer));
    }
    if (result != SQLITE_DONE) { CaptureError(); return {}; }
    Statement watch;
    if (!watch.Prepare(db_, "SELECT elapsed FROM stopwatch WHERE id=1;")) { CaptureError(); return {}; }
    result = sqlite3_step(watch.get());
    if (result == SQLITE_ROW) state.stopwatch.elapsed = std::max(0LL, sqlite3_column_int64(watch.get(), 0));
    else if (result != SQLITE_DONE) { CaptureError(); return {}; }
    lastError_ = {};
    return state;
  }

  bool SaveTimers(const timers::State& state) {
    if (!db_ || !Exec("BEGIN IMMEDIATE;")) return false;
    if (!Exec("DELETE FROM timers;")) { Exec("ROLLBACK;"); return false; }
    Statement insert;
    if (!insert.Prepare(db_, "INSERT INTO timers VALUES (?,?,?,?,?,?);")) { CaptureError(); Exec("ROLLBACK;"); return false; }
    for (const auto& timer : state.timers) {
      sqlite3_reset(insert.get());
      sqlite3_bind_int64(insert.get(), 1, timer.id);
      BindText(insert.get(), 2, timer.name);
      sqlite3_bind_int64(insert.get(), 3, timer.duration);
      sqlite3_bind_int64(insert.get(), 4, timer.deadline);
      sqlite3_bind_int64(insert.get(), 5, timer.remaining);
      sqlite3_bind_int(insert.get(), 6, static_cast<int>(timer.phase));
      if (sqlite3_step(insert.get()) != SQLITE_DONE) { CaptureError(); Exec("ROLLBACK;"); return false; }
    }
    Statement watch;
    if (!watch.Prepare(db_, "INSERT INTO stopwatch VALUES (1,?) ON CONFLICT(id) DO UPDATE SET elapsed=excluded.elapsed;")) { CaptureError(); Exec("ROLLBACK;"); return false; }
    sqlite3_bind_int64(watch.get(), 1, state.stopwatch.elapsed);
    if (sqlite3_step(watch.get()) != SQLITE_DONE) { CaptureError(); Exec("ROLLBACK;"); return false; }
    if (!Exec("COMMIT;")) { Exec("ROLLBACK;"); return false; }
    return true;
  }

  bool ClearClipboardHistory() {
    const bool ok = Exec("DELETE FROM clipboard_history;");
    if (ok) ReleaseMemory();
    return ok;
  }

  bool PruneClipboardHistory(size_t limit, size_t retentionDays = 0) {
    if (!db_) return false;
    constexpr unsigned long long kSecondsPerDay = 24ULL * 60ULL * 60ULL;
    const auto now = static_cast<long long>(
        std::chrono::system_clock::to_time_t(std::chrono::system_clock::now()));
    const auto maximumDays = static_cast<unsigned long long>(
        std::numeric_limits<long long>::max()) / kSecondsPerDay;
    const auto boundedDays = std::min(
        static_cast<unsigned long long>(retentionDays), maximumDays);
    const auto retentionSeconds = static_cast<long long>(
        boundedDays * kSecondsPerDay);
    const long long cutoff = retentionSeconds > now ? 0 : now - retentionSeconds;

    sqlite3_stmt* prune = EnsurePersistentStmt(
        stmtClipPrune_,
        "DELETE FROM clipboard_history WHERE pinned=0 AND ("
        "(?<>0 AND captured_at<?) OR id NOT IN ("
        "SELECT id FROM clipboard_history WHERE pinned=0 "
        "ORDER BY captured_at DESC, id DESC LIMIT ?"
        "));");
    if (!prune) {
      CaptureError();
      return false;
    }
    sqlite3_reset(prune);
    sqlite3_bind_int(prune, 1, retentionDays == 0 ? 0 : 1);
    sqlite3_bind_int64(prune, 2, cutoff);
    sqlite3_bind_int64(prune, 3, static_cast<sqlite3_int64>(limit));
    const int step = sqlite3_step(prune);
    sqlite3_reset(prune);
    sqlite3_clear_bindings(prune);
    if (step != SQLITE_DONE) {
      CaptureError();
      return false;
    }
    return true;
  }

 private:
  bool IntegrityCheck() {
    Statement stmt;
    if (!stmt.Prepare(db_, "PRAGMA quick_check(1);")) {
      CaptureError();
      return false;
    }
    if (sqlite3_step(stmt.get()) != SQLITE_ROW) {
      CaptureError();
      return false;
    }
    const auto* result =
        reinterpret_cast<const char*>(sqlite3_column_text(stmt.get(), 0));
    if (!result || std::string_view(result) != "ok") {
      SetError(SQLITE_CORRUPT, result ? result : "database integrity check failed");
      return false;
    }
    return true;
  }

  int ReadSchemaVersion() {
    Statement stmt;
    if (!stmt.Prepare(db_, "PRAGMA user_version;")) {
      CaptureError();
      return -1;
    }
    if (sqlite3_step(stmt.get()) != SQLITE_ROW) {
      CaptureError();
      return -1;
    }
    return sqlite3_column_int(stmt.get(), 0);
  }

  bool IsWalJournalMode() const {
    Statement stmt;
    if (!stmt.Prepare(db_, "PRAGMA journal_mode;")) return false;
    if (sqlite3_step(stmt.get()) != SQLITE_ROW) return false;
    const auto* mode =
        reinterpret_cast<const char*>(sqlite3_column_text(stmt.get(), 0));
    return mode && (std::string_view(mode) == "wal" || std::string_view(mode) == "WAL");
  }

  bool HasIndex(const char* name) {
    Statement stmt;
    if (!stmt.Prepare(
            db_,
            "SELECT 1 FROM sqlite_master WHERE type='index' AND name=? LIMIT 1;")) {
      CaptureError();
      return false;
    }
    sqlite3_bind_text(stmt.get(), 1, name, -1, SQLITE_STATIC);
    return sqlite3_step(stmt.get()) == SQLITE_ROW;
  }

  bool EnsurePerformanceIndexes() const {
    return Exec("CREATE INDEX IF NOT EXISTS idx_clipboard_history_hash "
                "ON clipboard_history(content_hash);") &&
           Exec("CREATE INDEX IF NOT EXISTS idx_file_index_name "
                "ON file_index(name COLLATE NOCASE);");
  }

  sqlite3_stmt* EnsurePersistentStmt(sqlite3_stmt*& slot, const char* sql) const {
    if (slot) return slot;
    if (!db_) return nullptr;
    if (sqlite3_prepare_v3(db_, sql, -1, SQLITE_PREPARE_PERSISTENT, &slot,
                           nullptr) != SQLITE_OK) {
      slot = nullptr;
      return nullptr;
    }
    return slot;
  }

  void FinalizeCachedStatements() {
    for (sqlite3_stmt** slot : {&stmtClipFindHash_, &stmtClipUpsert_, &stmtClipPrune_}) {
      if (*slot) {
        sqlite3_finalize(*slot);
        *slot = nullptr;
      }
    }
  }

  bool HasTable(const char* name) {
    Statement stmt;
    if (!stmt.Prepare(
            db_,
            "SELECT 1 FROM sqlite_master WHERE type='table' AND name=? LIMIT 1;")) {
      CaptureError();
      return false;
    }
    sqlite3_bind_text(stmt.get(), 1, name, -1, SQLITE_TRANSIENT);
    return sqlite3_step(stmt.get()) == SQLITE_ROW;
  }

  bool BackupBeforeMigration(const std::filesystem::path& path,
                             int targetVersion) {
    auto backupPath = path;
    backupPath += L".pre-v" + std::to_wstring(targetVersion) + L".bak";
    std::error_code ec;
    if (std::filesystem::exists(backupPath, ec)) return true;

    sqlite3* destination = nullptr;
    if (sqlite3_open16(backupPath.c_str(), &destination) != SQLITE_OK) {
      if (destination) sqlite3_close(destination);
      SetError(SQLITE_CANTOPEN, "could not create the pre-migration database backup");
      return false;
    }
    sqlite3_backup* backup =
        sqlite3_backup_init(destination, "main", db_, "main");
    if (!backup) {
      sqlite3_close(destination);
      SetError(SQLITE_ERROR, "could not initialize the pre-migration database backup");
      return false;
    }
    const int step = sqlite3_backup_step(backup, -1);
    const int finish = sqlite3_backup_finish(backup);
    const int destinationError = sqlite3_errcode(destination);
    sqlite3_close(destination);
    if ((step != SQLITE_DONE && step != SQLITE_OK) || finish != SQLITE_OK ||
        destinationError != SQLITE_OK) {
      std::filesystem::remove(backupPath, ec);
      SetError(SQLITE_ERROR, "could not complete the pre-migration database backup");
      return false;
    }
    return true;
  }

  bool MigrateSchema(int version) {
    if (version < 2) {
      if (!Exec("ALTER TABLE clipboard_history "
                "ADD COLUMN content_hash TEXT NOT NULL DEFAULT '';") ||
          !Exec("ALTER TABLE clipboard_history "
                "ADD COLUMN encrypted INTEGER NOT NULL DEFAULT 0;")) {
        return false;
      }

      std::vector<std::tuple<long long, std::wstring, std::wstring>> rows;
      Statement read;
      if (!read.Prepare(db_,
                        "SELECT id, text, preview FROM clipboard_history "
                        "WHERE encrypted=0;")) {
        CaptureError();
        return false;
      }
      int readStatus = SQLITE_ROW;
      while ((readStatus = sqlite3_step(read.get())) == SQLITE_ROW) {
        rows.emplace_back(sqlite3_column_int64(read.get(), 0),
                          ColumnText(read.get(), 1), ColumnText(read.get(), 2));
      }
      if (readStatus != SQLITE_DONE) {
        CaptureError();
        return false;
      }

      Statement update;
      if (!update.Prepare(
              db_,
              "UPDATE clipboard_history SET text=?, preview=?, content_hash=?, "
              "encrypted=1 WHERE id=?;")) {
        CaptureError();
        return false;
      }
      for (const auto& [id, text, preview] : rows) {
        const auto protectedText = ProtectText(text);
        const bool storeSeparatePreview =
            !preview.empty() && preview != DeriveClipboardPreview(text);
        const std::optional<std::wstring> protectedPreview =
            storeSeparatePreview ? ProtectText(preview)
                                 : std::optional<std::wstring>(std::wstring{});
        const auto contentHash = ContentHash(text);
        if (!protectedText || !protectedPreview || !contentHash) {
          SetError(SQLITE_ERROR, "failed to protect clipboard data during migration");
          return false;
        }
        sqlite3_reset(update.get());
        sqlite3_clear_bindings(update.get());
        BindText(update.get(), 1, *protectedText);
        BindText(update.get(), 2, *protectedPreview);
        BindText(update.get(), 3, *contentHash);
        sqlite3_bind_int64(update.get(), 4, id);
        if (sqlite3_step(update.get()) != SQLITE_DONE) {
          CaptureError();
          return false;
        }
      }
    }

    if (version < 3) {
      if (!Exec("ALTER TABLE file_index RENAME TO file_index_v2;") ||
          !Exec("CREATE TABLE file_index ("
                "id INTEGER PRIMARY KEY AUTOINCREMENT,"
                "path TEXT NOT NULL COLLATE NOCASE UNIQUE,"
                "name TEXT NOT NULL,"
                "is_directory INTEGER NOT NULL,"
                "icon_key TEXT NOT NULL,"
                "last_write_time INTEGER NOT NULL,"
                "size INTEGER NOT NULL,"
                "indexed_at INTEGER NOT NULL,"
                "root TEXT NOT NULL DEFAULT '',"
                "content_state INTEGER NOT NULL DEFAULT 0,"
                "content_bytes INTEGER NOT NULL DEFAULT 0,"
                "scan_generation INTEGER NOT NULL DEFAULT 0"
                ");") ||
          // The new path column is case-insensitive, so case-only duplicates collapse.
          !Exec("INSERT OR IGNORE INTO file_index "
                "(path,name,is_directory,icon_key,last_write_time,size,indexed_at) "
                "SELECT path,name,is_directory,icon_key,last_write_time,size,indexed_at "
                "FROM file_index_v2;") ||
          !Exec("DROP TABLE file_index_v2;")) {
        return false;
      }
    }
    if (version < 4) {
      if (!Exec("ALTER TABLE clipboard_history ADD COLUMN pinned INTEGER NOT NULL DEFAULT 0;") ||
          !Exec("CREATE TABLE timers (id INTEGER PRIMARY KEY, name TEXT NOT NULL, duration INTEGER NOT NULL, deadline INTEGER NOT NULL, remaining INTEGER NOT NULL, phase INTEGER NOT NULL);") ||
          !Exec("CREATE TABLE stopwatch (id INTEGER PRIMARY KEY CHECK(id=1), elapsed INTEGER NOT NULL);")) return false;
    }
    return true;
  }

  static std::optional<std::wstring> ProtectText(const std::wstring& value) {
    DATA_BLOB input{
        static_cast<DWORD>((value.size() + 1) * sizeof(wchar_t)),
        reinterpret_cast<BYTE*>(const_cast<wchar_t*>(value.c_str()))};
    DATA_BLOB output{};
    DWORD protectionFlags = CRYPTPROTECT_UI_FORBIDDEN;
    if (!CryptProtectData(&input, L"FeatherCast clipboard", nullptr, nullptr,
                          nullptr, protectionFlags, &output)) {
      // The offline Windows test account has no user DPAPI master key. Keep
      // production strictly user-scoped, but let test executables that opt
      // in exercise persistence with a machine-scoped key.
      if (!feathercast::dpapi::MachineScopeFallbackAllowed() ||
          !CryptProtectData(&input, L"FeatherCast clipboard", nullptr, nullptr,
                            nullptr,
                            protectionFlags | CRYPTPROTECT_LOCAL_MACHINE,
                            &output)) {
        return std::nullopt;
      }
    }

    DWORD chars = 0;
    if (!CryptBinaryToStringW(output.pbData, output.cbData,
                              CRYPT_STRING_BASE64 | CRYPT_STRING_NOCRLF,
                              nullptr, &chars)) {
      LocalFree(output.pbData);
      return std::nullopt;
    }
    std::wstring encoded(chars, L'\0');
    const bool converted =
        CryptBinaryToStringW(output.pbData, output.cbData,
                             CRYPT_STRING_BASE64 | CRYPT_STRING_NOCRLF,
                             encoded.data(), &chars) != FALSE;
    LocalFree(output.pbData);
    if (!converted) return std::nullopt;
    if (!encoded.empty() && encoded.back() == L'\0') encoded.pop_back();
    return encoded;
  }

  static std::optional<std::wstring> UnprotectText(const std::wstring& value) {
    DWORD bytes = 0;
    if (!CryptStringToBinaryW(value.c_str(), static_cast<DWORD>(value.size()),
                              CRYPT_STRING_BASE64, nullptr, &bytes, nullptr,
                              nullptr)) {
      return std::nullopt;
    }
    std::vector<BYTE> encrypted(bytes);
    if (!CryptStringToBinaryW(value.c_str(), static_cast<DWORD>(value.size()),
                              CRYPT_STRING_BASE64, encrypted.data(), &bytes,
                              nullptr, nullptr)) {
      return std::nullopt;
    }
    DATA_BLOB input{bytes, encrypted.data()};
    DATA_BLOB output{};
    if (!CryptUnprotectData(&input, nullptr, nullptr, nullptr, nullptr,
                            CRYPTPROTECT_UI_FORBIDDEN, &output)) {
      return std::nullopt;
    }
    if (output.cbData < sizeof(wchar_t) ||
        output.cbData % sizeof(wchar_t) != 0) {
      LocalFree(output.pbData);
      return std::nullopt;
    }
    const auto* text = reinterpret_cast<const wchar_t*>(output.pbData);
    const size_t chars = output.cbData / sizeof(wchar_t);
    const size_t length = chars > 0 && text[chars - 1] == L'\0' ? chars - 1 : chars;
    std::wstring decoded(text, text + length);
    LocalFree(output.pbData);
    return decoded;
  }

  static std::optional<std::wstring> ContentHash(const std::wstring& value) {
    if (value.size() > static_cast<size_t>(std::numeric_limits<ULONG>::max()) /
                          sizeof(wchar_t)) {
      return std::nullopt;
    }
    struct Sha256Alg {
      BCRYPT_ALG_HANDLE handle = nullptr;
      Sha256Alg() {
        if (BCryptOpenAlgorithmProvider(&handle, BCRYPT_SHA256_ALGORITHM,
                                        nullptr, 0) < 0) {
          handle = nullptr;
        }
      }
      ~Sha256Alg() {
        if (handle) BCryptCloseAlgorithmProvider(handle, 0);
      }
    };
    static const Sha256Alg sha256;
    if (!sha256.handle) return std::nullopt;

    BYTE hash[32]{};
    const ULONG bytes = static_cast<ULONG>(value.size() * sizeof(wchar_t));
    BYTE dummy = 0;
    PUCHAR input = bytes > 0 ? reinterpret_cast<PUCHAR>(const_cast<wchar_t*>(value.data()))
                             : &dummy;
    if (BCryptHash(sha256.handle, nullptr, 0, input, bytes, hash,
                   static_cast<ULONG>(sizeof(hash))) < 0) {
      return std::nullopt;
    }
    static constexpr wchar_t kHex[] = L"0123456789abcdef";
    std::wstring out;
    out.reserve(64);
    for (const BYTE byte : hash) {
      out.push_back(kHex[(byte >> 4) & 0x0F]);
      out.push_back(kHex[byte & 0x0F]);
    }
    return out;
  }

  bool Exec(const char* sql) const {
    if (!db_) return false;
    const int result = sqlite3_exec(db_, sql, nullptr, nullptr, nullptr);
    if (result != SQLITE_OK) CaptureError(result);
    return result == SQLITE_OK;
  }

  void CaptureError(int fallback = SQLITE_ERROR) const {
    const int code = db_ ? sqlite3_errcode(db_) : fallback;
    const char* message = db_ ? sqlite3_errmsg(db_) : "SQLite database is not open";
    SetError(code == SQLITE_OK ? fallback : code, message ? message : "SQLite error");
  }

  void SetError(int code, std::string message) const {
    lastError_.code = code;
    lastError_.message = std::move(message);
  }

  static void BindText(sqlite3_stmt* stmt, int index, const std::wstring& value) {
    sqlite3_bind_text16(stmt, index, value.c_str(), static_cast<int>(value.size() * sizeof(wchar_t)), SQLITE_TRANSIENT);
  }

  static void BindTextStatic(sqlite3_stmt* stmt, int index, const std::wstring& value) {
    sqlite3_bind_text16(stmt, index, value.c_str(), static_cast<int>(value.size() * sizeof(wchar_t)), SQLITE_STATIC);
  }

  static std::wstring ColumnText(sqlite3_stmt* stmt, int index) {
    const auto* raw = static_cast<const wchar_t*>(sqlite3_column_text16(stmt, index));
    const int bytes = sqlite3_column_bytes16(stmt, index);
    if (!raw || bytes <= 0) return L"";
    return std::wstring(raw, raw + bytes / static_cast<int>(sizeof(wchar_t)));
  }

  template <typename EntryVector>
  bool UpdateFileIndexImpl(
      EntryVector& entries,
      const std::vector<std::wstring>& preserveContentRoots,
      std::stop_token cancelToken, bool releaseContent) {
    if (!db_) return false;
    if (cancelToken.stop_requested()) {
      SetError(SQLITE_INTERRUPT, "file index update cancelled");
      return false;
    }

    struct ProgressGuard {
      sqlite3* db = nullptr;
      bool active = false;
      ProgressGuard(sqlite3* database, std::stop_token* token)
          : db(database), active(database && token && token->stop_possible()) {
        if (active) {
          sqlite3_progress_handler(
              db, 1000,
              [](void* context) -> int {
                return static_cast<std::stop_token*>(context)->stop_requested()
                           ? 1
                           : 0;
              },
              token);
        }
      }
      void Clear() {
        if (active && db) {
          sqlite3_progress_handler(db, 0, nullptr, nullptr);
          active = false;
        }
      }
      ~ProgressGuard() { Clear(); }
    };

    if (!Exec("BEGIN IMMEDIATE;")) return false;
    ProgressGuard progress(db_, &cancelToken);
    auto rollback = [&](bool cancelled = false) {
      progress.Clear();
      Exec("ROLLBACK;");
      if (cancelled) SetError(SQLITE_INTERRUPT, "file index update cancelled");
      return false;
    };

    Statement stmt;
    if (!stmt.Prepare(db_,
                      "INSERT INTO file_index "
                      "(path, name, is_directory, icon_key, last_write_time, size, indexed_at, "
                      "root, content_state, content_bytes, scan_generation) "
                      "VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?) "
                      "ON CONFLICT(path) DO UPDATE SET "
                      "name=excluded.name, is_directory=excluded.is_directory, "
                      "icon_key=excluded.icon_key, last_write_time=excluded.last_write_time, "
                      "size=excluded.size, indexed_at=excluded.indexed_at, root=excluded.root, "
                      "content_state=excluded.content_state, content_bytes=excluded.content_bytes, "
                      "scan_generation=excluded.scan_generation "
                      "RETURNING id;")) {
      return rollback();
    }
    Statement stored;
    Statement removeContent;
    Statement insertContent;
    if (!stored.Prepare(db_,
                        "SELECT last_write_time, size, content_state "
                        "FROM file_index WHERE path=?;") ||
        !removeContent.Prepare(
            db_, "DELETE FROM file_content_fts WHERE rowid=?;") ||
        !insertContent.Prepare(
            db_, "INSERT INTO file_content_fts(rowid, content) VALUES (?, ?);")) {
      return rollback();
    }
    std::unordered_set<std::wstring> preserveKeys;
    preserveKeys.reserve(preserveContentRoots.size());
    for (const auto& root : preserveContentRoots) {
      preserveKeys.insert(filesystem_semantics::PathKey(root));
    }

    for (auto& entry : entries) {
      if (cancelToken.stop_requested()) return rollback(true);
      // Content the scanner did not re-read is kept only while the stored
      // row still describes the same file version; anything else would pair
      // the new metadata with missing or stale text.
      const bool keepContent =
          entry.contentUnchanged && StoredContentMatches(stored.get(), entry);
      const bool contentKnown = !entry.contentUnchanged || keepContent;
      sqlite3_reset(stmt.get());
      BindTextStatic(stmt.get(), 1, entry.path);
      BindTextStatic(stmt.get(), 2, entry.name);
      sqlite3_bind_int(stmt.get(), 3, entry.isDirectory ? 1 : 0);
      BindTextStatic(stmt.get(), 4, entry.iconKey);
      sqlite3_bind_int64(stmt.get(), 5, entry.lastWriteTime);
      sqlite3_bind_int64(stmt.get(), 6, entry.size);
      sqlite3_bind_int64(stmt.get(), 7, entry.indexedAt);
      BindTextStatic(stmt.get(), 8, entry.root);
      sqlite3_bind_int(stmt.get(), 9, contentKnown ? entry.contentState : 0);
      sqlite3_bind_int64(stmt.get(), 10, contentKnown ? entry.contentBytes : 0);
      sqlite3_bind_int64(stmt.get(), 11, entry.scanGeneration);
      if (sqlite3_step(stmt.get()) != SQLITE_ROW) {
        sqlite3_reset(stmt.get());
        return rollback(cancelToken.stop_requested());
      }
      const auto rowId = sqlite3_column_int64(stmt.get(), 0);
      sqlite3_reset(stmt.get());
      const bool preserveContent =
          !preserveKeys.empty() &&
          preserveKeys.contains(filesystem_semantics::PathKey(entry.root));
      if (preserveContent || keepContent) {
        if constexpr (!std::is_const_v<EntryVector>) {
          if (releaseContent) std::wstring{}.swap(entry.contentText);
        }
        continue;
      }
      sqlite3_reset(removeContent.get());
      sqlite3_bind_int64(removeContent.get(), 1, rowId);
      if (sqlite3_step(removeContent.get()) != SQLITE_DONE) {
        return rollback(cancelToken.stop_requested());
      }
      if (!entry.contentText.empty()) {
        sqlite3_reset(insertContent.get());
        sqlite3_bind_int64(insertContent.get(), 1, rowId);
        BindTextStatic(insertContent.get(), 2, entry.contentText);
        const int step = sqlite3_step(insertContent.get());
        sqlite3_reset(insertContent.get());
        sqlite3_clear_bindings(insertContent.get());
        if (step != SQLITE_DONE) {
          return rollback(cancelToken.stop_requested());
        }
        if constexpr (!std::is_const_v<EntryVector>) {
          if (releaseContent) std::wstring{}.swap(entry.contentText);
        }
      }
    }

    if (cancelToken.stop_requested()) return rollback(true);
    if (!entries.empty()) {
      Statement cleanupFts;
      if (!cleanupFts.Prepare(
              db_,
              "DELETE FROM file_content_fts WHERE rowid IN "
              "(SELECT id FROM file_index WHERE indexed_at <> ?);")) {
        return rollback(cancelToken.stop_requested());
      }
      sqlite3_bind_int64(cleanupFts.get(), 1, entries.front().indexedAt);
      if (sqlite3_step(cleanupFts.get()) != SQLITE_DONE) {
        return rollback(cancelToken.stop_requested());
      }
      Statement cleanup;
      if (!cleanup.Prepare(db_, "DELETE FROM file_index WHERE indexed_at <> ?;")) {
        return rollback(cancelToken.stop_requested());
      }
      sqlite3_bind_int64(cleanup.get(), 1, entries.front().indexedAt);
      if (sqlite3_step(cleanup.get()) != SQLITE_DONE) {
        return rollback(cancelToken.stop_requested());
      }
    } else if (!Exec("DELETE FROM file_index;")) {
      return rollback(cancelToken.stop_requested());
    } else if (!Exec("DELETE FROM file_content_fts;")) {
      return rollback(cancelToken.stop_requested());
    }

    if (cancelToken.stop_requested()) return rollback(true);
    progress.Clear();
    if (!Exec("COMMIT;")) {
      Exec("ROLLBACK;");
      return false;
    }
    return true;
  }

  // `stored` selects last_write_time, size and content_state by path.
  static bool StoredContentMatches(sqlite3_stmt* stored,
                                   const FileIndexEntry& entry) {
    sqlite3_reset(stored);
    BindTextStatic(stored, 1, entry.path);
    const bool matches =
        sqlite3_step(stored) == SQLITE_ROW &&
        sqlite3_column_int64(stored, 0) == entry.lastWriteTime &&
        sqlite3_column_int64(stored, 1) == entry.size &&
        sqlite3_column_int(stored, 2) == entry.contentState;
    sqlite3_reset(stored);
    return matches;
  }

  sqlite3* db_ = nullptr;
  mutable sqlite3_stmt* stmtClipFindHash_ = nullptr;
  mutable sqlite3_stmt* stmtClipUpsert_ = nullptr;
  mutable sqlite3_stmt* stmtClipPrune_ = nullptr;
  mutable StorageError lastError_;
  bool recoveredFromCorruption_ = false;
  std::filesystem::path quarantinedPath_;
};

}  // namespace feathercast::storage
