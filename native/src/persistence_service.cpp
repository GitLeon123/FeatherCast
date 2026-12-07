#include "persistence_service.hpp"

#include "file_content.hpp"
#include "file_index_service.hpp"
#include "filesystem_semantics.hpp"
#include "performance_governor.hpp"

#include <algorithm>
#include <exception>
#include <utility>

namespace feathercast::persistence {

PersistenceService::PersistenceService(std::filesystem::path settingsPath,
                                       std::filesystem::path databasePath,
                                       EventSink eventSink)
    : settingsPath_(std::move(settingsPath)),
      databasePath_(std::move(databasePath)),
      eventSink_(std::move(eventSink)) {}

PersistenceService::~PersistenceService() {
  Stop(true);
}

settings_io::LoadResult PersistenceService::LoadSettingsForStartup() const {
  return settings_io::LoadSettingsFile(settingsPath_);
}

bool PersistenceService::SaveSettingsForStartup(
    const settings::Settings& settings, std::wstring* error) const {
  return settings_io::SaveSettingsFile(settingsPath_, settings, error);
}

StorageStartupState PersistenceService::LoadStorageForStartup(
    std::size_t fileLimit, std::size_t clipboardLimit, bool loadFiles,
    std::size_t clipboardRetentionDays, bool loadClipboard) {
  StorageStartupState state;
  const bool needClipboard = loadClipboard && clipboardLimit > 0;
  if (!loadFiles && !needClipboard) {
    std::error_code ec;
    const bool exists = std::filesystem::exists(databasePath_, ec) && !ec;
    if (!exists) {
      state.opened = true;
      return state;
    }
    state.opened = EnsureStorageOpen();
    if (!state.opened) {
      state.error = storage_.LastError();
      return state;
    }
    state.recoveredFromCorruption = storage_.RecoveredFromCorruption();
    state.quarantinedPath = storage_.QuarantinedPath();
    CloseStorage();
    return state;
  }

  state.opened = EnsureStorageOpen();
  if (!state.opened) {
    state.error = storage_.LastError();
    return state;
  }

  state.recoveredFromCorruption = storage_.RecoveredFromCorruption();
  state.quarantinedPath = storage_.QuarantinedPath();
  if (loadFiles) state.files = storage_.LoadFileIndex(fileLimit);
  if (needClipboard) {
    if (!storage_.PruneClipboardHistory(clipboardLimit,
                                        clipboardRetentionDays)) {
      state.opened = false;
      state.error = storage_.LastError();
      return state;
    }
    state.clipboard = storage_.LoadClipboardHistory(clipboardLimit);
  }
  storage_.ReleaseMemory();
  return state;
}

bool PersistenceService::LoadFileIndexAsync(std::size_t limit,
                                            std::uint64_t generation) {
  return executor_.Submit([this, limit, generation,
                           deferred = DeferrableStopToken()](std::stop_token token) {
    if (token.stop_requested() || deferred.stop_requested()) return;
    std::vector<storage::FileIndexEntry> entries;
    if (EnsureStorageOpen()) entries = storage_.LoadFileIndex(limit);
    Emit(FileIndexLoaded{generation, std::move(entries),
                         storage_.IsOpen() ? storage::StorageError{}
                                           : storage_.LastError()});
  });
}

void PersistenceService::Start(std::chrono::milliseconds idleTimeout) {
  {
    std::lock_guard lock(deferrableMutex_);
    if (deferrableStop_.stop_requested()) deferrableStop_ = std::stop_source();
  }
  executor_.Start(
      1,
      [this](std::exception_ptr) { EmitWorkerFailure(L"persistence"); },
      [this]() {
        if (storage_.IsOpen()) {
          storage_.ReleaseMemory();
          CloseStorage();
          performance::TrimIdleMemory(false);
        }
      },
      idleTimeout);
}

void PersistenceService::Stop(bool drainPending) {
  {
    std::lock_guard lock(deferrableMutex_);
    deferrableStop_.request_stop();
  }
  executor_.Shutdown(drainPending);
  CloseStorage();
  std::lock_guard lock(settingsMutex_);
  pendingSettings_.reset();
  settingsSaveScheduled_ = false;
}

bool PersistenceService::SaveSettings(settings::Settings settings) {
  bool schedule = false;
  {
    std::lock_guard lock(settingsMutex_);
    pendingSettings_ = std::move(settings);
    if (!settingsSaveScheduled_) {
      settingsSaveScheduled_ = true;
      schedule = true;
    }
  }
  if (!schedule) return true;
  if (executor_.Submit(
          [this](std::stop_token token) { SettingsSaveLoop(token); })) {
    return true;
  }

  {
    std::lock_guard lock(settingsMutex_);
    pendingSettings_.reset();
    settingsSaveScheduled_ = false;
  }
  return false;
}

bool PersistenceService::PruneClipboard(std::size_t limit,
                                        std::size_t retentionDays) {
  return executor_.Submit([this, limit, retentionDays](std::stop_token token) {
    if (token.stop_requested()) return;
    const bool succeeded =
        EnsureStorageOpen() &&
        storage_.PruneClipboardHistory(limit, retentionDays);
    Emit(ClipboardPruned{
        succeeded, succeeded ? storage::StorageError{} : storage_.LastError()});
  });
}

bool PersistenceService::PinClipboard(long long id, bool pinned,
                                      std::size_t limit,
                                      std::size_t retentionDays) {
  return executor_.Submit(
      [this, id, pinned, limit, retentionDays](std::stop_token token) {
    if (token.stop_requested()) return;
    const bool succeeded = EnsureStorageOpen() &&
                           storage_.PinClipboard(id, pinned, limit,
                                                 retentionDays);
    Emit(ClipboardLoaded{succeeded ? storage_.LoadClipboardHistory(limit) : std::vector<storage::ClipboardEntry>{},
                         succeeded ? storage::StorageError{} : storage_.LastError()});
  });
}

bool PersistenceService::DeleteClipboard(long long id, std::size_t limit) {
  return executor_.Submit([this, id, limit](std::stop_token token) {
    if (token.stop_requested()) return;
    const bool succeeded =
        EnsureStorageOpen() && storage_.DeleteClipboardEntry(id);
    Emit(ClipboardLoaded{succeeded ? storage_.LoadClipboardHistory(limit) : std::vector<storage::ClipboardEntry>{},
                         succeeded ? storage::StorageError{} : storage_.LastError()});
  });
}

bool PersistenceService::LoadTimers() {
  return executor_.Submit([this](std::stop_token token) {
    if (token.stop_requested()) return;
    timers::State state;
    if (!storage_.IsOpen()) {
      std::error_code ec;
      if (!std::filesystem::exists(databasePath_, ec) && !ec) {
        Emit(TimersLoaded{std::move(state), {}});
        return;
      }
    }
    if (EnsureStorageOpen()) state = storage_.LoadTimers();
    Emit(TimersLoaded{std::move(state), storage_.LastError()});
  });
}

bool PersistenceService::SaveTimers(timers::State state, std::vector<std::wstring> expiredNames) {
  return executor_.Submit([this, state = std::move(state), names = std::move(expiredNames)](std::stop_token token) mutable {
    if (token.stop_requested()) return;
    const bool succeeded = EnsureStorageOpen() && storage_.SaveTimers(state);
    Emit(TimersSaved{succeeded, std::move(names), succeeded ? storage::StorageError{} : storage_.LastError()});
  });
}

bool PersistenceService::MergeFileIndex(
    std::vector<storage::FileIndexEntry> entries,
    std::vector<std::wstring> configuredRoots,
    std::vector<std::wstring> availableRoots, std::size_t limit,
    std::uint64_t generation,
    std::vector<std::wstring> exclusionPatterns) {
  return executor_.Submit(
      [this, entries = std::move(entries),
       configuredRoots = std::move(configuredRoots),
       availableRoots = std::move(availableRoots), limit,
       generation,
       exclusionPatterns = std::move(exclusionPatterns),
       deferred = DeferrableStopToken()](std::stop_token token) mutable {
        // Stop() requests the deferrable token before shutting the executor
        // down, so it also covers a non-draining stop.
        const auto abandoned = [&] {
          return token.stop_requested() || deferred.stop_requested();
        };
        if (abandoned()) return;
        if (!EnsureStorageOpen()) {
          Emit(FileIndexMerged{generation, false, {}, storage_.LastError()});
          return;
        }
        auto merged = files::MergeFileIndexEntries(
            storage_.LoadFileIndex(limit), std::move(entries), configuredRoots,
            availableRoots, limit, exclusionPatterns);
        if (abandoned()) return;
        // The scanner skips files that kept their size and write time and
        // relies on the stored text. Read the few whose text the database
        // does not hold, so they are not stored without content.
        for (const auto index : storage_.EntriesWithoutStoredContent(merged)) {
          if (abandoned()) return;
          auto& entry = merged[index];
          auto extraction = file_content::Extract(
              entry.path, file_content::kMaxIndexedBytes, deferred);
          entry.contentUnchanged = false;
          entry.contentState = static_cast<int>(extraction.state);
          entry.contentBytes =
              extraction.state == file_content::State::Indexed
                  ? static_cast<long long>(extraction.sourceBytes)
                  : 0;
          entry.contentText = std::move(extraction.text);
        }
        // Available roots arrive lexically normalized while configured roots
        // keep the user's spelling ("D:/Notes", "d:\notes\"), so compare keys.
        std::vector<std::wstring> preserveRoots;
        for (const auto& configured : configuredRoots) {
          const bool available = std::any_of(
              availableRoots.begin(), availableRoots.end(),
              [&](const std::wstring& root) {
                return filesystem_semantics::SamePath(root, configured);
              });
          if (!available) {
            preserveRoots.push_back(
                std::filesystem::path(configured).lexically_normal().wstring());
          }
        }
        // A stop during extraction may have cut a file's text short; keep the
        // stored index as it was rather than writing a partial merge.
        if (abandoned()) return;
        const bool succeeded = storage_.UpdateFileIndexAndReleaseContent(
            merged, preserveRoots, deferred);
        if (abandoned()) return;
        if (succeeded) {
          storage_.ReleaseMemory();
        } else {
          for (auto& entry : merged) std::wstring{}.swap(entry.contentText);
        }
        Emit(FileIndexMerged{
            generation, succeeded, succeeded ? std::move(merged)
                                             : std::vector<storage::FileIndexEntry>{},
            succeeded ? storage::StorageError{} : storage_.LastError()});
      });
}

bool PersistenceService::StoreClipboard(std::wstring text,
                                        std::wstring preview,
                                        long long capturedAt,
                                        std::size_t limit,
                                        std::size_t retentionDays) {
  return executor_.Submit(
      [this, text = std::move(text), preview = std::move(preview),
       capturedAt, limit, retentionDays](std::stop_token token) {
        if (token.stop_requested()) return;
        std::optional<storage::ClipboardEntry> entry;
        if (EnsureStorageOpen()) {
          entry = storage_.AddClipboardEntry(text, preview, capturedAt, limit,
                                             retentionDays);
        }
        auto error = entry ? storage::StorageError{} : storage_.LastError();
        Emit(ClipboardStored{std::move(entry), std::move(error)});
      });
}

bool PersistenceService::LoadClipboard(std::size_t limit,
                                       std::size_t retentionDays) {
  return executor_.Submit([this, limit, retentionDays](std::stop_token token) {
    if (token.stop_requested()) return;
    std::vector<storage::ClipboardEntry> entries;
    const bool succeeded = EnsureStorageOpen() &&
                           storage_.PruneClipboardHistory(limit,
                                                          retentionDays);
    if (succeeded) {
      entries = storage_.LoadClipboardHistory(limit);
    }
    Emit(ClipboardLoaded{
        std::move(entries),
        succeeded ? storage::StorageError{} : storage_.LastError()});
  });
}

bool PersistenceService::Clear(app::StorageOperationKind kind) {
  return executor_.Submit([this, kind](std::stop_token token) {
    if (token.stop_requested()) return;
    bool succeeded = false;
    if (EnsureStorageOpen()) {
      succeeded = kind == app::StorageOperationKind::ClearClipboard
                      ? storage_.ClearClipboardHistory()
                      : storage_.ClearFileIndex();
    }
    Emit(StorageClearCompleted{
        kind, succeeded,
        succeeded ? storage::StorageError{} : storage_.LastError()});
  });
}

std::stop_token PersistenceService::DeferrableStopToken() {
  std::lock_guard lock(deferrableMutex_);
  return deferrableStop_.get_token();
}

bool PersistenceService::EnsureStorageOpen() {
  if (storage_.IsOpen()) return true;
  if (storage_.Open(databasePath_, integrityCheckedThisSession_)) {
    integrityCheckedThisSession_ = true;
    storageOpen_.store(true, std::memory_order_release);
    return true;
  }
  integrityCheckedThisSession_ = false;
  storageOpen_.store(false, std::memory_order_release);
  return false;
}

void PersistenceService::CloseStorage() {
  storage_.Close();
  storageOpen_.store(false, std::memory_order_release);
}

void PersistenceService::Emit(Event event) const {
  if (eventSink_) eventSink_(std::move(event));
}

void PersistenceService::EmitWorkerFailure(
    const std::wstring& operation) const {
  Emit(WorkerFailed{operation});
}

void PersistenceService::SettingsSaveLoop(std::stop_token stopToken) {
  for (;;) {
    std::optional<settings::Settings> pending;
    {
      std::lock_guard lock(settingsMutex_);
      if (!pendingSettings_ || stopToken.stop_requested()) {
        settingsSaveScheduled_ = false;
        return;
      }
      pending = std::move(pendingSettings_);
      pendingSettings_.reset();
    }

    std::wstring error;
    const bool succeeded =
        settings_io::SaveSettingsFile(settingsPath_, *pending, &error);
    Emit(SettingsSaveCompleted{succeeded, std::move(error)});

    std::lock_guard lock(settingsMutex_);
    if (!pendingSettings_) {
      settingsSaveScheduled_ = false;
      return;
    }
  }
}

}  // namespace feathercast::persistence
