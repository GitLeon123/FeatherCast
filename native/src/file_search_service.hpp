#pragma once

#include "app_types.hpp"
#include "core.hpp"
#include "storage.hpp"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <thread>
#include <vector>

struct sqlite3;
struct sqlite3_stmt;

namespace feathercast::files {

struct FileQuery {
  unsigned long long generation = 0;
  std::wstring terms;
  int limit = 200;
  bool contentEnabled = false;
  // Zero lets the search core choose its bounded automatic worker count. The
  // interactive caller may still provide a lower cap through the performance
  // governor when sharing the machine with other work.
  std::size_t maxWorkers = 0;
};

struct PreparedFileIndex {
  std::uint64_t generation = 0;
  std::shared_ptr<const std::vector<app::AppEntry>> files;
};

class FileSearchService {
 public:
  using ResultSink = std::function<void(app::ResultsCollection)>;
  using ErrorSink = std::function<void(std::exception_ptr)>;
  using ProjectionSink = std::function<void(PreparedFileIndex)>;

  FileSearchService(std::filesystem::path databasePath, ResultSink sink = {},
                    ErrorSink errors = {}, ProjectionSink projection = {});
  ~FileSearchService();
  FileSearchService(const FileSearchService&) = delete;
  FileSearchService& operator=(const FileSearchService&) = delete;

  void Start(
      std::chrono::milliseconds idleTimeout = std::chrono::seconds(30));
  void Stop();
  void UpdateFiles(std::vector<app::AppEntry> files);
  // Publishes an immutable corpus from the service worker. The UI only
  // transfers ownership of the source vector and never sorts/prepares tens of
  // thousands of entries on its message thread.
  bool UpdateFilesAsync(std::vector<app::AppEntry> files,
                        std::uint64_t generation = 0);
  bool UpdateStorageFilesAsync(
      std::vector<storage::FileIndexEntry> entries,
      std::uint64_t generation);
  bool Query(FileQuery query);
  void Invalidate(unsigned long long generation);

 private:
  struct Corpus;
  struct ExitGate {
    std::mutex mutex;
    std::condition_variable cv;
    std::size_t active = 0;
  };
  static std::shared_ptr<Corpus> BuildCorpus(std::vector<app::AppEntry> files,
                                             std::uint64_t generation);
  void WorkerLoop(std::stop_token token, std::shared_ptr<ExitGate> gate);
  void SpawnWorkerLocked(std::jthread& retired);
  app::ResultsCollection Compute(const FileQuery& query, std::stop_token token);
  bool EnsureDatabase();
  void CloseDatabase();
  std::vector<std::wstring> QueryContent(const FileQuery& query,
                                         std::size_t limit,
                                         std::stop_token token);

  std::filesystem::path databasePath_;
  ResultSink sink_;
  ErrorSink errors_;
  ProjectionSink projectionSink_;
  sqlite3* database_ = nullptr;
  sqlite3_stmt* contentStatement_ = nullptr;
  std::jthread worker_;
  std::shared_ptr<ExitGate> exitGate_ = std::make_shared<ExitGate>();
  std::chrono::milliseconds idleTimeout_{std::chrono::seconds(30)};
  std::mutex mutex_;
  std::condition_variable cv_;
  std::optional<FileQuery> pending_;
  std::optional<std::vector<app::AppEntry>> pendingFiles_;
  std::uint64_t pendingFilesGeneration_ = 0;
  std::optional<std::vector<storage::FileIndexEntry>> pendingStorageFiles_;
  std::uint64_t pendingStorageFilesGeneration_ = 0;
  std::uint64_t corpusVersion_ = 0;
  std::shared_ptr<const Corpus> corpus_;
  std::atomic<unsigned long long> generation_ = 0;
  bool started_ = false;
  bool workerActive_ = false;
  bool stopping_ = false;
};

}  // namespace feathercast::files
