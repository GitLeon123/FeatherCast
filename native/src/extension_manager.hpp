#pragma once

#include "extension_protocol.hpp"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <ctime>
#include <cwctype>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <thread>
#include <vector>

namespace feathercast::extensions {

struct PluginHealth {
  std::wstring id;
  std::wstring name;
  std::wstring version;
  std::filesystem::path directory;
  bool available = false;
  int failureStrikes = 0;
  std::wstring lastError;
};

class ExtensionManager {
 public:
  ExtensionManager() = default;
  ~ExtensionManager() { Shutdown(); }

  ExtensionManager(const ExtensionManager&) = delete;
  ExtensionManager& operator=(const ExtensionManager&) = delete;

  void Initialize(std::filesystem::path dataDir, std::filesystem::path exeDir, HWND notifyHwnd, UINT notifyMessage) {
    stop_.store(false, std::memory_order_release);
    dataDir_ = std::move(dataDir);
    exeDir_ = std::move(exeDir);
    notifyHwnd_ = notifyHwnd;
    notifyMessage_ = notifyMessage;
    Reload();
  }

  void SetInteractive(bool interactive) {
    const bool previous =
        interactive_.exchange(interactive, std::memory_order_acq_rel);
    if (previous && !interactive) {
      lastInteractiveEndTick_.store(GetTickCount64(), std::memory_order_release);
      queryCv_.notify_one();
    }
  }

  void SetConcurrencyLimit(std::size_t limit) {
    queryConcurrencyLimit_.store(std::max<std::size_t>(1, limit),
                                 std::memory_order_release);
  }

  size_t PluginCount() const {
    return pluginCount_.load(std::memory_order_acquire);
  }

  size_t RunningHostCount() const {
    return runningHostCount_.load(std::memory_order_acquire);
  }

  void CancelQuery() {
    {
      std::lock_guard lock(queryMutex_);
      pendingQuery_.reset();
      ++latestRequestedGeneration_;
    }
    queryCv_.notify_all();
  }

  void ReapIdle(
      std::chrono::milliseconds minIdle = std::chrono::milliseconds::zero()) {
    std::vector<std::shared_ptr<Plugin>> plugins;
    {
      std::lock_guard pluginsLock(pluginsMutex_);
      plugins = plugins_;
    }
    const ULONGLONG now = GetTickCount64();
    const ULONGLONG minIdleMs =
        minIdle.count() > 0 ? static_cast<ULONGLONG>(minIdle.count()) : 0ULL;
    bool stoppedAny = false;
    for (const auto& plugin : plugins) {
      std::unique_lock ioLock(plugin->ioMutex, std::try_to_lock);
      if (!ioLock.owns_lock()) continue;
      if (!plugin->process && !plugin->job && !plugin->stdinWrite &&
          !plugin->stdoutRead && !plugin->ioEvent) {
        continue;
      }
      if (minIdleMs > 0) {
        const ULONGLONG lastTick =
            plugin->lastActivityTick.load(std::memory_order_acquire);
        if (now >= lastTick && (now - lastTick) < minIdleMs) continue;
      }
      StopProcess(*plugin);
      stoppedAny = true;
    }
    if (minIdleMs == 0 || stoppedAny ||
        runningHostCount_.load(std::memory_order_acquire) == 0) {
      std::lock_guard cacheLock(cacheMutex_);
      cache_.clear();
      ++reloadGeneration_;
    }
    if (stoppedAny && runningHostCount_.load(std::memory_order_acquire) == 0) {
      queryCv_.notify_one();
    }
  }

  void Shutdown() {
    std::vector<std::shared_ptr<Plugin>> oldPlugins;
    {
      std::lock_guard pluginsLock(pluginsMutex_);
      oldPlugins = plugins_;
    }
    for (const auto& plugin : oldPlugins) {
      plugin->available.store(false, std::memory_order_release);
      if (plugin->cancel) plugin->cancel->Cancel();
    }

    std::jthread worker;
    {
      std::unique_lock lock(queryMutex_);
      stop_.store(true, std::memory_order_release);
      hasPlugins_.store(false, std::memory_order_release);
      pluginCount_.store(0, std::memory_order_release);
      pendingQuery_.reset();
      ++latestRequestedGeneration_;
      queryCv_.wait(lock, [&] { return !queryWorkerRespawning_; });
      if (queryThread_.joinable()) queryThread_.request_stop();
      worker = std::move(queryThread_);
      queryWorkerActive_ = false;
    }
    queryCv_.notify_all();
    if (worker.joinable()) worker.join();

    {
      std::lock_guard pluginsLock(pluginsMutex_);
      oldPlugins.swap(plugins_);
    }
    for (const auto& plugin : oldPlugins) {
      plugin->available.store(false, std::memory_order_release);
      if (plugin->cancel) plugin->cancel->Cancel();
      std::lock_guard ioLock(plugin->ioMutex);
      StopProcess(*plugin);
    }
    {
      std::lock_guard cacheLock(cacheMutex_);
      cache_.clear();
      ++reloadGeneration_;
    }
  }

  void Reload() {
    {
      std::lock_guard cacheLock(cacheMutex_);
      cache_.clear();
      ++reloadGeneration_;
    }
    std::vector<std::shared_ptr<Plugin>> oldPlugins;
    {
      std::lock_guard pluginsLock(pluginsMutex_);
      oldPlugins.swap(plugins_);
    }
    for (const auto& plugin : oldPlugins) {
      plugin->available.store(false, std::memory_order_release);
      if (plugin->cancel) plugin->cancel->Cancel();
    }
    for (const auto& plugin : oldPlugins) {
      std::lock_guard ioLock(plugin->ioMutex);
      StopProcess(*plugin);
    }

    auto discovery = DiscoverManifests(dataDir_, exeDir_);
    for (const auto& error : discovery.errors) Log(error);
    std::vector<std::shared_ptr<Plugin>> loaded;
    loaded.reserve(discovery.manifests.size());
    auto generationCancel =
        discovery.manifests.empty() ? nullptr : std::make_shared<CancelSignal>();
    for (auto& manifest : discovery.manifests) {
      auto plugin = std::make_shared<Plugin>();
      plugin->manifest = std::move(manifest);
      plugin->cancel = generationCancel;
      loaded.push_back(std::move(plugin));
    }
    const size_t loadedCount = loaded.size();
    {
      std::lock_guard pluginsLock(pluginsMutex_);
      plugins_ = std::move(loaded);
    }
    pluginCount_.store(loadedCount, std::memory_order_release);
    hasPlugins_.store(loadedCount > 0, std::memory_order_release);
    if (loadedCount > 0 || !discovery.errors.empty()) {
      Log(L"Loaded " + std::to_wstring(loadedCount) + L" extension(s)");
    }

    {
      std::lock_guard cacheLock(cacheMutex_);
      cache_.clear();
      ++reloadGeneration_;
    }
  }

  void RequestQuery(std::wstring query, unsigned long long generation) {
    if (!hasPlugins_.load(std::memory_order_acquire)) return;
    if (TrimWide(query).empty()) return;
    {
      std::lock_guard cacheLock(cacheMutex_);
      if (cache_.contains(query)) return;
    }

    std::jthread finishedWorker;
    bool notify = false;
    bool respawn = false;
    {
      std::lock_guard queryLock(queryMutex_);
      if (stop_.load(std::memory_order_acquire)) return;
      if (runningQuery_ == query) {
        runningGeneration_ = generation;
        latestRequestedGeneration_ = generation;
        return;
      }
      if (pendingQuery_ && pendingQuery_->query == query) {
        pendingQuery_->generation = generation;
        latestRequestedGeneration_ = generation;
        return;
      }
      pendingQuery_ = PendingQuery{std::move(query), generation};
      latestRequestedGeneration_ = generation;
      lastQueryRequestTick_.store(GetTickCount64(), std::memory_order_release);
      if (!queryWorkerActive_ && !queryWorkerRespawning_) {
        if (queryThread_.joinable()) finishedWorker = std::move(queryThread_);
        queryWorkerRespawning_ = true;
        respawn = true;
      } else if (queryWorkerActive_) {
        notify = true;
      }
    }
    if (notify) queryCv_.notify_one();
    if (respawn) FinishWorkerRespawn(std::move(finishedWorker));
  }

  std::vector<QueryResultItem> CachedResultsFor(const std::wstring& query) const {
    if (!hasPlugins_.load(std::memory_order_acquire)) return {};
    std::lock_guard cacheLock(cacheMutex_);
    if (const auto found = cache_.find(query); found != cache_.end()) return found->second;
    return {};
  }

  std::vector<PluginHealth> Health() const {
    std::vector<PluginHealth> out;
    std::lock_guard pluginsLock(pluginsMutex_);
    out.reserve(plugins_.size());
    for (const auto& plugin : plugins_) {
      std::lock_guard healthLock(plugin->healthMutex);
      out.push_back({
          plugin->manifest.id,
          plugin->manifest.name,
          plugin->manifest.version,
          plugin->manifest.directory,
          plugin->available.load(),
          plugin->failureStrikes.load(),
          plugin->lastError,
      });
    }
    return out;
  }

  std::optional<ActivationResponse> Activate(const QueryResultItem& item,
                                             std::chrono::milliseconds timeout = std::chrono::seconds(2)) {
    std::shared_ptr<Plugin> plugin;
    {
      std::lock_guard pluginsLock(pluginsMutex_);
      for (const auto& candidate : plugins_) {
        if (candidate->manifest.id == item.pluginId) {
          plugin = candidate;
          break;
        }
      }
    }
    if (!plugin || !plugin->available.load()) return std::nullopt;

    const auto response =
        Exchange(*plugin, BuildActivateRequestJson(plugin->manifest, dataDir_, item), timeout);
    if (runningHostCount_.load(std::memory_order_acquire) > 0) {
      EnsureIdleReaperStarted();
    }
    if (!response) return std::nullopt;
    return ParseActivationResponse(*response);
  }

 private:
  struct CancelSignal {
    HANDLE event = nullptr;
    CancelSignal() : event(CreateEventW(nullptr, TRUE, FALSE, nullptr)) {}
    ~CancelSignal() {
      if (event && event != INVALID_HANDLE_VALUE) CloseHandle(event);
    }
    CancelSignal(const CancelSignal&) = delete;
    CancelSignal& operator=(const CancelSignal&) = delete;
    void Cancel() noexcept {
      if (event && event != INVALID_HANDLE_VALUE) SetEvent(event);
    }
    bool Canceled() const noexcept {
      return event && event != INVALID_HANDLE_VALUE &&
             WaitForSingleObject(event, 0) == WAIT_OBJECT_0;
    }
  };

  struct Plugin {
    Manifest manifest;
    std::shared_ptr<CancelSignal> cancel;
    std::atomic<bool> available = true;
    std::atomic<int> failureStrikes = 0;
    std::atomic<ULONGLONG> lastActivityTick = 0;
    mutable std::mutex healthMutex;
    std::wstring lastError;
    HANDLE process = nullptr;
    HANDLE job = nullptr;
    HANDLE stdinWrite = nullptr;
    HANDLE stdoutRead = nullptr;
    HANDLE ioEvent = nullptr;
    bool processCounted = false;
    std::mutex ioMutex;
  };

  struct PendingQuery {
    std::wstring query;
    unsigned long long generation = 0;
  };

  struct QueryBatch {
    const std::vector<std::shared_ptr<Plugin>>* plugins = nullptr;
    const std::wstring* query = nullptr;
    std::stop_token stopToken;
    std::atomic<size_t> nextPlugin{0};
    std::mutex resultsMutex;
    std::vector<QueryResultItem> results;
  };

  static std::wstring TrimWide(std::wstring value) {
    auto first = std::find_if_not(value.begin(), value.end(), [](wchar_t ch) { return std::iswspace(ch) != 0; });
    auto last = std::find_if_not(value.rbegin(), value.rend(), [](wchar_t ch) { return std::iswspace(ch) != 0; }).base();
    if (first >= last) return L"";
    return std::wstring(first, last);
  }

  static void CloseHandleIfSet(HANDLE& handle) {
    if (handle && handle != INVALID_HANDLE_VALUE) {
      CloseHandle(handle);
      handle = nullptr;
    }
  }

  static std::wstring QuoteCommandArg(const std::filesystem::path& path) {
    std::wstring value = path.wstring();
    std::wstring out = L"\"";
    for (const wchar_t ch : value) {
      if (ch == L'"') out += L"\\\"";
      else out.push_back(ch);
    }
    out.push_back(L'"');
    return out;
  }

  static bool ProcessRunning(HANDLE process) {
    return process && WaitForSingleObject(process, 0) == WAIT_TIMEOUT;
  }

  void FinishWorkerRespawn(std::jthread finishedWorker) {
    if (finishedWorker.joinable()) finishedWorker.join();
    bool notifyShutdown = false;
    {
      std::lock_guard queryLock(queryMutex_);
      queryWorkerRespawning_ = false;
      if (stop_.load(std::memory_order_acquire)) {
        notifyShutdown = true;
      } else if (!queryWorkerActive_) {
        StartQueryWorkerLocked();
      }
    }
    if (notifyShutdown) queryCv_.notify_all();
  }

  void EnsureIdleReaperStarted() {
    std::jthread finishedWorker;
    bool respawn = false;
    {
      std::lock_guard queryLock(queryMutex_);
      if (stop_.load(std::memory_order_acquire) || queryWorkerActive_ ||
          queryWorkerRespawning_) {
        return;
      }
      if (queryThread_.joinable()) finishedWorker = std::move(queryThread_);
      queryWorkerRespawning_ = true;
      respawn = true;
    }
    if (respawn) FinishWorkerRespawn(std::move(finishedWorker));
  }

  void StopHelperThreads() {
    std::vector<std::jthread> helpers;
    {
      std::lock_guard lock(helperMutex_);
      helpersStop_ = true;
      helpers.swap(helperThreads_);
    }
    helperCv_.notify_all();
    for (auto& helper : helpers) {
      if (helper.joinable()) helper.join();
    }
    {
      std::lock_guard lock(helperMutex_);
      helpersStop_ = false;
    }
  }

  void EnsureHelperThreads(size_t neededHelpers) {
    if (neededHelpers == 0) {
      if (!helperThreads_.empty()) StopHelperThreads();
      return;
    }
    if (helperThreads_.size() == neededHelpers) return;
    if (helperThreads_.size() > neededHelpers) {
      StopHelperThreads();
    }
    const std::uint64_t initialBatchId = currentBatchId_;
    helperThreads_.reserve(neededHelpers);
    while (helperThreads_.size() < neededHelpers) {
      helperThreads_.emplace_back([this, initialBatchId](std::stop_token) {
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
        std::uint64_t lastBatch = initialBatchId;
        for (;;) {
          QueryBatch* batch = nullptr;
          {
            std::unique_lock lock(helperMutex_);
            helperCv_.wait(lock, [&] {
              return helpersStop_ ||
                     (currentBatch_ != nullptr && currentBatchId_ != lastBatch);
            });
            if (helpersStop_) return;
            lastBatch = currentBatchId_;
            batch = currentBatch_;
          }
          RunPluginBatch(*batch);
          {
            std::lock_guard lock(helperMutex_);
            if (remainingHelpers_ > 0 && --remainingHelpers_ == 0) {
              helperDoneCv_.notify_one();
            }
          }
        }
      });
    }
  }

  void RunPluginBatch(QueryBatch& batch) {
    try {
      const auto& plugins = *batch.plugins;
      const auto& query = *batch.query;
      for (;;) {
        const size_t pluginIndex =
            batch.nextPlugin.fetch_add(1, std::memory_order_relaxed);
        if (pluginIndex >= plugins.size()) return;
        const auto& plugin = plugins[pluginIndex];
        if (batch.stopToken.stop_requested() ||
            stop_.load(std::memory_order_acquire) ||
            !plugin->available.load(std::memory_order_acquire)) {
          continue;
        }

        const auto response = Exchange(
            *plugin,
            BuildQueryRequestJson(plugin->manifest, dataDir_, query,
                                  kDefaultQueryLimit),
            std::chrono::milliseconds(250));
        if (!response) continue;

        auto parsed = ParseQueryResponse(*response, kDefaultQueryLimit);
        if (!parsed) {
          Log(plugin->manifest.id + L": invalid query response");
          continue;
        }
        std::lock_guard resultsLock(batch.resultsMutex);
        for (auto& item : parsed->items) {
          item.pluginId = plugin->manifest.id;
          item.pluginName = plugin->manifest.name;
          batch.results.push_back(std::move(item));
        }
      }
    } catch (...) {
      Log(L"plugin query worker failed; remaining plugins were skipped");
    }
  }

  void StartQueryWorkerLocked() {
    queryThread_ = std::jthread([this](std::stop_token stopToken) {
      SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
      constexpr auto kIdleTimeout = std::chrono::seconds(30);
      for (;;) {
        PendingQuery pending;
        bool reapDue = false;
        {
          std::unique_lock lock(queryMutex_);
          for (;;) {
            if (stop_.load(std::memory_order_acquire) || stopToken.stop_requested()) {
              lock.unlock();
              StopHelperThreads();
              lock.lock();
              queryWorkerActive_ = false;
              return;
            }
            if (pendingQuery_.has_value()) {
              pending = std::move(*pendingQuery_);
              pendingQuery_.reset();
              runningQuery_ = pending.query;
              runningGeneration_ = pending.generation;
              break;
            }
            const bool hostsRunning =
                runningHostCount_.load(std::memory_order_acquire) > 0;
            if (!hostsRunning) {
              const bool woke = queryCv_.wait_for(lock, kIdleTimeout, [&] {
                return pendingQuery_.has_value() ||
                       stop_.load(std::memory_order_acquire) ||
                       stopToken.stop_requested();
              });
              if (!woke && !pendingQuery_.has_value() &&
                  runningHostCount_.load(std::memory_order_acquire) == 0) {
                lock.unlock();
                StopHelperThreads();
                lock.lock();
                if (stop_.load(std::memory_order_acquire) ||
                    stopToken.stop_requested() ||
                    (!pendingQuery_.has_value() &&
                     runningHostCount_.load(std::memory_order_acquire) == 0)) {
                  queryWorkerActive_ = false;
                  return;
                }
                continue;
              }
              continue;
            }

            if (interactive_.load(std::memory_order_acquire)) {
              queryCv_.wait_for(lock, kIdleTimeout, [&] {
                return pendingQuery_.has_value() ||
                       stop_.load(std::memory_order_acquire) ||
                       stopToken.stop_requested() ||
                       !interactive_.load(std::memory_order_acquire);
              });
              continue;
            }

            const ULONGLONG now = GetTickCount64();
            const ULONGLONG lastActivity = std::max(
                lastHostActivityTick_.load(std::memory_order_acquire),
                lastInteractiveEndTick_.load(std::memory_order_acquire));
            const ULONGLONG reapMs =
                static_cast<ULONGLONG>(kProcessIdleReapTimeout.count());
            if (now >= lastActivity && (now - lastActivity) >= reapMs) {
              reapDue = true;
              break;
            }
            const ULONGLONG waitMs =
                now >= lastActivity ? (reapMs - (now - lastActivity)) : reapMs;
            queryCv_.wait_for(lock, std::chrono::milliseconds(waitMs), [&] {
              return pendingQuery_.has_value() ||
                     stop_.load(std::memory_order_acquire) ||
                     stopToken.stop_requested() ||
                     interactive_.load(std::memory_order_acquire) ||
                     runningHostCount_.load(std::memory_order_acquire) == 0;
            });
          }
        }

        if (reapDue) {
          StopHelperThreads();
          ReapIdle(kProcessIdleReapTimeout);
          std::unique_lock lock(queryMutex_);
          if (stop_.load(std::memory_order_acquire) ||
              stopToken.stop_requested() ||
              (!pendingQuery_.has_value() &&
               runningHostCount_.load(std::memory_order_acquire) == 0)) {
            queryWorkerActive_ = false;
            return;
          }
          continue;
        }

        // Plugin hosts are deliberately idle while the user is typing.  The
        // normal search path remains responsive; extension results arrive
        // after a short quiet period and are discarded if they are stale or
        // canceled before querying.
        bool staleOrCanceled = false;
        if (interactive_.load(std::memory_order_acquire)) {
          std::unique_lock lock(queryMutex_);
          for (;;) {
            if (stop_.load(std::memory_order_acquire) ||
                stopToken.stop_requested() || pendingQuery_.has_value() ||
                runningGeneration_ != latestRequestedGeneration_) {
              staleOrCanceled = true;
              break;
            }
            const ULONGLONG lastTick =
                lastQueryRequestTick_.load(std::memory_order_acquire);
            const ULONGLONG now = GetTickCount64();
            if (now >= lastTick && (now - lastTick) >= kInteractiveQueryIdleMs) {
              break;
            }
            const ULONGLONG waitMs =
                now >= lastTick ? (kInteractiveQueryIdleMs - (now - lastTick))
                                : kInteractiveQueryIdleMs;
            queryCv_.wait_for(lock, std::chrono::milliseconds(waitMs), [&] {
              return stop_.load(std::memory_order_acquire) ||
                     stopToken.stop_requested() || pendingQuery_.has_value() ||
                     runningGeneration_ != latestRequestedGeneration_;
            });
          }
          if (staleOrCanceled) {
            if (runningQuery_ == pending.query) runningQuery_.clear();
            continue;
          }
        } else {
          std::lock_guard lock(queryMutex_);
          if (stop_.load(std::memory_order_acquire) ||
              stopToken.stop_requested() || pendingQuery_.has_value() ||
              runningGeneration_ != latestRequestedGeneration_) {
            if (runningQuery_ == pending.query) runningQuery_.clear();
            continue;
          }
        }

        std::uint64_t queryReloadGen = 0;
        {
          std::lock_guard cacheLock(cacheMutex_);
          queryReloadGen = reloadGeneration_;
        }

        std::vector<QueryResultItem> results;
        try {
          results = QueryPlugins(pending.query, stopToken);
        } catch (...) {
          Log(L"plugin query coordinator failed; the launcher kept running");
        }
        bool cached = false;
        {
          std::lock_guard cacheLock(cacheMutex_);
          if (reloadGeneration_ == queryReloadGen &&
              !stop_.load(std::memory_order_acquire)) {
            if (cache_.size() > 32) cache_.clear();
            cache_[pending.query] = std::move(results);
            cached = true;
          }
        }

        bool newest = false;
        {
          std::lock_guard queryLock(queryMutex_);
          newest = cached && runningQuery_ == pending.query &&
                   runningGeneration_ == latestRequestedGeneration_;
          if (runningQuery_ == pending.query) runningQuery_.clear();
        }
        if (newest && notifyHwnd_) PostMessageW(notifyHwnd_, notifyMessage_, 0, 0);
      }
    });
    queryWorkerActive_ = true;
  }

  std::vector<QueryResultItem> QueryPlugins(const std::wstring& query, std::stop_token stopToken) {
    std::vector<std::shared_ptr<Plugin>> plugins;
    {
      std::lock_guard pluginsLock(pluginsMutex_);
      plugins = plugins_;
    }
    if (plugins.empty()) return {};

    const size_t workerCount = std::min(
        queryConcurrencyLimit_.load(std::memory_order_acquire),
        plugins.size());
    QueryBatch batch;
    batch.plugins = &plugins;
    batch.query = &query;
    batch.stopToken = stopToken;

    if (workerCount <= 1) {
      RunPluginBatch(batch);
    } else {
      EnsureHelperThreads(workerCount - 1);
      {
        std::lock_guard lock(helperMutex_);
        currentBatch_ = &batch;
        ++currentBatchId_;
        remainingHelpers_ = helperThreads_.size();
      }
      helperCv_.notify_all();
      RunPluginBatch(batch);
      {
        std::unique_lock lock(helperMutex_);
        helperDoneCv_.wait(lock, [&] { return remainingHelpers_ == 0; });
        currentBatch_ = nullptr;
      }
    }

    std::sort(batch.results.begin(), batch.results.end(),
              [](const QueryResultItem& a, const QueryResultItem& b) {
                if (a.score != b.score) return a.score > b.score;
                return a.title < b.title;
              });
    return std::move(batch.results);
  }

  // Creates an overlapped named pipe for the parent end and a synchronous
  // inheritable client handle for the plugin host child process.
  static bool CreateOverlappedPipePair(bool parentWrites, HANDLE& parentHandle,
                                       HANDLE& childHandle) {
    static std::atomic<std::uint64_t> counter{0};
    const std::uint64_t id = counter.fetch_add(1, std::memory_order_relaxed);
    const std::wstring pipeName =
        L"\\\\.\\pipe\\FeatherCastPluginHost." +
        std::to_wstring(GetCurrentProcessId()) + L"." + std::to_wstring(id) +
        (parentWrites ? L".in" : L".out");

    const DWORD openMode =
        (parentWrites ? PIPE_ACCESS_OUTBOUND : PIPE_ACCESS_INBOUND) |
        FILE_FLAG_OVERLAPPED | FILE_FLAG_FIRST_PIPE_INSTANCE;
    HANDLE server = CreateNamedPipeW(
        pipeName.c_str(), openMode,
        PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT |
            PIPE_REJECT_REMOTE_CLIENTS,
        1, 65536, 65536, 0, nullptr);
    if (server == INVALID_HANDLE_VALUE) return false;

    HANDLE connectEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!connectEvent) {
      CloseHandle(server);
      return false;
    }
    OVERLAPPED connectOv{};
    connectOv.hEvent = connectEvent;
    const BOOL connected = ConnectNamedPipe(server, &connectOv);
    const DWORD connectErr = connected ? ERROR_SUCCESS : GetLastError();
    if (!connected && connectErr != ERROR_IO_PENDING &&
        connectErr != ERROR_PIPE_CONNECTED) {
      CloseHandle(connectEvent);
      CloseHandle(server);
      return false;
    }

    SECURITY_ATTRIBUTES inheritable{sizeof(SECURITY_ATTRIBUTES), nullptr, TRUE};
    const DWORD clientAccess = parentWrites ? GENERIC_READ : GENERIC_WRITE;
    HANDLE client = CreateFileW(pipeName.c_str(), clientAccess, 0, &inheritable,
                                OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (client == INVALID_HANDLE_VALUE) {
      if (!connected && connectErr == ERROR_IO_PENDING) {
        CancelIoEx(server, &connectOv);
        DWORD ignored = 0;
        GetOverlappedResult(server, &connectOv, &ignored, TRUE);
      }
      CloseHandle(connectEvent);
      CloseHandle(server);
      return false;
    }

    if (!connected && connectErr == ERROR_IO_PENDING) {
      DWORD ignored = 0;
      if (!GetOverlappedResult(server, &connectOv, &ignored, TRUE)) {
        CloseHandle(client);
        CloseHandle(connectEvent);
        CloseHandle(server);
        return false;
      }
    }
    CloseHandle(connectEvent);
    parentHandle = server;
    childHandle = client;
    return true;
  }

  bool EnsureProcess(Plugin& plugin) {
    if (!plugin.available.load(std::memory_order_acquire)) return false;
    if (plugin.cancel && plugin.cancel->Canceled()) return false;
    if (ProcessRunning(plugin.process)) return true;

    StopProcess(plugin);

    const auto hostPath = exeDir_ / L"FeatherCastPluginHost.exe";
    SECURITY_ATTRIBUTES inheritable{sizeof(SECURITY_ATTRIBUTES), nullptr, TRUE};
    HANDLE childStdinRead = nullptr;
    HANDLE parentStdinWrite = nullptr;
    HANDLE parentStdoutRead = nullptr;
    HANDLE childStdoutWrite = nullptr;
    HANDLE childStderr = nullptr;

    if (!CreateOverlappedPipePair(true, parentStdinWrite, childStdinRead) ||
        !CreateOverlappedPipePair(false, parentStdoutRead, childStdoutWrite)) {
      CloseHandleIfSet(childStdinRead);
      CloseHandleIfSet(parentStdinWrite);
      CloseHandleIfSet(parentStdoutRead);
      CloseHandleIfSet(childStdoutWrite);
      MarkUnavailable(plugin, L"failed to create plugin host pipes");
      return false;
    }

    HANDLE ioEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!ioEvent) {
      CloseHandleIfSet(childStdinRead);
      CloseHandleIfSet(parentStdinWrite);
      CloseHandleIfSet(parentStdoutRead);
      CloseHandleIfSet(childStdoutWrite);
      MarkUnavailable(plugin, L"failed to create plugin host I/O event");
      return false;
    }

    // CreateFileW reports failure as INVALID_HANDLE_VALUE, not null. Without
    // NUL the host simply gets no stderr; it must never share the protocol
    // pipe, where diagnostics would corrupt the response stream.
    childStderr = CreateFileW(L"NUL", GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, &inheritable,
                              OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (childStderr == INVALID_HANDLE_VALUE) childStderr = nullptr;

    STARTUPINFOEXW startup{};
    startup.StartupInfo.cb = sizeof(startup);
    startup.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
    startup.StartupInfo.hStdInput = childStdinRead;
    startup.StartupInfo.hStdOutput = childStdoutWrite;
    startup.StartupInfo.hStdError = childStderr;

    SIZE_T attributesSize = 0;
    InitializeProcThreadAttributeList(nullptr, 1, 0, &attributesSize);
    std::vector<BYTE> attributesBuffer(attributesSize);
    startup.lpAttributeList =
        attributesSize > 0
            ? reinterpret_cast<PPROC_THREAD_ATTRIBUTE_LIST>(attributesBuffer.data())
            : nullptr;
    HANDLE inheritedHandles[] = {
      childStdinRead,
      childStdoutWrite,
      childStderr,
    };
    const size_t inheritedCount = childStderr ? 3 : 2;
    const bool attrInitialized =
        startup.lpAttributeList != nullptr &&
        InitializeProcThreadAttributeList(startup.lpAttributeList, 1, 0, &attributesSize) != FALSE;
    if (!attrInitialized ||
        !UpdateProcThreadAttribute(startup.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST,
                                   inheritedHandles, inheritedCount * sizeof(HANDLE), nullptr,
                                   nullptr)) {
      if (attrInitialized) DeleteProcThreadAttributeList(startup.lpAttributeList);
      CloseHandleIfSet(ioEvent);
      CloseHandleIfSet(childStdinRead);
      CloseHandleIfSet(parentStdinWrite);
      CloseHandleIfSet(parentStdoutRead);
      CloseHandleIfSet(childStdoutWrite);
      CloseHandleIfSet(childStderr);
      MarkUnavailable(plugin, L"failed to restrict plugin host handle inheritance");
      return false;
    }

    PROCESS_INFORMATION process{};
    std::wstring command = QuoteCommandArg(hostPath) + L" " + QuoteCommandArg(plugin.manifest.dllPath);
    const BOOL created = CreateProcessW(hostPath.c_str(), command.data(), nullptr, nullptr, TRUE,
                                        CREATE_NO_WINDOW | CREATE_SUSPENDED |
                                            EXTENDED_STARTUPINFO_PRESENT,
                                        nullptr, nullptr,
                                        &startup.StartupInfo, &process);
    DeleteProcThreadAttributeList(startup.lpAttributeList);

    CloseHandleIfSet(childStdinRead);
    CloseHandleIfSet(childStdoutWrite);
    CloseHandleIfSet(childStderr);

    if (!created) {
      CloseHandleIfSet(ioEvent);
      CloseHandleIfSet(parentStdinWrite);
      CloseHandleIfSet(parentStdoutRead);
      MarkUnavailable(plugin, L"failed to start FeatherCastPluginHost.exe");
      return false;
    }

    HANDLE job = CreateJobObjectW(nullptr, nullptr);
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
    limits.BasicLimitInformation.LimitFlags =
        JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE | JOB_OBJECT_LIMIT_ACTIVE_PROCESS |
        JOB_OBJECT_LIMIT_PROCESS_MEMORY;
    limits.BasicLimitInformation.ActiveProcessLimit = 1;
    limits.ProcessMemoryLimit = 256ull * 1024ull * 1024ull;
    if (!job ||
        !SetInformationJobObject(job, JobObjectExtendedLimitInformation, &limits,
                                 sizeof(limits)) ||
        !AssignProcessToJobObject(job, process.hProcess)) {
      if (job) CloseHandle(job);
      TerminateProcess(process.hProcess, 0);
      CloseHandleIfSet(process.hThread);
      CloseHandleIfSet(process.hProcess);
      CloseHandleIfSet(ioEvent);
      CloseHandleIfSet(parentStdinWrite);
      CloseHandleIfSet(parentStdoutRead);
      MarkUnavailable(plugin, L"failed to apply plugin host resource limits");
      return false;
    }
    if (ResumeThread(process.hThread) == static_cast<DWORD>(-1)) {
      CloseHandle(job);
      TerminateProcess(process.hProcess, 0);
      CloseHandleIfSet(process.hThread);
      CloseHandleIfSet(process.hProcess);
      CloseHandleIfSet(ioEvent);
      CloseHandleIfSet(parentStdinWrite);
      CloseHandleIfSet(parentStdoutRead);
      MarkUnavailable(plugin, L"failed to start constrained plugin host");
      return false;
    }
    CloseHandleIfSet(process.hThread);
    plugin.job = job;
    plugin.process = process.hProcess;
    plugin.stdinWrite = parentStdinWrite;
    plugin.stdoutRead = parentStdoutRead;
    plugin.ioEvent = ioEvent;
    plugin.processCounted = true;
    runningHostCount_.fetch_add(1, std::memory_order_acq_rel);
    const ULONGLONG now = GetTickCount64();
    plugin.lastActivityTick.store(now, std::memory_order_release);
    lastHostActivityTick_.store(now, std::memory_order_release);
    return WaitForReady(plugin);
  }

  enum class IoStatus { Ok, Exited, Failed, TimedOut, Canceled };
  enum class ReadResult { Line, Exited, Failed, TimedOut, TooLarge, Unframed, Canceled };

  static const wchar_t* ReadFailureReason(ReadResult result) {
    switch (result) {
      case ReadResult::Exited: return L"plugin host exited unexpectedly";
      case ReadResult::TimedOut: return L"plugin host timed out";
      case ReadResult::TooLarge: return L"plugin host response exceeded 1 MiB";
      case ReadResult::Unframed: return L"plugin host wrote unexpected output";
      case ReadResult::Canceled: return L"plugin host request canceled";
      case ReadResult::Line:
      case ReadResult::Failed: break;
    }
    return L"plugin host read failed";
  }

  static IoStatus WriteAll(Plugin& plugin, const std::string& data,
                           std::chrono::steady_clock::time_point deadline) {
    HANDLE cancelHandle = plugin.cancel ? plugin.cancel->event : nullptr;
    size_t offset = 0;
    while (offset < data.size()) {
      if (cancelHandle && WaitForSingleObject(cancelHandle, 0) == WAIT_OBJECT_0) {
        return IoStatus::Canceled;
      }
      ResetEvent(plugin.ioEvent);
      OVERLAPPED ov{};
      ov.hEvent = plugin.ioEvent;
      const DWORD chunk = static_cast<DWORD>(
          std::min<size_t>(data.size() - offset, 64u * 1024u));
      DWORD written = 0;
      const BOOL ok = WriteFile(plugin.stdinWrite, data.data() + offset, chunk,
                                nullptr, &ov);
      if (ok) {
        if (!GetOverlappedResult(plugin.stdinWrite, &ov, &written, TRUE)) {
          const DWORD err = GetLastError();
          return (err == ERROR_BROKEN_PIPE || err == ERROR_NO_DATA)
                     ? IoStatus::Exited
                     : IoStatus::Failed;
        }
      } else {
        const DWORD err = GetLastError();
        if (err == ERROR_BROKEN_PIPE || err == ERROR_NO_DATA) {
          return IoStatus::Exited;
        }
        if (err != ERROR_IO_PENDING) return IoStatus::Failed;

        const auto now = std::chrono::steady_clock::now();
        if (now >= deadline) {
          CancelIoEx(plugin.stdinWrite, &ov);
          GetOverlappedResult(plugin.stdinWrite, &ov, &written, TRUE);
          return IoStatus::TimedOut;
        }
        const auto remainingMs =
            std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now)
                .count();
        const DWORD waitMs = static_cast<DWORD>(std::min<long long>(
            std::max<long long>(1, remainingMs),
            static_cast<long long>(INFINITE - 1)));
        HANDLE waits[2] = {plugin.ioEvent, cancelHandle};
        const DWORD waitCount = cancelHandle ? 2u : 1u;
        const DWORD waited = WaitForMultipleObjects(waitCount, waits, FALSE, waitMs);
        if (waited == WAIT_OBJECT_0) {
          if (!GetOverlappedResult(plugin.stdinWrite, &ov, &written, TRUE)) {
            const DWORD ovErr = GetLastError();
            return (ovErr == ERROR_BROKEN_PIPE || ovErr == ERROR_NO_DATA)
                       ? IoStatus::Exited
                       : IoStatus::Failed;
          }
        } else {
          CancelIoEx(plugin.stdinWrite, &ov);
          DWORD completed = 0;
          const bool finished =
              GetOverlappedResult(plugin.stdinWrite, &ov, &completed, TRUE) != FALSE;
          if (waited == WAIT_OBJECT_0 + 1) return IoStatus::Canceled;
          if (finished && completed > 0) {
            written = completed;
          } else {
            const DWORD ovErr = finished ? ERROR_SUCCESS : GetLastError();
            if (!finished &&
                (ovErr == ERROR_BROKEN_PIPE || ovErr == ERROR_NO_DATA)) {
              return IoStatus::Exited;
            }
            return IoStatus::TimedOut;
          }
        }
      }
      if (written == 0) return IoStatus::Failed;
      offset += written;
    }
    return IoStatus::Ok;
  }

  // Reads exactly one protocol line using overlapped I/O (zero busy-polling)
  // and incremental newline scanning (O(N)). The host answers each request
  // with one line, so bytes after the line terminator mean the stream is out
  // of sync.
  static ReadResult ReadLine(Plugin& plugin, std::chrono::steady_clock::time_point deadline,
                             std::string& line) {
    HANDLE cancelHandle = plugin.cancel ? plugin.cancel->event : nullptr;
    std::string buffer;
    size_t scanned = 0;
    char chunk[16384];
    for (;;) {
      if (cancelHandle && WaitForSingleObject(cancelHandle, 0) == WAIT_OBJECT_0) {
        return ReadResult::Canceled;
      }
      ResetEvent(plugin.ioEvent);
      OVERLAPPED ov{};
      ov.hEvent = plugin.ioEvent;
      DWORD read = 0;
      const BOOL ok = ReadFile(plugin.stdoutRead, chunk,
                               static_cast<DWORD>(sizeof(chunk)), nullptr, &ov);
      if (ok) {
        if (!GetOverlappedResult(plugin.stdoutRead, &ov, &read, TRUE)) {
          const DWORD err = GetLastError();
          return (err == ERROR_BROKEN_PIPE || err == ERROR_HANDLE_EOF)
                     ? ReadResult::Exited
                     : ReadResult::Failed;
        }
      } else {
        const DWORD err = GetLastError();
        if (err == ERROR_BROKEN_PIPE || err == ERROR_HANDLE_EOF) {
          return ReadResult::Exited;
        }
        if (err != ERROR_IO_PENDING) return ReadResult::Failed;

        const auto now = std::chrono::steady_clock::now();
        if (now >= deadline) {
          CancelIoEx(plugin.stdoutRead, &ov);
          GetOverlappedResult(plugin.stdoutRead, &ov, &read, TRUE);
          return ReadResult::TimedOut;
        }
        const auto remainingMs =
            std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now)
                .count();
        const DWORD waitMs = static_cast<DWORD>(std::min<long long>(
            std::max<long long>(1, remainingMs),
            static_cast<long long>(INFINITE - 1)));
        HANDLE waits[2] = {plugin.ioEvent, cancelHandle};
        const DWORD waitCount = cancelHandle ? 2u : 1u;
        const DWORD waited = WaitForMultipleObjects(waitCount, waits, FALSE, waitMs);
        if (waited == WAIT_OBJECT_0) {
          if (!GetOverlappedResult(plugin.stdoutRead, &ov, &read, TRUE)) {
            const DWORD ovErr = GetLastError();
            return (ovErr == ERROR_BROKEN_PIPE || ovErr == ERROR_HANDLE_EOF)
                       ? ReadResult::Exited
                       : ReadResult::Failed;
          }
        } else {
          CancelIoEx(plugin.stdoutRead, &ov);
          DWORD completed = 0;
          const bool finished =
              GetOverlappedResult(plugin.stdoutRead, &ov, &completed, TRUE) != FALSE;
          if (waited == WAIT_OBJECT_0 + 1) return ReadResult::Canceled;
          if (finished && completed > 0) {
            read = completed;
          } else {
            const DWORD ovErr = finished ? ERROR_SUCCESS : GetLastError();
            if (!finished &&
                (ovErr == ERROR_BROKEN_PIPE || ovErr == ERROR_HANDLE_EOF)) {
              return ReadResult::Exited;
            }
            return ReadResult::TimedOut;
          }
        }
      }

      if (read == 0) {
        if (!ProcessRunning(plugin.process)) return ReadResult::Exited;
        if (std::chrono::steady_clock::now() >= deadline) return ReadResult::TimedOut;
        continue;
      }

      buffer.append(chunk, chunk + read);
      if (const size_t newline = buffer.find('\n', scanned);
          newline != std::string::npos) {
        if (newline + 1 != buffer.size()) return ReadResult::Unframed;
        if (newline > kMaxResponseBytes) return ReadResult::TooLarge;
        buffer.resize(newline);
        if (!buffer.empty() && buffer.back() == '\r') buffer.pop_back();
        line = std::move(buffer);
        return ReadResult::Line;
      }
      scanned = buffer.size();
      if (buffer.size() > kMaxResponseBytes) return ReadResult::TooLarge;
    }
  }

  // Waits for the host's ready line. Startup failures are reported from the
  // host's exit code: a DLL without the extension API or with an unsupported
  // version can never work, so it is disabled right away instead of being
  // retried until the strike limit.
  bool WaitForReady(Plugin& plugin) {
    std::string line;
    const ReadResult result =
        ReadLine(plugin, std::chrono::steady_clock::now() + kHostStartupTimeout, line);
    if (result == ReadResult::Line) {
      if (IsHostReadyJson(line)) return true;
      RecordRequestFailure(plugin, L"plugin host sent an invalid ready line");
      return false;
    }
    if (result == ReadResult::Canceled) {
      StopProcess(plugin);
      return false;
    }
    if (result == ReadResult::TimedOut) {
      RecordRequestFailure(plugin, L"plugin host did not become ready");
      return false;
    }
    if (result != ReadResult::Exited) {
      RecordRequestFailure(plugin, ReadFailureReason(result));
      return false;
    }

    DWORD exitCode = STILL_ACTIVE;
    WaitForSingleObject(plugin.process, 1000);
    if (!GetExitCodeProcess(plugin.process, &exitCode)) exitCode = STILL_ACTIVE;
    switch (exitCode) {
      case kHostExitMissingExports:
        MarkUnavailable(plugin, L"plugin DLL does not export the FeatherCast extension API");
        return false;
      case kHostExitUnsupportedApi:
        MarkUnavailable(plugin, L"plugin uses an unsupported extension API version");
        return false;
      case kHostExitLoadFailed:
        RecordRequestFailure(plugin, L"plugin DLL could not be loaded");
        return false;
      default:
        RecordRequestFailure(plugin, L"plugin host exited during startup (code " +
                                         std::to_wstring(exitCode) + L")");
        return false;
    }
  }

  // Sends one request and returns the parsed response document. A line that is
  // not valid JSON means the stream can no longer be trusted, so the host is
  // restarted and the failure counts as a strike; later responses are never
  // read from a desynchronized pipe.
  std::optional<json::Value> Exchange(Plugin& plugin, const std::string& request,
                                      std::chrono::milliseconds timeout) {
    std::lock_guard ioLock(plugin.ioMutex);
    if (!EnsureProcess(plugin)) return std::nullopt;

    DWORD stale = 0;
    if (PeekNamedPipe(plugin.stdoutRead, nullptr, 0, nullptr, &stale, nullptr) && stale > 0) {
      RecordRequestFailure(plugin, ReadFailureReason(ReadResult::Unframed));
      return std::nullopt;
    }

    const auto deadline = std::chrono::steady_clock::now() + timeout;
    const std::string line = request + "\n";
    const IoStatus writeStatus = WriteAll(plugin, line, deadline);
    if (writeStatus != IoStatus::Ok) {
      if (writeStatus == IoStatus::Canceled) {
        StopProcess(plugin);
      } else if (writeStatus == IoStatus::TimedOut) {
        RecordRequestFailure(plugin, L"plugin host timed out");
      } else if (writeStatus == IoStatus::Exited) {
        RecordRequestFailure(plugin, L"plugin host exited unexpectedly");
      } else {
        RecordRequestFailure(plugin, L"plugin host write failed");
      }
      return std::nullopt;
    }

    std::string response;
    const ReadResult result = ReadLine(plugin, deadline, response);
    if (result != ReadResult::Line) {
      if (result == ReadResult::Canceled) {
        StopProcess(plugin);
      } else {
        RecordRequestFailure(plugin, ReadFailureReason(result));
      }
      return std::nullopt;
    }
    auto document = json::Parse(response);
    if (!document) {
      RecordRequestFailure(plugin, L"plugin host returned invalid JSON");
      return std::nullopt;
    }
    const ULONGLONG now = GetTickCount64();
    plugin.lastActivityTick.store(now, std::memory_order_release);
    lastHostActivityTick_.store(now, std::memory_order_release);
    RecordRequestSuccess(plugin);
    return document;
  }

  void RecordRequestSuccess(Plugin& plugin) {
    plugin.failureStrikes.store(0);
    std::lock_guard healthLock(plugin.healthMutex);
    plugin.lastError.clear();
  }

  void RecordRequestFailure(Plugin& plugin, const std::wstring& reason) {
    const int strikes = plugin.failureStrikes.fetch_add(1) + 1;
    {
      std::lock_guard healthLock(plugin.healthMutex);
      plugin.lastError = reason;
    }
    Log(plugin.manifest.id + L": " + reason + L" (strike " +
        std::to_wstring(strikes) + L"/3)");
    StopProcess(plugin);
    if (strikes >= 3) {
      plugin.available.store(false);
      Log(plugin.manifest.id + L": disabled after repeated plugin host failures");
    }
  }

  void MarkUnavailable(Plugin& plugin, const std::wstring& reason) {
    Log(plugin.manifest.id + L": " + reason);
    plugin.available.store(false);
    plugin.failureStrikes.store(3);
    {
      std::lock_guard healthLock(plugin.healthMutex);
      plugin.lastError = reason;
    }
    StopProcess(plugin);
  }

  void StopProcess(Plugin& plugin) {
    CloseHandleIfSet(plugin.stdinWrite);
    CloseHandleIfSet(plugin.stdoutRead);
    CloseHandleIfSet(plugin.ioEvent);
    if (plugin.process) {
      if (WaitForSingleObject(plugin.process, 0) == WAIT_TIMEOUT) {
        TerminateProcess(plugin.process, 0);
      }
      CloseHandleIfSet(plugin.process);
    }
    CloseHandleIfSet(plugin.job);
    if (plugin.processCounted) {
      plugin.processCounted = false;
      runningHostCount_.fetch_sub(1, std::memory_order_acq_rel);
    }
  }

  void Log(const std::wstring& message) const {
    if (dataDir_.empty()) return;
    std::lock_guard lock(logMutex_);
    std::error_code ec;
    std::filesystem::create_directories(dataDir_, ec);
    std::ofstream file(dataDir_ / L"extension-log.txt", std::ios::binary | std::ios::app);
    if (!file) return;
    const auto now = static_cast<long long>(std::time(nullptr));
    file << now << " " << WideToUtf8(message) << "\n";
  }

  std::filesystem::path dataDir_;
  std::filesystem::path exeDir_;
  HWND notifyHwnd_ = nullptr;
  UINT notifyMessage_ = 0;

  mutable std::mutex logMutex_;
  mutable std::mutex cacheMutex_;
  std::map<std::wstring, std::vector<QueryResultItem>> cache_;
  std::uint64_t reloadGeneration_ = 0;

  mutable std::mutex pluginsMutex_;
  std::vector<std::shared_ptr<Plugin>> plugins_;

  std::jthread queryThread_;
  std::mutex queryMutex_;
  std::condition_variable queryCv_;
  std::optional<PendingQuery> pendingQuery_;
  std::wstring runningQuery_;
  unsigned long long runningGeneration_ = 0;
  unsigned long long latestRequestedGeneration_ = 0;
  bool queryWorkerActive_ = false;
  bool queryWorkerRespawning_ = false;

  std::mutex helperMutex_;
  std::condition_variable helperCv_;
  std::condition_variable helperDoneCv_;
  std::vector<std::jthread> helperThreads_;
  QueryBatch* currentBatch_ = nullptr;
  std::uint64_t currentBatchId_ = 0;
  size_t remainingHelpers_ = 0;
  bool helpersStop_ = false;

  std::atomic<bool> hasPlugins_ = false;
  std::atomic<size_t> pluginCount_ = 0;
  std::atomic<size_t> runningHostCount_ = 0;
  std::atomic<bool> stop_ = false;
  std::atomic<bool> interactive_ = false;
  std::atomic<std::size_t> queryConcurrencyLimit_ = 2;
  std::atomic<ULONGLONG> lastQueryRequestTick_ = 0;
  std::atomic<ULONGLONG> lastHostActivityTick_ = 0;
  std::atomic<ULONGLONG> lastInteractiveEndTick_ = 0;
  static constexpr ULONGLONG kInteractiveQueryIdleMs = 90;
  static constexpr std::chrono::milliseconds kProcessIdleReapTimeout{150'000};
  // Budget for starting the host and loading the plugin DLL. Request timeouts
  // start only after the ready line, so a cold start does not eat into them.
  static constexpr std::chrono::milliseconds kHostStartupTimeout{2000};
};

}  // namespace feathercast::extensions
