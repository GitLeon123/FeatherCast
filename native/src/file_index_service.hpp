#pragma once

#include "file_content.hpp"
#include "storage.hpp"

#include <condition_variable>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <stop_token>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <vector>

namespace feathercast::files {

struct IndexRequest {
  std::uint64_t generation = 0;
  std::vector<std::wstring> roots;
  std::size_t limit = 5000;
  bool contentEnabled = false;
  std::vector<std::wstring> exclusionPatterns;
  // Cap total newly extracted UTF-16 content held in RAM during a single scan
  // (~16 MB at 8M wchars); larger corpora finish across short follow-up
  // batches while previously extracted entries carry forward with 0 RAM.
  std::size_t maxInMemoryContentChars = 8u * 1024u * 1024u;
};

struct IndexStatus {
  std::uint64_t generation = 0;
  std::vector<storage::FileIndexEntry> entries;
  std::size_t indexedContentFiles = 0;
  long long indexedContentBytes = 0;
  std::size_t unavailableRoots = 0;
  std::size_t discoveredEntries = 0;
  std::size_t entryLimit = 0;
  bool limitReached = false;
  std::vector<std::wstring> configuredRoots;
  std::vector<std::wstring> availableRoots;
  bool live = false;
  std::wstring message;
};

// A root's change watch can break (an unsupported file system, an
// inaccessible root, a failed read). Each consecutive failure waits longer
// before the watchers restart and the roots are rescanned; after
// kMaxWatchRetries failures without a delivered notification in between the
// root stays unwatched, like a network root, until the index is reconfigured
// or rebuilt. Buffer overflows are not failures, but consecutive overflows
// space out their rescans with the same delays.
inline constexpr std::size_t kMaxWatchRetries = 8;
constexpr std::chrono::milliseconds WatchRetryDelay(std::size_t attempt) {
  constexpr std::chrono::milliseconds kInitial{250};
  constexpr std::chrono::milliseconds kMax{60'000};
  auto delay = kInitial;
  for (std::size_t i = 1; i < attempt && delay < kMax; ++i) delay *= 2;
  return delay < kMax ? delay : kMax;
}

bool IsFixedLocalIndexRoot(const std::filesystem::path& path);
bool MatchesRelativePathExclusion(
    std::wstring_view relativePath,
    const std::vector<std::wstring>& exclusionPatterns);

std::vector<storage::FileIndexEntry> MergeFileIndexEntries(
    const std::vector<storage::FileIndexEntry>& previous,
    std::vector<storage::FileIndexEntry> scanned,
    const std::vector<std::wstring>& configuredRoots,
    const std::vector<std::wstring>& availableRoots, std::size_t limit,
    const std::vector<std::wstring>& exclusionPatterns = {});

class FileIndexService {
 public:
  using ResultSink = std::function<void(IndexStatus)>;
  using ErrorSink = std::function<void(std::exception_ptr)>;

  explicit FileIndexService(ResultSink sink = {}, ErrorSink errors = {},
                            std::filesystem::path databasePath = {});
  ~FileIndexService();
  FileIndexService(const FileIndexService&) = delete;
  FileIndexService& operator=(const FileIndexService&) = delete;

  void SetDatabasePath(std::filesystem::path databasePath);
  void Start(
      std::chrono::milliseconds idleTimeout = std::chrono::seconds(20));
  void Stop();
  void Pause();
  // Indexing remains cancellable while the launcher is interactive. The
  // worker uses this signal to yield between filesystem operations instead of
  // competing with keyboard and pointer input at full speed.
  void SetInteractive(bool interactive);
  bool Reconfigure(IndexRequest request);
  bool Rebuild();
  bool IsCurrent(std::uint64_t generation) const;

 private:
  struct WatcherGroup;
  struct ExitGate {
    std::mutex mutex;
    std::condition_variable cv;
    std::size_t active = 0;
  };
  // What the last delivered scan learned about one file's content. The next
  // scan reuses it while the file keeps its size and write time, instead of
  // reading and decoding the file again.
  struct ContentRecord {
    long long lastWriteTime = 0;
    long long size = 0;
    int contentState = 0;
    long long contentBytes = 0;
  };
  using ContentRecords = std::unordered_map<std::wstring, ContentRecord>;

  static ContentRecords LoadContentRecordsFromDatabase(
      const std::filesystem::path& databasePath);
  void EnsureWorker();
  void WorkerLoop(std::stop_token token, std::shared_ptr<ExitGate> gate);
  IndexStatus Scan(const IndexRequest& request, std::stop_token token,
                   const ContentRecords& previous,
                   ContentRecords& current,
                   bool& moreContentPending) const;
  void RestartWatchers(const IndexRequest& request);
  void StopWatchers();
  void ScheduleWatchRefresh(bool restartWatchers = false);
  // Called by a watcher whose watch broke; see WatchRetryDelay.
  void ScheduleWatchRetry(const std::wstring& root);
  void ClearWatchFailures(const std::wstring& root);
  // Requires mutex_. Drops the content records, also for a scan in flight,
  // so the next scan reads every file again.
  void ForgetContentRecords();
  // Requires mutex_. Explicit requests start a fresh retry budget.
  void ResetRetries();

  ResultSink sink_;
  ErrorSink errors_;
  std::filesystem::path databasePath_;
  std::jthread worker_;
  std::shared_ptr<ExitGate> exitGate_ = std::make_shared<ExitGate>();
  std::chrono::milliseconds idleTimeout_{std::chrono::seconds(20)};
  mutable std::mutex mutex_;
  std::condition_variable cv_;
  std::optional<IndexRequest> request_;
  std::unique_ptr<WatcherGroup> watcherGroup_;
  std::mutex watchersMutex_;
  std::atomic<std::uint64_t> currentGeneration_ = 0;
  std::atomic<bool> interactive_ = false;
  std::atomic<bool> stoppingAtomic_ = false;
  bool started_ = false;
  bool workerActive_ = false;
  bool stopping_ = false;
  std::atomic<bool> paused_ = false;
  bool rebuildPending_ = false;
  bool restartWatchersPending_ = false;
  std::chrono::steady_clock::time_point rebuildAfter_{};
  std::chrono::seconds retryDelay_{2};
  // A scan that finds unavailable roots is retried with full rescans only a
  // few times. After that the pending rebuild is a probe: it checks the roots
  // the last scan missed and rescans only once one of them is back.
  std::size_t retryAttempts_ = 0;
  bool probeOnly_ = false;
  std::vector<std::wstring> unavailableRoots_;
  // Consecutive watch failures per root, cleared by a delivered notification
  // from that root and by explicit requests.
  std::unordered_map<std::wstring, std::size_t> watchFailures_;
  // Content results of the last delivered scan, keyed by path. The epoch
  // changes whenever they are dropped, so a scan that was running at that
  // moment does not store its results.
  ContentRecords contentRecords_;
  std::uint64_t contentEpoch_ = 0;
  bool contentRecordsDroppedForIdle_ = false;
};

}  // namespace feathercast::files
