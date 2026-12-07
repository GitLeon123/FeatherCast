#pragma once

#include "background_executor.hpp"

#include <condition_variable>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <exception>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <stop_token>
#include <stdexcept>
#include <string>
#include <thread>
#include <unordered_set>
#include <utility>
#include <vector>
#include <deque>
#include <cstdint>

struct IWICImagingFactory;

namespace feathercast::runtime {

// Returns a per-worker IWICImagingFactory when called on an IconResolver worker
// thread; owned by the worker and released cleanly before CoUninitialize().
::IWICImagingFactory* CurrentIconWorkerWicFactory() noexcept;

struct DecodedIcon {
  std::wstring key;
  std::uint32_t width = 0;
  std::uint32_t height = 0;
  std::uint32_t stride = 0;
  std::vector<std::uint8_t> pixels;
};

std::optional<DecodedIcon> DecodePngIcon(
    ::IWICImagingFactory* factory, const std::filesystem::path& path,
    const std::wstring& key);

// Decodes PNG/JPEG bytes held in memory, scaled down so neither edge exceeds
// maxEdge while keeping the aspect ratio.
std::optional<DecodedIcon> DecodeImageBytes(
    ::IWICImagingFactory* factory, const std::vector<std::uint8_t>& bytes,
    const std::wstring& key, std::uint32_t maxEdge);

template <typename Result>
class SingleOperationService {
 public:
  using Work = std::function<std::optional<Result>(std::stop_token)>;
  using Completed = std::function<void(Result)>;
  using Failed = std::function<void(std::exception_ptr)>;

  explicit SingleOperationService(Completed completed = {}, Failed failed = {})
      : completed_(std::move(completed)), failed_(std::move(failed)) {}

  ~SingleOperationService() { Stop(); }

  SingleOperationService(const SingleOperationService&) = delete;
  SingleOperationService& operator=(const SingleOperationService&) = delete;

  bool Run(Work work) {
    std::jthread finished;
    {
      std::lock_guard lock(mutex_);
      if (running_ || stopping_) return false;
      finished = std::move(worker_);
    }
    if (finished.joinable()) {
      if (finished.get_id() == std::this_thread::get_id()) {
        finished.detach();
      } else {
        finished.join();
      }
    }
    {
      std::lock_guard lock(mutex_);
      if (running_ || stopping_) return false;
      running_ = true;
      auto gate = exitGate_;
      {
        std::lock_guard gateLock(gate->mutex);
        ++gate->active;
      }
      try {
        worker_ = std::jthread(
            [this, gate, work = std::move(work)](std::stop_token token) mutable {
              const auto selfId = std::this_thread::get_id();
              {
                std::lock_guard gateLock(gate->mutex);
                gate->activeIds.push_back(selfId);
              }
              std::optional<Result> result;
              std::exception_ptr failure;
              try {
                result = work(token);
              } catch (...) {
                failure = std::current_exception();
              }
              std::jthread self;
              bool deliver = false;
              {
                std::lock_guard lock(mutex_);
                if (!stopping_ && worker_.get_id() == selfId) {
                  self = std::move(worker_);
                }
                deliver = !stopping_ && !token.stop_requested();
                running_ = false;
              }
              // Release the OS thread handle immediately upon completion so
              // completed one-shot tasks never leak thread handles at idle,
              // and so a re-entrant Run() from completed_/failed_ never
              // deadlocks trying to join itself.
              if (self.joinable()) self.detach();
              if (deliver) {
                try {
                  if (failure) {
                    if (failed_) failed_(failure);
                  } else if (result) {
                    if (completed_) completed_(std::move(*result));
                  }
                } catch (...) {
                }
              }
              {
                std::lock_guard gateLock(gate->mutex);
                auto it = std::find(gate->activeIds.begin(),
                                    gate->activeIds.end(), selfId);
                if (it != gate->activeIds.end()) gate->activeIds.erase(it);
                if (gate->active > 0) --gate->active;
              }
              gate->cv.notify_all();
            });
      } catch (...) {
        running_ = false;
        {
          std::lock_guard gateLock(gate->mutex);
          if (gate->active > 0) --gate->active;
        }
        gate->cv.notify_all();
        throw;
      }
    }
    return true;
  }

  void Cancel() {
    std::lock_guard lock(mutex_);
    if (worker_.joinable()) worker_.request_stop();
  }

  void Stop() {
    std::jthread worker;
    std::shared_ptr<ExitGate> gate;
    {
      std::lock_guard lock(mutex_);
      stopping_ = true;
      worker = std::move(worker_);
      gate = exitGate_;
    }
    const auto selfId = std::this_thread::get_id();
    if (worker.joinable()) {
      worker.request_stop();
      if (worker.get_id() == selfId) {
        worker.detach();
      } else {
        worker.join();
      }
    }
    if (gate) {
      std::unique_lock gateLock(gate->mutex);
      const bool onSelf =
          std::find(gate->activeIds.begin(), gate->activeIds.end(), selfId) !=
          gate->activeIds.end();
      const std::size_t target = onSelf ? 1 : 0;
      gate->cv.wait(gateLock, [&] { return gate->active <= target; });
    }
    running_ = false;
    std::lock_guard lock(mutex_);
    stopping_ = false;
  }

  [[nodiscard]] bool Running() const noexcept { return running_; }

 private:
  struct ExitGate {
    std::mutex mutex;
    std::condition_variable cv;
    std::vector<std::thread::id> activeIds;
    std::size_t active = 0;
  };

  Completed completed_;
  Failed failed_;
  mutable std::mutex mutex_;
  std::jthread worker_;
  std::shared_ptr<ExitGate> exitGate_ = std::make_shared<ExitGate>();
  std::atomic<bool> running_ = false;
  bool stopping_ = false;
};

template <typename Result>
using UpdateService = SingleOperationService<Result>;

template <typename Result>
using CurrencyService = SingleOperationService<Result>;

class LaunchService {
 public:
  using Task = background::Executor::Task;
  using ErrorHandler = background::Executor::ErrorHandler;

  void Start(std::size_t workers = 2, ErrorHandler errorHandler = {});
  void Stop();
  bool Submit(Task task);

 private:
  background::Executor executor_;
};

class IconResolver {
 public:
  using Resolve = std::function<std::optional<DecodedIcon>(
      const std::wstring&, std::stop_token)>;
  using Completed = std::function<void(DecodedIcon)>;
  using Failed = std::function<void(std::exception_ptr)>;

  explicit IconResolver(Completed completed = {}, Failed failed = {});
  ~IconResolver();

  IconResolver(const IconResolver&) = delete;
  IconResolver& operator=(const IconResolver&) = delete;

  void Start(std::size_t workers, Resolve resolve,
             std::chrono::milliseconds idleTimeout = std::chrono::seconds(30));
  void Stop();
  bool Queue(std::wstring key);
  void ClearPending();

 private:
  struct WorkerSlot {
    std::jthread thread;
    bool exited = false;
  };
  struct ExitGate {
    std::mutex mutex;
    std::condition_variable cv;
    std::size_t active = 0;
  };

  void WorkerLoop(std::stop_token stopToken, WorkerSlot* slot,
                  std::shared_ptr<ExitGate> gate);
  void ReapExitedLocked(std::vector<std::unique_ptr<WorkerSlot>>& out);

  Completed completed_;
  Failed failed_;
  Resolve resolve_;
  std::mutex mutex_;
  std::condition_variable cv_;
  std::unordered_set<std::wstring> pending_;
  std::deque<std::wstring> jobs_;
  std::vector<std::unique_ptr<WorkerSlot>> workers_;
  std::shared_ptr<ExitGate> exitGate_ = std::make_shared<ExitGate>();
  std::stop_source operationStop_;
  std::chrono::milliseconds idleTimeout_{std::chrono::seconds(30)};
  std::size_t maxWorkers_ = 0;
  std::size_t liveWorkers_ = 0;
  std::size_t idleWorkers_ = 0;
  bool started_ = false;
  bool stopping_ = false;
};

}  // namespace feathercast::runtime
