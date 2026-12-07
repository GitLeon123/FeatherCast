#pragma once

#include "app_types.hpp"
#include "background_executor.hpp"
#include "settings_io.hpp"
#include "storage.hpp"

#include <atomic>
#include <chrono>
#include <filesystem>
#include <functional>
#include <mutex>
#include <optional>
#include <stop_token>
#include <string>
#include <variant>
#include <vector>

namespace feathercast::persistence {

struct StorageStartupState {
  bool opened = false;
  bool recoveredFromCorruption = false;
  std::filesystem::path quarantinedPath;
  storage::StorageError error;
  std::vector<storage::FileIndexEntry> files;
  std::vector<storage::ClipboardEntry> clipboard;
};

struct SettingsSaveCompleted {
  bool succeeded = false;
  std::wstring error;
};

struct FileIndexLoaded {
  std::uint64_t generation = 0;
  std::vector<storage::FileIndexEntry> entries;
  storage::StorageError error;
};

struct FileIndexMerged {
  std::uint64_t generation = 0;
  bool succeeded = false;
  std::vector<storage::FileIndexEntry> entries;
  storage::StorageError error;
};

struct ClipboardStored {
  std::optional<storage::ClipboardEntry> entry;
  storage::StorageError error;
};

struct ClipboardLoaded {
  std::vector<storage::ClipboardEntry> entries;
  storage::StorageError error;
};

struct ClipboardPruned {
  bool succeeded = false;
  storage::StorageError error;
};

struct TimersLoaded {
  timers::State state;
  storage::StorageError error;
};
struct TimersSaved {
  bool succeeded = false;
  std::vector<std::wstring> expiredNames;
  storage::StorageError error;
};

struct StorageClearCompleted {
  app::StorageOperationKind kind =
      app::StorageOperationKind::ClearClipboard;
  bool succeeded = false;
  storage::StorageError error;
};

struct WorkerFailed {
  std::wstring operation;
};

using Event =
    std::variant<SettingsSaveCompleted, FileIndexLoaded, FileIndexMerged,
                 ClipboardStored, ClipboardLoaded, ClipboardPruned,
                 StorageClearCompleted, WorkerFailed, TimersLoaded, TimersSaved>;

class PersistenceService {
 public:
  using EventSink = std::function<void(Event)>;

  PersistenceService(std::filesystem::path settingsPath,
                     std::filesystem::path databasePath,
                     EventSink eventSink = {});
  ~PersistenceService();

  PersistenceService(const PersistenceService&) = delete;
  PersistenceService& operator=(const PersistenceService&) = delete;

  settings_io::LoadResult LoadSettingsForStartup() const;
  bool SaveSettingsForStartup(const settings::Settings& settings,
                              std::wstring* error = nullptr) const;
  StorageStartupState LoadStorageForStartup(std::size_t fileLimit,
                                            std::size_t clipboardLimit,
                                            bool loadFiles = true,
                                            std::size_t clipboardRetentionDays = 0,
                                            bool loadClipboard = true);
  // Loads the persisted file index on demand, which keeps startup cheap when
  // the Files scope is not used. The result arrives as FileIndexLoaded.
  bool LoadFileIndexAsync(std::size_t limit, std::uint64_t generation);

  void Start(
      std::chrono::milliseconds idleTimeout = std::chrono::seconds(15));
  bool IsStorageOpen() const noexcept {
    return storageOpen_.load(std::memory_order_acquire);
  }
  // With drainPending, queued writes (settings, clipboard, timers) still
  // complete. File index loads and merges are deferrable: they are skipped or
  // abandoned without writing, since the next start rescans the roots anyway
  // and a large merge could otherwise hold up shutdown for a long time.
  void Stop(bool drainPending = true);

  bool SaveSettings(settings::Settings settings);
  bool PruneClipboard(std::size_t limit, std::size_t retentionDays = 0);
  bool PinClipboard(long long id, bool pinned, std::size_t limit,
                    std::size_t retentionDays = 0);
  // Deletes one clipboard entry; the refreshed history arrives as
  // ClipboardLoaded.
  bool DeleteClipboard(long long id, std::size_t limit);
  bool LoadTimers();
  bool SaveTimers(timers::State state, std::vector<std::wstring> expiredNames = {});
  bool MergeFileIndex(std::vector<storage::FileIndexEntry> entries,
                      std::vector<std::wstring> configuredRoots,
                      std::vector<std::wstring> availableRoots,
                      std::size_t limit, std::uint64_t generation,
                      std::vector<std::wstring> exclusionPatterns = {});
  bool StoreClipboard(std::wstring text, std::wstring preview,
                      long long capturedAt, std::size_t limit,
                      std::size_t retentionDays = 0);
  bool LoadClipboard(std::size_t limit, std::size_t retentionDays = 0);
  bool Clear(app::StorageOperationKind kind);

 private:
  bool EnsureStorageOpen();
  void CloseStorage();
  void Emit(Event event) const;
  void EmitWorkerFailure(const std::wstring& operation) const;
  void SettingsSaveLoop(std::stop_token stopToken);
  // Token for work that Stop() abandons even while draining.
  std::stop_token DeferrableStopToken();

  std::filesystem::path settingsPath_;
  std::filesystem::path databasePath_;
  EventSink eventSink_;
  background::Executor executor_;
  storage::Storage storage_;

  std::mutex settingsMutex_;
  std::optional<settings::Settings> pendingSettings_;
  bool settingsSaveScheduled_ = false;

  std::mutex deferrableMutex_;
  std::stop_source deferrableStop_;
  bool integrityCheckedThisSession_ = false;
  std::atomic<bool> storageOpen_{false};
};

}  // namespace feathercast::persistence
