#include "discovery_service.hpp"

#include <windows.h>

#include <algorithm>
#include <chrono>
#include <utility>

namespace feathercast::discovery_runtime {
namespace {
constexpr auto kIdleWorkerTimeout = std::chrono::seconds(20);
}

DiscoveryService::DiscoveryService(ResultSink resultSink, ErrorSink errorSink,
                                   RetryPolicy retry)
    : resultSink_(std::move(resultSink)),
      errorSink_(std::move(errorSink)),
      retry_(retry) {}

DiscoveryService::~DiscoveryService() {
  Stop();
}

void DiscoveryService::Start(Worker worker,
                             std::chrono::milliseconds idleTimeout) {
  std::lock_guard lock(mutex_);
  if (started_) return;
  workerFunction_ = std::move(worker);
  idleTimeout_ =
      idleTimeout.count() > 0 ? idleTimeout : kIdleWorkerTimeout;
  stopping_ = false;
  started_ = static_cast<bool>(workerFunction_);
}

void DiscoveryService::Stop() {
  std::jthread toJoin;
  std::shared_ptr<ExitGate> gate;
  {
    std::lock_guard lock(mutex_);
    gate = exitGate_;
    if (started_ || worker_.joinable()) {
      stopping_ = true;
      started_ = false;
      pending_.reset();
      latestGeneration_.fetch_add(1, std::memory_order_acq_rel);
      toJoin = std::move(worker_);
      workerActive_ = false;
      if (toJoin.joinable()) toJoin.request_stop();
    }
  }
  cv_.notify_all();
  if (toJoin.joinable()) toJoin.join();
  if (gate) {
    std::unique_lock gateLock(gate->mutex);
    gate->cv.wait(gateLock, [&] { return gate->active == 0; });
  }
  std::lock_guard lock(mutex_);
  workerFunction_ = {};
  stopping_ = false;
}

bool DiscoveryService::Refresh(app::DiscoveryRequest request) {
  std::jthread retired;
  {
    std::lock_guard lock(mutex_);
    if (!started_ || stopping_ || !workerFunction_) return false;
    latestGeneration_.store(request.generation, std::memory_order_release);
    pending_ = std::move(request);
    if (!workerActive_) {
      retired = std::move(worker_);
      auto gate = exitGate_;
      {
        std::lock_guard gateLock(gate->mutex);
        ++gate->active;
      }
      workerActive_ = true;
      try {
        worker_ = std::jthread(
            [this, gate](std::stop_token token) { WorkerLoop(token, gate); });
      } catch (...) {
        workerActive_ = false;
        {
          std::lock_guard gateLock(gate->mutex);
          if (gate->active > 0) --gate->active;
        }
        gate->cv.notify_all();
        throw;
      }
    }
  }
  if (retired.joinable()) retired.join();
  cv_.notify_one();
  return true;
}

std::uint64_t DiscoveryService::Cancel() {
  std::uint64_t generation;
  {
    std::lock_guard lock(mutex_);
    generation = latestGeneration_.fetch_add(1, std::memory_order_acq_rel) + 1;
    pending_.reset();
  }
  cv_.notify_all();
  return generation;
}

bool DiscoveryService::IsCurrent(std::uint64_t generation) const {
  return latestGeneration_.load(std::memory_order_acquire) == generation;
}

void DiscoveryService::WorkerLoop(std::stop_token stopToken,
                                  std::shared_ptr<ExitGate> gate) {
  SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
  const auto releaseGate = [&gate]() {
    {
      std::lock_guard gateLock(gate->mutex);
      if (gate->active > 0) --gate->active;
    }
    gate->cv.notify_all();
  };
  std::uint64_t retryGeneration = 0;
  int failedAttempts = 0;
  for (;;) {
    app::DiscoveryRequest request;
    {
      std::unique_lock lock(mutex_);
      const bool woke = cv_.wait_for(lock, idleTimeout_, [&] {
        return pending_.has_value() || stopping_ ||
               stopToken.stop_requested();
      });
      if (stopping_ || stopToken.stop_requested()) {
        workerActive_ = false;
        lock.unlock();
        releaseGate();
        return;
      }
      if (!woke && !pending_.has_value()) {
        workerActive_ = false;
        std::jthread self = std::move(worker_);
        lock.unlock();
        if (self.joinable()) self.detach();
        releaseGate();
        return;
      }
      request = std::move(*pending_);
      pending_.reset();
    }
    if (retryGeneration != request.generation) {
      retryGeneration = request.generation;
      failedAttempts = 0;
    }
    std::optional<app::DiscoveryResult> result;
    try {
      result = workerFunction_(request, stopToken);
    } catch (...) {
      ++failedAttempts;
      if (!IsCurrent(request.generation)) continue;
      if (failedAttempts >= retry_.maxAttempts) {
        // Give up until the next explicit refresh instead of waking forever.
        if (errorSink_) {
          try { errorSink_(std::current_exception()); } catch (...) {}
        }
        continue;
      }
      // The shell may not be ready at login. Retry without requiring another
      // overlay open; a newer request, cancellation or shutdown interrupts us.
      auto retryDelay = retry_.firstDelay;
      for (int i = 1; i < failedAttempts && retryDelay < retry_.maxDelay; ++i) {
        retryDelay *= 2;
      }
      retryDelay = std::min(retryDelay, retry_.maxDelay);
      std::unique_lock lock(mutex_);
      cv_.wait_for(lock, retryDelay, [&] {
        return pending_.has_value() || stopping_ ||
               stopToken.stop_requested() || !IsCurrent(request.generation);
      });
      if (stopping_ || stopToken.stop_requested()) {
        workerActive_ = false;
        lock.unlock();
        releaseGate();
        return;
      }
      if (!pending_ && IsCurrent(request.generation)) {
        request.allowCache = false;
        pending_ = std::move(request);
      }
      continue;
    }
    if (!result || stopToken.stop_requested() ||
        !IsCurrent(request.generation)) {
      continue;
    }
    if (resultSink_) {
      try {
        resultSink_(std::move(*result));
      } catch (...) {
        if (errorSink_) {
          try { errorSink_(std::current_exception()); } catch (...) {}
        }
      }
    }
  }
}

}  // namespace feathercast::discovery_runtime
