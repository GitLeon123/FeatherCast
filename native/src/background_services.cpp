#include "background_services.hpp"

#include <objbase.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <algorithm>
#include <utility>

namespace feathercast::runtime {

namespace {

thread_local Microsoft::WRL::ComPtr<IWICImagingFactory>* g_iconWorkerWicFactory = nullptr;

}  // namespace

::IWICImagingFactory* CurrentIconWorkerWicFactory() noexcept {
  if (!g_iconWorkerWicFactory) return nullptr;
  if (!*g_iconWorkerWicFactory) {
    CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                     IID_PPV_ARGS(g_iconWorkerWicFactory->GetAddressOf()));
  }
  return g_iconWorkerWicFactory->Get();
}

std::optional<DecodedIcon> DecodePngIcon(
    IWICImagingFactory* factory, const std::filesystem::path& path,
    const std::wstring& key) {
  if (!factory) return std::nullopt;
  Microsoft::WRL::ComPtr<IWICBitmapDecoder> decoder;
  if (FAILED(factory->CreateDecoderFromFilename(
          path.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnLoad,
          decoder.GetAddressOf()))) {
    return std::nullopt;
  }
  Microsoft::WRL::ComPtr<IWICBitmapFrameDecode> frame;
  if (FAILED(decoder->GetFrame(0, frame.GetAddressOf()))) return std::nullopt;
  Microsoft::WRL::ComPtr<IWICFormatConverter> converter;
  if (FAILED(factory->CreateFormatConverter(converter.GetAddressOf())) ||
      FAILED(converter->Initialize(
          frame.Get(), GUID_WICPixelFormat32bppPBGRA,
          WICBitmapDitherTypeNone, nullptr, 0,
          WICBitmapPaletteTypeMedianCut))) {
    return std::nullopt;
  }
  UINT width = 0;
  UINT height = 0;
  if (FAILED(converter->GetSize(&width, &height)) || width == 0 ||
      height == 0 || width > 512 || height > 512) {
    return std::nullopt;
  }
  DecodedIcon icon;
  icon.key = key;
  icon.width = width;
  icon.height = height;
  icon.stride = width * 4u;
  icon.pixels.resize(static_cast<std::size_t>(icon.stride) * height);
  if (FAILED(converter->CopyPixels(
          nullptr, icon.stride, static_cast<UINT>(icon.pixels.size()),
          icon.pixels.data()))) {
    return std::nullopt;
  }
  return icon;
}

std::optional<DecodedIcon> DecodeImageBytes(
    IWICImagingFactory* factory, const std::vector<std::uint8_t>& bytes,
    const std::wstring& key, std::uint32_t maxEdge) {
  if (!factory || bytes.empty() || maxEdge == 0 ||
      bytes.size() > 64u * 1024u * 1024u) {
    return std::nullopt;
  }
  Microsoft::WRL::ComPtr<IWICStream> stream;
  if (FAILED(factory->CreateStream(stream.GetAddressOf())) ||
      FAILED(stream->InitializeFromMemory(
          const_cast<BYTE*>(bytes.data()), static_cast<DWORD>(bytes.size())))) {
    return std::nullopt;
  }
  Microsoft::WRL::ComPtr<IWICBitmapDecoder> decoder;
  Microsoft::WRL::ComPtr<IWICBitmapFrameDecode> frame;
  if (FAILED(factory->CreateDecoderFromStream(
          stream.Get(), nullptr, WICDecodeMetadataCacheOnLoad,
          decoder.GetAddressOf())) ||
      FAILED(decoder->GetFrame(0, frame.GetAddressOf()))) {
    return std::nullopt;
  }
  UINT sourceWidth = 0;
  UINT sourceHeight = 0;
  if (FAILED(frame->GetSize(&sourceWidth, &sourceHeight)) ||
      sourceWidth == 0 || sourceHeight == 0) {
    return std::nullopt;
  }
  Microsoft::WRL::ComPtr<IWICBitmapSource> source = frame;
  const double fit = std::min(
      1.0, static_cast<double>(maxEdge) /
               static_cast<double>(std::max(sourceWidth, sourceHeight)));
  if (fit < 1.0) {
    const UINT width = std::max(1u, static_cast<UINT>(sourceWidth * fit + 0.5));
    const UINT height = std::max(1u, static_cast<UINT>(sourceHeight * fit + 0.5));
    Microsoft::WRL::ComPtr<IWICBitmapScaler> scaler;
    if (FAILED(factory->CreateBitmapScaler(scaler.GetAddressOf())) ||
        FAILED(scaler->Initialize(frame.Get(), width, height,
                                  WICBitmapInterpolationModeFant))) {
      return std::nullopt;
    }
    source = scaler;
  }
  Microsoft::WRL::ComPtr<IWICFormatConverter> converter;
  if (FAILED(factory->CreateFormatConverter(converter.GetAddressOf())) ||
      FAILED(converter->Initialize(
          source.Get(), GUID_WICPixelFormat32bppPBGRA,
          WICBitmapDitherTypeNone, nullptr, 0,
          WICBitmapPaletteTypeMedianCut))) {
    return std::nullopt;
  }
  UINT width = 0;
  UINT height = 0;
  if (FAILED(converter->GetSize(&width, &height)) || width == 0 ||
      height == 0) {
    return std::nullopt;
  }
  DecodedIcon icon;
  icon.key = key;
  icon.width = width;
  icon.height = height;
  icon.stride = width * 4u;
  icon.pixels.resize(static_cast<std::size_t>(icon.stride) * height);
  if (FAILED(converter->CopyPixels(
          nullptr, icon.stride, static_cast<UINT>(icon.pixels.size()),
          icon.pixels.data()))) {
    return std::nullopt;
  }
  return icon;
}

void LaunchService::Start(std::size_t workers, ErrorHandler errorHandler) {
  executor_.Start(workers, std::move(errorHandler));
}

void LaunchService::Stop() {
  executor_.Shutdown();
}

bool LaunchService::Submit(Task task) {
  return executor_.Submit(std::move(task));
}

IconResolver::IconResolver(Completed completed, Failed failed)
    : completed_(std::move(completed)), failed_(std::move(failed)) {}

IconResolver::~IconResolver() {
  Stop();
}

void IconResolver::Start(std::size_t workers, Resolve resolve,
                         std::chrono::milliseconds idleTimeout) {
  std::lock_guard lock(mutex_);
  if (started_) return;
  stopping_ = false;
  started_ = true;
  operationStop_ = std::stop_source{};
  resolve_ = std::move(resolve);
  idleTimeout_ = idleTimeout.count() > 0 ? idleTimeout : std::chrono::seconds(30);
  maxWorkers_ = std::max<std::size_t>(1, workers);
  workers_.reserve(maxWorkers_);
}

void IconResolver::ReapExitedLocked(std::vector<std::unique_ptr<WorkerSlot>>& out) {
  auto it = workers_.begin();
  while (it != workers_.end()) {
    if ((*it)->exited) {
      out.push_back(std::move(*it));
      it = workers_.erase(it);
    } else {
      ++it;
    }
  }
}

void IconResolver::Stop() {
  std::vector<std::unique_ptr<WorkerSlot>> workers;
  std::shared_ptr<ExitGate> gate;
  {
    std::lock_guard lock(mutex_);
    if (!started_ && workers_.empty()) {
      gate = exitGate_;
    } else {
      stopping_ = true;
      started_ = false;
      operationStop_.request_stop();
      jobs_.clear();
      pending_.clear();
      for (auto& slot : workers_) {
        if (slot && slot->thread.joinable()) slot->thread.request_stop();
      }
      workers.swap(workers_);
      gate = exitGate_;
    }
  }
  cv_.notify_all();
  for (auto& slot : workers) {
    if (slot && slot->thread.joinable()) slot->thread.join();
  }
  if (gate) {
    std::unique_lock gateLock(gate->mutex);
    gate->cv.wait(gateLock, [&] { return gate->active == 0; });
  }
  std::lock_guard lock(mutex_);
  resolve_ = {};
  maxWorkers_ = 0;
  liveWorkers_ = 0;
  idleWorkers_ = 0;
  stopping_ = false;
}

bool IconResolver::Queue(std::wstring key) {
  if (key.empty()) return false;
  std::vector<std::unique_ptr<WorkerSlot>> exited;
  bool notify = false;
  {
    std::lock_guard lock(mutex_);
    if (stopping_ || !started_ || !resolve_) return false;
    ReapExitedLocked(exited);
    if (!pending_.insert(key).second) {
      // Key already queued.
    } else {
      jobs_.push_back(std::move(key));
      if (idleWorkers_ == 0 && liveWorkers_ < maxWorkers_) {
        auto slot = std::make_unique<WorkerSlot>();
        WorkerSlot* slotPtr = slot.get();
        auto gate = exitGate_;
        {
          std::lock_guard gateLock(gate->mutex);
          ++gate->active;
        }
        ++liveWorkers_;
        try {
          slot->thread = std::jthread(
              [this, slotPtr, gate](std::stop_token token) {
                WorkerLoop(token, slotPtr, gate);
              });
        } catch (...) {
          if (liveWorkers_ > 0) --liveWorkers_;
          {
            std::lock_guard gateLock(gate->mutex);
            if (gate->active > 0) --gate->active;
          }
          gate->cv.notify_all();
          throw;
        }
        workers_.push_back(std::move(slot));
      } else {
        notify = true;
      }
    }
  }
  if (notify) cv_.notify_one();
  for (auto& slot : exited) {
    if (slot && slot->thread.joinable()) slot->thread.join();
  }
  return true;
}

void IconResolver::ClearPending() {
  std::lock_guard lock(mutex_);
  operationStop_.request_stop();
  operationStop_ = std::stop_source{};
  jobs_.clear();
  pending_.clear();
}

void IconResolver::WorkerLoop(std::stop_token stopToken, WorkerSlot* slot,
                              std::shared_ptr<ExitGate> gate) {
  SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
  const auto finishAndDetach = [this, slot, &gate]() {
    std::jthread self;
    {
      std::lock_guard lock(mutex_);
      if (!stopping_) {
        auto it = std::find_if(
            workers_.begin(), workers_.end(),
            [slot](const auto& item) { return item.get() == slot; });
        if (it != workers_.end()) {
          self = std::move((*it)->thread);
          workers_.erase(it);
        }
      } else {
        slot->exited = true;
      }
    }
    // Never touch `this` after unlocking `mutex_`.
    if (self.joinable()) self.detach();
    {
      std::lock_guard gateLock(gate->mutex);
      if (gate->active > 0) --gate->active;
    }
    gate->cv.notify_all();
  };

  const HRESULT coResult = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
  if (FAILED(coResult)) {
    if (failed_) {
      try {
        failed_(std::make_exception_ptr(
            std::runtime_error("icon worker COM initialization failed")));
      } catch (...) {}
    }
    {
      std::lock_guard lock(mutex_);
      if (liveWorkers_ > 0) --liveWorkers_;
    }
    finishAndDetach();
    return;
  }
  Microsoft::WRL::ComPtr<IWICImagingFactory> wicFactory;
  g_iconWorkerWicFactory = &wicFactory;
  std::chrono::milliseconds idleTimeout{std::chrono::seconds(30)};
  {
    std::lock_guard lock(mutex_);
    idleTimeout = idleTimeout_;
  }
  for (;;) {
    std::wstring key;
    Resolve resolve;
    std::optional<DecodedIcon> decoded;
    std::stop_token operationToken;
    {
      std::unique_lock lock(mutex_);
      ++idleWorkers_;
      const bool woke = cv_.wait_for(lock, idleTimeout, [&] {
        return !jobs_.empty() || stopping_ || stopToken.stop_requested();
      });
      --idleWorkers_;
      if (stopping_ || stopToken.stop_requested() || (!woke && jobs_.empty())) {
        if (liveWorkers_ > 0) --liveWorkers_;
        break;
      }
      key = std::move(jobs_.front());
      jobs_.pop_front();
      resolve = resolve_;
      operationToken = operationStop_.get_token();
    }
    try {
      if (!operationToken.stop_requested()) decoded = resolve(key, operationToken);
    } catch (...) {
      if (failed_) {
        try { failed_(std::current_exception()); } catch (...) {}
      }
    }
    {
      std::lock_guard lock(mutex_);
      if (!operationToken.stop_requested()) pending_.erase(key);
    }
    if (!stopToken.stop_requested() && !operationToken.stop_requested() && decoded && completed_) {
      try { completed_(std::move(*decoded)); } catch (...) {
        if (failed_) {
          try { failed_(std::current_exception()); } catch (...) {}
        }
      }
    }
  }
  // Release COM factory before CoUninitialize() so COM teardown is deterministic.
  g_iconWorkerWicFactory = nullptr;
  wicFactory.Reset();
  CoUninitialize();
  finishAndDetach();
}

}  // namespace feathercast::runtime
