#include "capture_service.hpp"

#include "screenshot_rasterizer.hpp"

#include <d3d11.h>
#include <dxgi1_2.h>
#include <mfapi.h>
#include <mferror.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <shlobj.h>
#include <wincodec.h>
#include <windows.graphics.capture.interop.h>
#include <windows.graphics.directx.direct3d11.interop.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Graphics.Capture.h>
#include <winrt/Windows.Graphics.DirectX.Direct3D11.h>
#include <winrt/base.h>
#include <wrl/client.h>

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <cstring>
#include <exception>
#include <format>
#include <limits>
#include <memory>
#include <mutex>
#include <system_error>
#include <thread>
#include <utility>

namespace feathercast::capture {
namespace {

using Microsoft::WRL::ComPtr;
using namespace std::chrono_literals;
using winrt::Windows::Graphics::Capture::Direct3D11CaptureFramePool;
using winrt::Windows::Graphics::Capture::GraphicsCaptureItem;
using winrt::Windows::Graphics::Capture::GraphicsCaptureSession;
using winrt::Windows::Graphics::DirectX::Direct3D11::IDirect3DDevice;
using winrt::Windows::Graphics::DirectX::DirectXPixelFormat;

constexpr std::uint32_t kFramesPerSecond = 30;

struct ComApartment {
  ComApartment()
      : result(CoInitializeEx(
            nullptr, COINIT_MULTITHREADED | COINIT_DISABLE_OLE1DDE)) {
    if (FAILED(result) && result != RPC_E_CHANGED_MODE) {
      winrt::check_hresult(result);
    }
  }
  ~ComApartment() {
    if (SUCCEEDED(result)) CoUninitialize();
  }
  HRESULT result;
};

struct MediaFoundationPlatform {
  void Start() {
    winrt::check_hresult(MFStartup(MF_VERSION, MFSTARTUP_FULL));
    started = true;
  }
  ~MediaFoundationPlatform() {
    if (started) MFShutdown();
  }
  bool started = false;
};

std::wstring HResultMessage(HRESULT result) {
  wchar_t* text = nullptr;
  const DWORD length = FormatMessageW(
      FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM |
          FORMAT_MESSAGE_IGNORE_INSERTS,
      nullptr, static_cast<DWORD>(result), 0,
      reinterpret_cast<wchar_t*>(&text), 0, nullptr);
  std::wstring message =
      length && text ? std::wstring(text, length)
                     : std::format(L"0x{:08X}", static_cast<DWORD>(result));
  if (text) LocalFree(text);
  while (!message.empty() &&
         (message.back() == L'\r' || message.back() == L'\n')) {
    message.pop_back();
  }
  return message;
}

std::filesystem::path KnownCaptureFolder(REFKNOWNFOLDERID id) {
  PWSTR raw = nullptr;
  winrt::check_hresult(
      SHGetKnownFolderPath(id, KF_FLAG_CREATE, nullptr, &raw));
  std::filesystem::path result(raw);
  CoTaskMemFree(raw);
  result /= L"FeatherCast";
  std::filesystem::create_directories(result);
  return result;
}

struct OutputPaths {
  std::filesystem::path finalPath;
  std::filesystem::path partialPath;
};

OutputPaths NextOutputPaths(CaptureOperation operation) {
  SYSTEMTIME now{};
  GetLocalTime(&now);
  const auto folder = KnownCaptureFolder(
      operation == CaptureOperation::Screenshot ? FOLDERID_Pictures
                                                : FOLDERID_Videos);
  for (unsigned collision = 1;; ++collision) {
    OutputPaths result{
        CaptureOutputPath(folder, operation, now, collision, false),
        CaptureOutputPath(folder, operation, now, collision, true)};
    if (!std::filesystem::exists(result.finalPath) &&
        !std::filesystem::exists(result.partialPath)) {
      return result;
    }
  }
}

// Clipboard managers and remote-desktop clients routinely hold the clipboard
// for a few milliseconds. Retry briefly instead of failing the copy outright.
bool OpenClipboardWithRetry() {
  constexpr int kAttempts = 8;
  for (int attempt = 0;; ++attempt) {
    if (OpenClipboard(nullptr)) return true;
    if (attempt + 1 >= kAttempts) return false;
    Sleep(attempt < 3 ? 5 : 25);
  }
}

std::int64_t QpcNow() noexcept {
  LARGE_INTEGER value{};
  QueryPerformanceCounter(&value);
  return value.QuadPart;
}

std::int64_t QpcFrequency() noexcept {
  LARGE_INTEGER value{};
  QueryPerformanceFrequency(&value);
  return value.QuadPart;
}

// Physical pixels per DIP of the most scaled monitor under `bounds`, so
// redaction effects keep their strength relative to on-screen text.
float CapturePixelScale(PixelRect bounds) {
  using GetDpiForMonitorProc = HRESULT(WINAPI*)(HMONITOR, int, UINT*, UINT*);
  HMODULE shcore = GetModuleHandleW(L"shcore.dll");
  bool loaded = false;
  if (!shcore) {
    shcore = LoadLibraryExW(L"shcore.dll", nullptr,
                            LOAD_LIBRARY_SEARCH_SYSTEM32);
    loaded = shcore != nullptr;
  }
  const auto getDpiForMonitor =
      shcore ? reinterpret_cast<GetDpiForMonitorProc>(
                   GetProcAddress(shcore, "GetDpiForMonitor"))
             : nullptr;
  float scale = 1.0f;
  if (getDpiForMonitor) {
    for (const auto& slice : GetMonitorSlices(bounds)) {
      UINT dpiX = 0;
      UINT dpiY = 0;
      constexpr int kEffectiveDpi = 0;  // MDT_EFFECTIVE_DPI
      if (SUCCEEDED(getDpiForMonitor(slice.monitor, kEffectiveDpi, &dpiX,
                                     &dpiY)) &&
          dpiX > 0) {
        scale = std::max(scale, static_cast<float>(dpiX) / 96.0f);
      }
    }
  }
  if (loaded) FreeLibrary(shcore);
  return scale;
}

bool PublishClipboard(const std::vector<std::uint8_t>& pixels, int width,
                      int height) {
  const std::size_t pixelBytes =
      static_cast<std::size_t>(width) * static_cast<std::size_t>(height) * 4;
  const std::size_t allocationBytes = sizeof(BITMAPV5HEADER) + pixelBytes;
  HGLOBAL memory = GlobalAlloc(GMEM_MOVEABLE, allocationBytes);
  if (!memory) return false;
  auto* data = static_cast<std::uint8_t*>(GlobalLock(memory));
  if (!data) {
    GlobalFree(memory);
    return false;
  }

  BITMAPV5HEADER header{};
  header.bV5Size = sizeof(header);
  header.bV5Width = width;
  header.bV5Height = -height;
  header.bV5Planes = 1;
  header.bV5BitCount = 32;
  header.bV5Compression = BI_BITFIELDS;
  header.bV5SizeImage = static_cast<DWORD>(pixelBytes);
  header.bV5RedMask = 0x00FF0000;
  header.bV5GreenMask = 0x0000FF00;
  header.bV5BlueMask = 0x000000FF;
  header.bV5AlphaMask = 0;
  header.bV5CSType = LCS_sRGB;
  std::memcpy(data, &header, sizeof(header));
  std::memcpy(data + sizeof(header), pixels.data(), pixelBytes);
  GlobalUnlock(memory);

  if (!OpenClipboardWithRetry()) {
    GlobalFree(memory);
    return false;
  }
  const bool published =
      EmptyClipboard() && SetClipboardData(CF_DIBV5, memory) != nullptr;
  CloseClipboard();
  if (!published) GlobalFree(memory);
  return published;
}

struct DesktopDcGuard {
  HDC dc = nullptr;
  explicit DesktopDcGuard(HDC value) noexcept : dc(value) {}
  ~DesktopDcGuard() {
    if (dc) ReleaseDC(nullptr, dc);
  }
  DesktopDcGuard(const DesktopDcGuard&) = delete;
  DesktopDcGuard& operator=(const DesktopDcGuard&) = delete;
};

struct MemoryDcGuard {
  HDC dc = nullptr;
  explicit MemoryDcGuard(HDC value) noexcept : dc(value) {}
  ~MemoryDcGuard() {
    if (dc) DeleteDC(dc);
  }
  MemoryDcGuard(const MemoryDcGuard&) = delete;
  MemoryDcGuard& operator=(const MemoryDcGuard&) = delete;
};

struct GdiObjectGuard {
  HGDIOBJ object = nullptr;
  explicit GdiObjectGuard(HGDIOBJ value) noexcept : object(value) {}
  ~GdiObjectGuard() {
    if (object) DeleteObject(object);
  }
  GdiObjectGuard(const GdiObjectGuard&) = delete;
  GdiObjectGuard& operator=(const GdiObjectGuard&) = delete;
};

struct SelectObjectGuard {
  HDC dc = nullptr;
  HGDIOBJ previous = nullptr;
  SelectObjectGuard(HDC targetDc, HGDIOBJ prev) noexcept
      : dc(targetDc), previous(prev) {}
  ~SelectObjectGuard() {
    if (dc && previous) SelectObject(dc, previous);
  }
  SelectObjectGuard(const SelectObjectGuard&) = delete;
  SelectObjectGuard& operator=(const SelectObjectGuard&) = delete;
};

std::vector<std::uint8_t> CaptureDesktopPixels(PixelRect bounds) {
  const int width = bounds.Width();
  const int height = bounds.Height();
  const std::uint64_t pixelBytes =
      static_cast<std::uint64_t>(std::max(0, width)) *
      static_cast<std::uint64_t>(std::max(0, height)) * 4;
  if (width <= 0 || height <= 0 ||
      pixelBytes > std::numeric_limits<UINT>::max() ||
      pixelBytes > std::numeric_limits<std::size_t>::max()) {
    throw std::runtime_error("Invalid screenshot dimensions.");
  }

  DesktopDcGuard screen{GetDC(nullptr)};
  if (!screen.dc) throw std::runtime_error("Could not access the desktop.");
  MemoryDcGuard memory{CreateCompatibleDC(screen.dc)};
  if (!memory.dc) {
    throw std::runtime_error("Could not create the screenshot surface.");
  }

  BITMAPINFO info{};
  info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
  info.bmiHeader.biWidth = width;
  info.bmiHeader.biHeight = -height;
  info.bmiHeader.biPlanes = 1;
  info.bmiHeader.biBitCount = 32;
  info.bmiHeader.biCompression = BI_RGB;
  void* bits = nullptr;
  GdiObjectGuard bitmap{
      CreateDIBSection(screen.dc, &info, DIB_RGB_COLORS, &bits, nullptr, 0)};
  SelectObjectGuard selected{
      memory.dc, bitmap.object ? SelectObject(memory.dc, bitmap.object) : nullptr};
  const bool copied =
      bitmap.object && selected.previous && bits &&
      BitBlt(memory.dc, 0, 0, width, height, screen.dc, bounds.left, bounds.top,
             SRCCOPY | CAPTUREBLT);
  if (!copied) throw std::runtime_error("Windows could not capture the screen.");

  const std::size_t byteCount =
      static_cast<std::size_t>(width) * static_cast<std::size_t>(height) * 4;
  return std::vector<std::uint8_t>(
      static_cast<const std::uint8_t*>(bits),
      static_cast<const std::uint8_t*>(bits) + byteCount);
}

void EncodePng(const std::filesystem::path& path,
               const std::vector<std::uint8_t>& pixels, int width,
               int height) {
  ComPtr<IWICImagingFactory> factory;
  winrt::check_hresult(CoCreateInstance(
      CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
      IID_PPV_ARGS(factory.GetAddressOf())));
  ComPtr<IWICStream> stream;
  winrt::check_hresult(factory->CreateStream(stream.GetAddressOf()));
  winrt::check_hresult(stream->InitializeFromFilename(path.c_str(), GENERIC_WRITE));
  ComPtr<IWICBitmapEncoder> encoder;
  winrt::check_hresult(factory->CreateEncoder(
      GUID_ContainerFormatPng, nullptr, encoder.GetAddressOf()));
  winrt::check_hresult(
      encoder->Initialize(stream.Get(), WICBitmapEncoderNoCache));
  ComPtr<IWICBitmapFrameEncode> frame;
  winrt::check_hresult(
      encoder->CreateNewFrame(frame.GetAddressOf(), nullptr));
  winrt::check_hresult(frame->Initialize(nullptr));
  winrt::check_hresult(frame->SetSize(static_cast<UINT>(width),
                                     static_cast<UINT>(height)));
  WICPixelFormatGUID format = GUID_WICPixelFormat32bppBGRA;
  winrt::check_hresult(frame->SetPixelFormat(&format));
  if (format != GUID_WICPixelFormat32bppBGRA) {
    throw std::runtime_error("The PNG encoder rejected the screen format.");
  }
  const UINT stride = static_cast<UINT>(width) * 4;
  winrt::check_hresult(frame->WritePixels(
      static_cast<UINT>(height), stride, static_cast<UINT>(pixels.size()),
      const_cast<BYTE*>(pixels.data())));
  winrt::check_hresult(frame->Commit());
  winrt::check_hresult(encoder->Commit());
}

struct SinkWriter {
  ComPtr<IMFSinkWriter> writer;
  DWORD stream = 0;
};

SinkWriter CreateSinkWriter(const std::filesystem::path& path,
                            std::uint32_t width, std::uint32_t height,
                            bool hardware) {
  ComPtr<IMFAttributes> attributes;
  winrt::check_hresult(MFCreateAttributes(attributes.GetAddressOf(), 1));
  winrt::check_hresult(attributes->SetUINT32(
      MF_READWRITE_ENABLE_HARDWARE_TRANSFORMS, hardware));
  // Throttling stays enabled: WriteSample blocks while the encoder is behind,
  // which bounds the sink writer's sample queue. The capture loop then skips
  // the frame slots it missed, so a slow encoder drops frames instead of
  // queueing uncompressed frames without limit.

  SinkWriter sink;
  winrt::check_hresult(MFCreateSinkWriterFromURL(
      path.c_str(), nullptr, attributes.Get(), sink.writer.GetAddressOf()));

  ComPtr<IMFMediaType> output;
  winrt::check_hresult(MFCreateMediaType(output.GetAddressOf()));
  winrt::check_hresult(output->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video));
  winrt::check_hresult(output->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_H264));
  const std::uint64_t pixels =
      static_cast<std::uint64_t>(width) * static_cast<std::uint64_t>(height);
  const std::uint32_t bitrate = static_cast<std::uint32_t>(std::clamp(
      8'000'000.0 * static_cast<double>(pixels) / (1920.0 * 1080.0),
      4'000'000.0, 40'000'000.0));
  winrt::check_hresult(output->SetUINT32(MF_MT_AVG_BITRATE, bitrate));
  winrt::check_hresult(
      output->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive));
  winrt::check_hresult(MFSetAttributeSize(output.Get(), MF_MT_FRAME_SIZE, width,
                                         height));
  winrt::check_hresult(MFSetAttributeRatio(
      output.Get(), MF_MT_FRAME_RATE, kFramesPerSecond, 1));
  winrt::check_hresult(
      MFSetAttributeRatio(output.Get(), MF_MT_PIXEL_ASPECT_RATIO, 1, 1));
  winrt::check_hresult(
      sink.writer->AddStream(output.Get(), &sink.stream));

  ComPtr<IMFMediaType> input;
  winrt::check_hresult(MFCreateMediaType(input.GetAddressOf()));
  winrt::check_hresult(input->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video));
  winrt::check_hresult(input->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_RGB32));
  winrt::check_hresult(
      input->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive));
  winrt::check_hresult(
      MFSetAttributeSize(input.Get(), MF_MT_FRAME_SIZE, width, height));
  winrt::check_hresult(MFSetAttributeRatio(
      input.Get(), MF_MT_FRAME_RATE, kFramesPerSecond, 1));
  winrt::check_hresult(
      MFSetAttributeRatio(input.Get(), MF_MT_PIXEL_ASPECT_RATIO, 1, 1));
  winrt::check_hresult(
      input->SetUINT32(MF_MT_DEFAULT_STRIDE, width * 4));
  winrt::check_hresult(
      sink.writer->SetInputMediaType(sink.stream, input.Get(), nullptr));
  winrt::check_hresult(sink.writer->BeginWriting());
  return sink;
}

class FrameBufferPool {
 public:
  explicit FrameBufferPool(std::size_t maxPooled = 4) : maxPooled_(maxPooled) {}

  std::vector<std::uint8_t> Acquire(std::size_t byteCount) {
    std::vector<std::uint8_t> buffer;
    {
      std::lock_guard lock(mutex_);
      if (!freeBuffers_.empty()) {
        buffer = std::move(freeBuffers_.back());
        freeBuffers_.pop_back();
      }
    }
    buffer.resize(byteCount);
    return buffer;
  }

  void Recycle(std::vector<std::uint8_t>&& buffer) noexcept {
    try {
      std::lock_guard lock(mutex_);
      if (freeBuffers_.size() < maxPooled_) {
        freeBuffers_.push_back(std::move(buffer));
      }
    } catch (...) {
    }
  }

 private:
  std::mutex mutex_;
  std::vector<std::vector<std::uint8_t>> freeBuffers_;
  std::size_t maxPooled_ = 4;
};

class PooledMediaBuffer final : public IMFMediaBuffer {
 public:
  PooledMediaBuffer(std::shared_ptr<FrameBufferPool> pool,
                    std::vector<std::uint8_t> data, DWORD currentLength)
      : pool_(std::move(pool)),
        data_(std::move(data)),
        currentLength_(currentLength) {}

  STDMETHODIMP QueryInterface(REFIID riid, void** ppv) override {
    if (!ppv) return E_POINTER;
    if (riid == __uuidof(IUnknown) || riid == __uuidof(IMFMediaBuffer)) {
      *ppv = static_cast<IMFMediaBuffer*>(this);
      AddRef();
      return S_OK;
    }
    *ppv = nullptr;
    return E_NOINTERFACE;
  }

  STDMETHODIMP_(ULONG) AddRef() override {
    return refCount_.fetch_add(1ul, std::memory_order_relaxed) + 1ul;
  }

  STDMETHODIMP_(ULONG) Release() override {
    const ULONG remaining =
        refCount_.fetch_sub(1ul, std::memory_order_acq_rel) - 1ul;
    if (remaining == 0) {
      if (pool_) pool_->Recycle(std::move(data_));
      delete this;
    }
    return remaining;
  }

  STDMETHODIMP Lock(BYTE** ppbBuffer, DWORD* pcbMaxLength,
                    DWORD* pcbCurrentLength) override {
    if (!ppbBuffer) return E_POINTER;
    *ppbBuffer = data_.data();
    if (pcbMaxLength) *pcbMaxLength = static_cast<DWORD>(data_.size());
    if (pcbCurrentLength) *pcbCurrentLength = currentLength_;
    return S_OK;
  }

  STDMETHODIMP Unlock() override { return S_OK; }

  STDMETHODIMP GetCurrentLength(DWORD* pcbCurrentLength) override {
    if (!pcbCurrentLength) return E_POINTER;
    *pcbCurrentLength = currentLength_;
    return S_OK;
  }

  STDMETHODIMP SetCurrentLength(DWORD cbCurrentLength) override {
    if (cbCurrentLength > data_.size()) return E_INVALIDARG;
    currentLength_ = cbCurrentLength;
    return S_OK;
  }

  STDMETHODIMP GetMaxLength(DWORD* pcbMaxLength) override {
    if (!pcbMaxLength) return E_POINTER;
    *pcbMaxLength = static_cast<DWORD>(data_.size());
    return S_OK;
  }

 private:
  std::atomic<ULONG> refCount_{1};
  std::shared_ptr<FrameBufferPool> pool_;
  std::vector<std::uint8_t> data_;
  DWORD currentLength_ = 0;
};

void WriteVideoFrame(SinkWriter& sink, std::shared_ptr<FrameBufferPool> pool,
                     std::vector<std::uint8_t> topDownPixels,
                     std::uint32_t width, std::uint32_t height,
                     LONGLONG sampleTime, LONGLONG sampleDuration) {
  const DWORD stride = width * 4;
  const DWORD byteCount = stride * height;
  ComPtr<IMFMediaBuffer> buffer;
  buffer.Attach(new PooledMediaBuffer(std::move(pool),
                                      std::move(topDownPixels), byteCount));

  ComPtr<IMFSample> sample;
  winrt::check_hresult(MFCreateSample(sample.GetAddressOf()));
  winrt::check_hresult(sample->AddBuffer(buffer.Get()));
  winrt::check_hresult(sample->SetSampleTime(sampleTime));
  winrt::check_hresult(sample->SetSampleDuration(sampleDuration));
  winrt::check_hresult(sink.writer->WriteSample(sink.stream, sample.Get()));
}

IDirect3DDevice CreateCaptureDevice(ComPtr<ID3D11Device>& device,
                                    ComPtr<ID3D11DeviceContext>& context) {
  UINT flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT;
  D3D_FEATURE_LEVEL selected{};
  constexpr D3D_FEATURE_LEVEL levels[] = {
      D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0,
      D3D_FEATURE_LEVEL_10_1, D3D_FEATURE_LEVEL_10_0};
  HRESULT result = D3D11CreateDevice(
      nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, flags, levels,
      static_cast<UINT>(std::size(levels)), D3D11_SDK_VERSION,
      device.GetAddressOf(), &selected, context.GetAddressOf());
  if (result == E_INVALIDARG) {
    result = D3D11CreateDevice(
        nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, flags, levels + 1,
        static_cast<UINT>(std::size(levels) - 1), D3D11_SDK_VERSION,
        device.GetAddressOf(), &selected, context.GetAddressOf());
  }
  winrt::check_hresult(result);
  ComPtr<ID3D10Multithread> multithread;
  if (SUCCEEDED(device.As(&multithread))) multithread->SetMultithreadProtected(TRUE);
  ComPtr<IDXGIDevice> dxgi;
  winrt::check_hresult(device.As(&dxgi));
  winrt::com_ptr<IInspectable> inspectable;
  winrt::check_hresult(
      CreateDirect3D11DeviceFromDXGIDevice(dxgi.Get(), inspectable.put()));
  return inspectable.as<IDirect3DDevice>();
}

template <typename T>
struct Closable {
  T value{nullptr};

  Closable() = default;
  explicit Closable(T initial) noexcept : value(std::move(initial)) {}
  Closable(Closable&& other) noexcept
      : value(std::exchange(other.value, T{nullptr})) {}
  Closable& operator=(Closable&& other) noexcept {
    if (this != &other) {
      Close();
      value = std::exchange(other.value, T{nullptr});
    }
    return *this;
  }
  Closable(const Closable&) = delete;
  Closable& operator=(const Closable&) = delete;
  ~Closable() { Close(); }

  void Close() noexcept {
    if (value) {
      try {
        value.Close();
      } catch (...) {
      }
      value = nullptr;
    }
  }

  explicit operator bool() const noexcept { return static_cast<bool>(value); }
};

struct MonitorCapture {
  MonitorSlice slice;
  GraphicsCaptureItem item{nullptr};
  Closable<Direct3D11CaptureFramePool> pool;
  Closable<GraphicsCaptureSession> session;
  ComPtr<ID3D11Texture2D> staging;
  std::vector<std::uint8_t> latest;
  std::uint32_t width = 0;
  std::uint32_t height = 0;
  bool received = false;
};

void DrainLatestFrame(MonitorCapture& source, ID3D11Device* device,
                      ID3D11DeviceContext* context) {
  Closable<winrt::Windows::Graphics::Capture::Direct3D11CaptureFrame> newest;
  while (auto frame = source.pool.value.TryGetNextFrame()) {
    newest = Closable(std::move(frame));
  }
  if (!newest) return;

  auto access = newest.value.Surface().as<
      Windows::Graphics::DirectX::Direct3D11::IDirect3DDxgiInterfaceAccess>();
  ComPtr<ID3D11Texture2D> texture;
  winrt::check_hresult(
      access->GetInterface(IID_PPV_ARGS(texture.GetAddressOf())));
  D3D11_TEXTURE2D_DESC description{};
  texture->GetDesc(&description);
  if (!description.Width || !description.Height) return;
  if (!source.staging || description.Width != source.width ||
      description.Height != source.height) {
    description.BindFlags = 0;
    description.MiscFlags = 0;
    description.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    description.Usage = D3D11_USAGE_STAGING;
    source.staging.Reset();
    winrt::check_hresult(
        device->CreateTexture2D(&description, nullptr,
                                source.staging.GetAddressOf()));
    source.width = description.Width;
    source.height = description.Height;
    source.latest.resize(
        static_cast<std::size_t>(source.width) * source.height * 4);
  }
  context->CopyResource(source.staging.Get(), texture.Get());
  D3D11_MAPPED_SUBRESOURCE mapped{};
  winrt::check_hresult(
      context->Map(source.staging.Get(), 0, D3D11_MAP_READ, 0, &mapped));
  const std::size_t rowBytes = static_cast<std::size_t>(source.width) * 4;
  for (std::uint32_t row = 0; row < source.height; ++row) {
    std::memcpy(source.latest.data() + row * rowBytes,
                static_cast<const std::uint8_t*>(mapped.pData) +
                    row * mapped.RowPitch,
                rowBytes);
  }
  context->Unmap(source.staging.Get(), 0);
  source.received = true;
}

void ComposeFrame(const std::vector<MonitorCapture>& sources, PixelRect bounds,
                  std::uint32_t outputWidth, std::uint32_t outputHeight,
                  std::vector<std::uint8_t>& output) {
  const std::size_t totalBytes =
      static_cast<std::size_t>(outputWidth) * outputHeight * 4;
  const int selectedWidth = bounds.Width();
  const int selectedHeight = bounds.Height();
  bool fullCoverage = false;
  if (sources.size() == 1 && sources[0].received && selectedWidth > 0 &&
      selectedHeight > 0 &&
      outputWidth <= static_cast<std::uint32_t>(selectedWidth) + 1 &&
      outputHeight <= static_cast<std::uint32_t>(selectedHeight) + 1) {
    const auto& source = sources[0];
    const PixelRect& slice = source.slice.intersection;
    const int sourceX = slice.left - source.slice.monitorBounds.left;
    const int sourceY = slice.top - source.slice.monitorBounds.top;
    const int destinationX = slice.left - bounds.left;
    const int destinationY = slice.top - bounds.top;
    const int copyWidth = std::min(
        {slice.Width(), static_cast<int>(source.width) - sourceX,
         static_cast<int>(outputWidth) - destinationX});
    const int copyHeight = std::min(
        {slice.Height(), static_cast<int>(source.height) - sourceY,
         static_cast<int>(outputHeight) - destinationY});
    fullCoverage = sourceX >= 0 && sourceY >= 0 && destinationX == 0 &&
                   destinationY == 0 && copyWidth >= selectedWidth &&
                   copyHeight >= selectedHeight;
  }
  if (fullCoverage) {
    output.resize(totalBytes);
  } else {
    output.resize(totalBytes);
    std::memset(output.data(), 0, totalBytes);
  }
  for (const auto& source : sources) {
    if (!source.received) continue;
    const PixelRect& slice = source.slice.intersection;
    const int sourceX = slice.left - source.slice.monitorBounds.left;
    const int sourceY = slice.top - source.slice.monitorBounds.top;
    const int destinationX = slice.left - bounds.left;
    const int destinationY = slice.top - bounds.top;
    const int copyWidth = std::min(
        {slice.Width(), static_cast<int>(source.width) - sourceX,
         static_cast<int>(outputWidth) - destinationX});
    const int copyHeight = std::min(
        {slice.Height(), static_cast<int>(source.height) - sourceY,
         static_cast<int>(outputHeight) - destinationY});
    if (sourceX < 0 || sourceY < 0 || destinationX < 0 ||
        destinationY < 0 || copyWidth <= 0 || copyHeight <= 0) {
      continue;
    }
    for (int row = 0; row < copyHeight; ++row) {
      std::memcpy(
          output.data() +
              (static_cast<std::size_t>(destinationY + row) * outputWidth +
               destinationX) *
                  4,
          source.latest.data() +
              (static_cast<std::size_t>(sourceY + row) * source.width +
               sourceX) *
                  4,
          static_cast<std::size_t>(copyWidth) * 4);
    }
  }

  if (outputWidth > static_cast<std::uint32_t>(selectedWidth)) {
    for (int row = 0; row < selectedHeight; ++row) {
      auto* destination =
          output.data() +
          (static_cast<std::size_t>(row) * outputWidth + selectedWidth) * 4;
      std::memcpy(destination, destination - 4, 4);
    }
  }
  if (outputHeight > static_cast<std::uint32_t>(selectedHeight)) {
    std::memcpy(output.data() +
                    static_cast<std::size_t>(selectedHeight) * outputWidth * 4,
                output.data() +
                    static_cast<std::size_t>(selectedHeight - 1) * outputWidth *
                        4,
                static_cast<std::size_t>(outputWidth) * 4);
  }
}

std::wstring CurrentExceptionMessage() {
  try {
    throw;
  } catch (const winrt::hresult_error& error) {
    return error.message().empty() ? HResultMessage(error.code())
                                   : std::wstring(error.message());
  } catch (const std::filesystem::filesystem_error& error) {
    const int count =
        MultiByteToWideChar(CP_UTF8, 0, error.what(), -1, nullptr, 0);
    if (count <= 1) return L"Capture file operation failed.";
    std::wstring message(static_cast<std::size_t>(count), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, error.what(), -1, message.data(), count);
    message.resize(static_cast<std::size_t>(count - 1));
    return message;
  } catch (const std::exception& error) {
    const int count = MultiByteToWideChar(CP_UTF8, 0, error.what(), -1, nullptr, 0);
    if (count <= 1) return L"Capture failed.";
    std::wstring message(static_cast<std::size_t>(count), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, error.what(), -1, message.data(), count);
    message.resize(static_cast<std::size_t>(count - 1));
    return message;
  } catch (...) {
    return L"Capture failed.";
  }
}

}  // namespace

PixelRect NormalizeRect(PixelRect rect) noexcept {
  if (rect.left > rect.right) std::swap(rect.left, rect.right);
  if (rect.top > rect.bottom) std::swap(rect.top, rect.bottom);
  return rect;
}

std::optional<PixelRect> IntersectRects(PixelRect first,
                                        PixelRect second) noexcept {
  first = NormalizeRect(first);
  second = NormalizeRect(second);
  PixelRect result{std::max(first.left, second.left),
                   std::max(first.top, second.top),
                   std::min(first.right, second.right),
                   std::min(first.bottom, second.bottom)};
  return result.Empty() ? std::nullopt : std::optional(result);
}

std::vector<MonitorSlice> GetMonitorSlices(PixelRect bounds) {
  bounds = NormalizeRect(bounds);
  std::vector<MonitorSlice> result;
  struct Context {
    PixelRect bounds;
    std::vector<MonitorSlice>* result;
  } context{bounds, &result};
  EnumDisplayMonitors(
      nullptr, nullptr,
      [](HMONITOR monitor, HDC, LPRECT, LPARAM parameter) -> BOOL {
        auto& context = *reinterpret_cast<Context*>(parameter);
        MONITORINFO info{sizeof(info)};
        if (!GetMonitorInfoW(monitor, &info)) return TRUE;
        const PixelRect monitorBounds{info.rcMonitor.left, info.rcMonitor.top,
                                      info.rcMonitor.right,
                                      info.rcMonitor.bottom};
        if (auto intersection =
                IntersectRects(context.bounds, monitorBounds)) {
          context.result->push_back(
              MonitorSlice{monitor, monitorBounds, *intersection});
        }
        return TRUE;
      },
      reinterpret_cast<LPARAM>(&context));
  return result;
}

std::pair<std::uint32_t, std::uint32_t> EvenRecordingSize(
    PixelRect bounds) noexcept {
  bounds = NormalizeRect(bounds);
  const auto width = static_cast<std::uint32_t>(std::max(0, bounds.Width()));
  const auto height = static_cast<std::uint32_t>(std::max(0, bounds.Height()));
  return {width + (width & 1u), height + (height & 1u)};
}

std::chrono::nanoseconds RecordingTimestamp(
    std::uint64_t encodedFrameCount) noexcept {
  return std::chrono::nanoseconds(
      encodedFrameCount * 1'000'000'000ull / kFramesPerSecond);
}

std::filesystem::path CaptureOutputPath(
    const std::filesystem::path& folder, CaptureOperation operation,
    const SYSTEMTIME& localTime, unsigned collision, bool partial) {
  const wchar_t* kind =
      operation == CaptureOperation::Screenshot ? L"Screenshot" : L"Recording";
  const wchar_t* extension =
      operation == CaptureOperation::Screenshot ? L".png" : L".mp4";
  std::wstring name = std::format(
      L"FeatherCast {} {:04}-{:02}-{:02} {:02}-{:02}-{:02}", kind,
      localTime.wYear, localTime.wMonth, localTime.wDay, localTime.wHour,
      localTime.wMinute, localTime.wSecond);
  if (collision > 1) name += std::format(L" ({})", collision);
  if (partial && operation == CaptureOperation::Recording) name += L".partial";
  if (partial && operation == CaptureOperation::Screenshot) name += L".tmp";
  name += extension;
  return folder / name;
}

std::optional<std::wstring> RecordingSupportError() {
  using RtlGetVersionFn = LONG(WINAPI*)(PRTL_OSVERSIONINFOW);
  auto* rtlGetVersion = reinterpret_cast<RtlGetVersionFn>(
      GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "RtlGetVersion"));
  RTL_OSVERSIONINFOW version{sizeof(version)};
  if (!rtlGetVersion || rtlGetVersion(&version) != 0 ||
      version.dwMajorVersion < 10 || version.dwBuildNumber < 19041) {
    return L"Screen recording requires Windows 10 version 2004 or newer.";
  }
  try {
    if (!GraphicsCaptureSession::IsSupported()) {
      return L"Windows Graphics Capture is unavailable on this system.";
    }
  } catch (...) {
    return L"Windows Graphics Capture is unavailable on this system.";
  }
  return std::nullopt;
}

bool ExcludeWindowFromCapture(HWND window) noexcept {
  if (!window || !SetWindowDisplayAffinity(window, WDA_EXCLUDEFROMCAPTURE)) {
    return false;
  }
  DWORD affinity = WDA_NONE;
  return GetWindowDisplayAffinity(window, &affinity) &&
         affinity == WDA_EXCLUDEFROMCAPTURE;
}

// Locking: every state change happens under stateMutex_ (so condition waits
// can never miss one), and a transition plus the event that announces it are
// published together under the recursive eventMutex_ (so observers see
// Started/Paused/Resumed/Stopping/Completed in transition order). Lock order
// is eventMutex_ -> stateMutex_, eventMutex_ -> callbackMutex_, and
// mutex_ -> stateMutex_. Callers always unlock mutex_ before joining worker_,
// so FinishWorker() taking mutex_ at thread exit cannot deadlock.
class CaptureService::Impl {
 public:
  explicit Impl(Callback callback)
      : callback_(std::move(callback)),
        qpcFrequency_(QpcFrequency()),
        clock_(qpcFrequency_) {}
  ~Impl() { Shutdown(); }

  void SetCallback(Callback callback) {
    std::lock_guard lock(callbackMutex_);
    callback_ = std::move(callback);
  }

  bool PrepareScreenshot(PixelRect sourceBounds, CaptureScope scope) {
    sourceBounds = NormalizeRect(sourceBounds);
    if (sourceBounds.Width() < 2 || sourceBounds.Height() < 2) return false;
    return StartWorker(CaptureState::PreparingScreenshot,
                       CaptureOperation::Screenshot, scope, sourceBounds,
                       [this, sourceBounds, scope](std::stop_token token) {
                         PrepareScreenshotWorker(sourceBounds, scope, token);
                       });
  }

  bool FinalizeScreenshot(
      std::shared_ptr<const screenshot::Draft> draft, screenshot::Rect crop,
      std::vector<screenshot::Annotation> annotations,
      screenshot::Destination destination) {
    if (!draft || !draft->Valid()) return false;
    crop = screenshot::Normalize(crop);
    if (crop.Empty() || crop.left < draft->sourceBounds.left ||
        crop.top < draft->sourceBounds.top ||
        crop.right > draft->sourceBounds.right ||
        crop.bottom > draft->sourceBounds.bottom) {
      return false;
    }
    std::jthread finished;
    {
      std::lock_guard lock(mutex_);
      if (state_ != CaptureState::ScreenshotEditing) return false;
      if (worker_.joinable() &&
          worker_.get_id() == std::this_thread::get_id()) {
        return false;
      }
      finished = std::move(worker_);
    }
    if (finished.joinable()) finished.join();
    const PixelRect bounds{crop.left, crop.top, crop.right, crop.bottom};
    if (bounds.Width() < 2 || bounds.Height() < 2) return false;
    {
      std::lock_guard lock(mutex_);
      const auto context =
          BeginOperation(CaptureState::ScreenshotEditing,
                         CaptureState::StartingScreenshot, std::nullopt);
      if (!context) return false;
      const CaptureScope scope = context->scope;
      ++activeWorkers_;
      try {
        worker_ = std::jthread(
            [this, draft = std::move(draft), crop,
             annotations = std::move(annotations), destination,
             scope](std::stop_token token) mutable {
              {
                auto localDraft = std::move(draft);
                auto localAnnotations = std::move(annotations);
                try {
                  ScreenshotOutputWorker(std::move(localDraft), crop,
                                         std::move(localAnnotations),
                                         destination, scope, token);
                } catch (...) {
                }
              }
              FinishWorker();
            });
      } catch (...) {
        --activeWorkers_;
        workerExitedCv_.notify_all();
        SetState(CaptureState::ScreenshotEditing);
        throw;
      }
    }
    return true;
  }

  bool CancelScreenshot() {
    std::lock_guard events(eventMutex_);
    if (TryTransition(CaptureState::ScreenshotEditing, CaptureState::Idle)) {
      return true;
    }
    const CaptureState current = state_.load();
    if (current == CaptureState::PreparingScreenshot ||
        current == CaptureState::StartingScreenshot) {
      return Stop();
    }
    return false;
  }

  bool StartRecording(PixelRect bounds, CaptureScope scope) {
    bounds = NormalizeRect(bounds);
    if (bounds.Width() < 48 || bounds.Height() < 48 ||
        bounds.Width() > 4096 || bounds.Height() > 2304) {
      return false;
    }
    return StartWorker(CaptureState::StartingRecording,
                       CaptureOperation::Recording, scope, bounds,
                       [this, bounds, scope](std::stop_token token) {
                         RecordingWorker(bounds, scope, token);
                       });
  }

  bool Pause() {
    std::lock_guard events(eventMutex_);
    Context context;
    {
      std::lock_guard lock(stateMutex_);
      if (state_.load() != CaptureState::Recording) return false;
      clock_.Pause(QpcNow());
      state_ = CaptureState::Paused;
      context = context_;
    }
    wake_.notify_all();
    Emit({CaptureEventKind::Paused, CaptureOperation::Recording,
          context.scope, context.bounds, {}, {}, Elapsed(), false});
    return true;
  }

  bool Resume() {
    std::lock_guard events(eventMutex_);
    Context context;
    {
      std::lock_guard lock(stateMutex_);
      if (state_.load() != CaptureState::Paused) return false;
      clock_.Resume(QpcNow());
      state_ = CaptureState::Recording;
      context = context_;
    }
    wake_.notify_all();
    Emit({CaptureEventKind::Resumed, CaptureOperation::Recording,
          context.scope, context.bounds, {}, {}, Elapsed(), false});
    return true;
  }

  bool Stop() {
    std::lock_guard events(eventMutex_);
    CaptureState previous = CaptureState::Idle;
    Context context;
    {
      std::lock_guard lock(stateMutex_);
      previous = state_.load();
      if (previous == CaptureState::Idle ||
          previous == CaptureState::Stopping) {
        return false;
      }
      context = context_;
      // Freeze the reported duration at the moment the stop was requested.
      clock_.Pause(QpcNow());
      if (previous == CaptureState::ScreenshotEditing) {
        // No worker owns a screenshot that is waiting in the editor, so
        // nothing would ever complete a Stopping state. Cancel it here.
        state_ = CaptureState::Idle;
      } else {
        stopRequested_ = true;
        state_ = CaptureState::Stopping;
      }
    }
    wake_.notify_all();
    Emit({CaptureEventKind::Stopping, context.operation, context.scope,
          context.bounds, {}, {}, Elapsed(), false});
    if (previous == CaptureState::ScreenshotEditing) {
      Emit({CaptureEventKind::Completed, CaptureOperation::Screenshot,
            context.scope, context.bounds, {}, L"Screenshot canceled."});
    }
    return true;
  }

  void Shutdown() {
    Stop();
    std::jthread worker;
    {
      std::lock_guard lock(mutex_);
      worker = std::move(worker_);
    }
    if (worker.joinable()) {
      worker.request_stop();
      {
        // Pair the stop request with the wait mutex so a waiter that just
        // evaluated its predicate cannot miss the notification.
        std::lock_guard lock(stateMutex_);
      }
      wake_.notify_all();
      worker.join();
    }
    {
      std::unique_lock lock(mutex_);
      workerExitedCv_.wait(lock, [this] { return activeWorkers_ == 0; });
    }
    SetState(CaptureState::Idle);
  }

  CaptureState State() const noexcept { return state_.load(); }

 private:
  struct Context {
    CaptureOperation operation = CaptureOperation::Screenshot;
    CaptureScope scope = CaptureScope::Region;
    PixelRect bounds;
  };

  std::chrono::milliseconds Elapsed() {
    std::lock_guard lock(stateMutex_);
    return std::chrono::duration_cast<std::chrono::milliseconds>(
        clock_.Elapsed(QpcNow()));
  }

  void SetState(CaptureState next) {
    {
      std::lock_guard lock(stateMutex_);
      state_ = next;
    }
    wake_.notify_all();
  }

  // Compare-and-set under the wait mutex, so waiters never miss the change.
  bool TryTransition(CaptureState expected, CaptureState next) {
    {
      std::lock_guard lock(stateMutex_);
      if (state_.load() != expected) return false;
      state_ = next;
    }
    wake_.notify_all();
    return true;
  }

  // Claims the service for a new operation in one atomic step. The stop flag
  // and the operation context are reset before the new state is visible, so
  // a Stop() that races with the start is never lost or overwritten.
  std::optional<Context> BeginOperation(CaptureState expected,
                                        CaptureState next,
                                        std::optional<Context> context) {
    std::lock_guard lock(stateMutex_);
    if (state_.load() != expected) return std::nullopt;
    if (context) context_ = *context;
    if (expected == CaptureState::Idle) clock_ = RecordingClock(qpcFrequency_);
    stopRequested_ = false;
    state_ = next;
    return context_;
  }

  void FinishWorker() noexcept {
    std::jthread self;
    {
      std::lock_guard lock(mutex_);
      if (worker_.joinable() &&
          worker_.get_id() == std::this_thread::get_id()) {
        self = std::move(worker_);
      }
      if (self.joinable()) self.detach();
      --activeWorkers_;
      workerExitedCv_.notify_all();
    }
  }

  template <typename Work>
  bool StartWorker(CaptureState startingState, CaptureOperation operation,
                   CaptureScope scope, PixelRect bounds, Work work) {
    std::jthread finished;
    {
      std::lock_guard lock(mutex_);
      if (state_ != CaptureState::Idle) return false;
      if (worker_.joinable() &&
          worker_.get_id() == std::this_thread::get_id()) {
        return false;
      }
      finished = std::move(worker_);
    }
    if (finished.joinable()) finished.join();
    {
      std::lock_guard lock(mutex_);
      if (!BeginOperation(CaptureState::Idle, startingState,
                          Context{operation, scope, bounds})) {
        return false;
      }
      ++activeWorkers_;
      try {
        worker_ = std::jthread(
            [this, work = std::move(work)](std::stop_token token) mutable {
              {
                auto localWork = std::move(work);
                try {
                  localWork(token);
                } catch (...) {
                }
              }
              FinishWorker();
            });
      } catch (...) {
        --activeWorkers_;
        workerExitedCv_.notify_all();
        SetState(CaptureState::Idle);
        throw;
      }
    }
    return true;
  }

  void Emit(CaptureEvent event) noexcept {
    Callback callback;
    try {
      std::lock_guard lock(callbackMutex_);
      callback = callback_;
    } catch (...) {
      return;
    }
    if (callback) {
      try {
        callback(std::move(event));
      } catch (...) {
      }
    }
  }

  void Complete(CaptureEvent event) {
    std::lock_guard events(eventMutex_);
    SetState(CaptureState::Idle);
    Emit(std::move(event));
  }

  // Hands a failed screenshot output back to the editor, unless a stop was
  // requested meanwhile; then the operation completes as canceled.
  void ReturnToEditor(CaptureEvent event) {
    {
      std::lock_guard events(eventMutex_);
      if (TryTransition(CaptureState::StartingScreenshot,
                        CaptureState::ScreenshotEditing)) {
        Emit(std::move(event));
        return;
      }
    }
    Complete({CaptureEventKind::Completed, CaptureOperation::Screenshot,
              event.scope, event.bounds, {}, L"Screenshot canceled."});
  }

  void Fail(CaptureOperation operation, CaptureScope scope, PixelRect bounds,
            const std::filesystem::path& path = {}) {
    const std::wstring message = CurrentExceptionMessage();
    const auto elapsed = Elapsed();
    std::lock_guard events(eventMutex_);
    SetState(CaptureState::Idle);
    Emit({CaptureEventKind::Failed, operation, scope, bounds, path, message,
          elapsed, false});
  }

  void PrepareScreenshotWorker(PixelRect sourceBounds, CaptureScope scope,
                               std::stop_token token) {
    try {
      ComApartment apartment;
      {
        // Never announce Started after a racing Stop() already announced
        // Stopping.
        std::lock_guard events(eventMutex_);
        if (state_.load() == CaptureState::PreparingScreenshot) {
          Emit({CaptureEventKind::Started, CaptureOperation::Screenshot,
                scope, sourceBounds});
        }
      }
      if (token.stop_requested() || stopRequested_) {
        Complete({CaptureEventKind::Completed, CaptureOperation::Screenshot,
                  scope, sourceBounds, {}, L"Screenshot canceled."});
        return;
      }
      const std::uint64_t pixelCount =
          static_cast<std::uint64_t>(sourceBounds.Width()) *
          static_cast<std::uint64_t>(sourceBounds.Height());
      if (pixelCount == 0 || pixelCount > 40ULL * 1000 * 1000) {
        throw std::runtime_error(
            "The desktop is too large to keep a screenshot preview in memory.");
      }
      auto pixels = CaptureDesktopPixels(sourceBounds);
      if (token.stop_requested() || stopRequested_) {
        Complete({CaptureEventKind::Completed, CaptureOperation::Screenshot,
                  scope, sourceBounds, {}, L"Screenshot canceled."});
        return;
      }
      for (std::size_t index = 3; index < pixels.size(); index += 4) {
        pixels[index] = 0xFF;
      }
      auto draft = std::make_shared<screenshot::Draft>();
      draft->sourceBounds = {sourceBounds.left, sourceBounds.top,
                             sourceBounds.right, sourceBounds.bottom};
      draft->width = static_cast<std::uint32_t>(sourceBounds.Width());
      draft->height = static_cast<std::uint32_t>(sourceBounds.Height());
      draft->stride = draft->width * 4u;
      draft->pixelScale = CapturePixelScale(sourceBounds);
      draft->pixels = std::make_shared<const std::vector<std::uint8_t>>(
          std::move(pixels));
      {
        std::lock_guard events(eventMutex_);
        if (TryTransition(CaptureState::PreparingScreenshot,
                          CaptureState::ScreenshotEditing)) {
          Emit({CaptureEventKind::ScreenshotReady,
                CaptureOperation::Screenshot, scope, sourceBounds, {}, {}, {},
                false, std::move(draft)});
          return;
        }
      }
      // Stop() won the race while the desktop was being copied.
      Complete({CaptureEventKind::Completed, CaptureOperation::Screenshot,
                scope, sourceBounds, {}, L"Screenshot canceled."});
    } catch (...) {
      Fail(CaptureOperation::Screenshot, scope, sourceBounds);
    }
  }

  void ScreenshotOutputWorker(
      std::shared_ptr<const screenshot::Draft> draft, screenshot::Rect crop,
      std::vector<screenshot::Annotation> annotations,
      screenshot::Destination destination, CaptureScope scope,
      std::stop_token token) {
    std::filesystem::path temporary;
    try {
      ComApartment apartment;
      if (token.stop_requested() || stopRequested_) {
        Complete({CaptureEventKind::Completed, CaptureOperation::Screenshot,
                  scope, {crop.left, crop.top, crop.right, crop.bottom}, {},
                  L"Screenshot canceled."});
        return;
      }
      std::wstring renderError;
      const auto rendered = screenshot::Render(*draft, crop, annotations,
                                               &renderError);
      if (!rendered) {
        ReturnToEditor({CaptureEventKind::ScreenshotOutputFailed,
                        CaptureOperation::Screenshot, scope,
                        {crop.left, crop.top, crop.right, crop.bottom}, {},
                        renderError, {}, false, std::move(draft)});
        return;
      }

      const PixelRect outputBounds{crop.left, crop.top, crop.right, crop.bottom};
      if (destination != screenshot::Destination::Clipboard) {
        const auto output = NextOutputPaths(CaptureOperation::Screenshot);
        temporary = output.partialPath;
        EncodePng(temporary, rendered->pixels,
                  static_cast<int>(rendered->width),
                  static_cast<int>(rendered->height));
        if (!MoveFileExW(temporary.c_str(), output.finalPath.c_str(),
                         MOVEFILE_WRITE_THROUGH)) {
          winrt::check_hresult(HRESULT_FROM_WIN32(GetLastError()));
        }
        temporary.clear();
        // The file is already on disk, so a clipboard failure here is
        // reported through clipboardSucceeded instead of failing the save.
        const bool alsoCopied =
            destination == screenshot::Destination::FileAndClipboard &&
            PublishClipboard(rendered->pixels, static_cast<int>(rendered->width),
                             static_cast<int>(rendered->height));
        Complete({CaptureEventKind::Completed, CaptureOperation::Screenshot,
                  scope, outputBounds, output.finalPath, {}, {}, alsoCopied});
        return;
      }

      if (!PublishClipboard(rendered->pixels, static_cast<int>(rendered->width),
                            static_cast<int>(rendered->height))) {
        throw std::runtime_error(
            "Windows could not copy the screenshot to the clipboard.");
      }
      Complete({CaptureEventKind::Completed, CaptureOperation::Screenshot,
                scope, outputBounds, {}, {}, {}, true});
    } catch (...) {
      if (!temporary.empty()) {
        std::error_code ignored;
        std::filesystem::remove(temporary, ignored);
      }
      if (token.stop_requested() || stopRequested_) {
        Complete({CaptureEventKind::Completed, CaptureOperation::Screenshot,
                  scope, {crop.left, crop.top, crop.right, crop.bottom}, {},
                  L"Screenshot canceled."});
        return;
      }
      ReturnToEditor({CaptureEventKind::ScreenshotOutputFailed,
                      CaptureOperation::Screenshot, scope,
                      {crop.left, crop.top, crop.right, crop.bottom}, temporary,
                      CurrentExceptionMessage(), {}, false, std::move(draft)});
    }
  }

  void RecordingWorker(PixelRect bounds, CaptureScope scope,
                       std::stop_token token) {
    std::filesystem::path partialPath;
    bool keepPartial = false;
    try {
      ComApartment apartment;
      MediaFoundationPlatform mediaFoundation;
      if (auto error = RecordingSupportError()) {
        throw winrt::hresult_error(E_NOTIMPL, *error);
      }
      auto slices = GetMonitorSlices(bounds);
      if (slices.empty()) {
        throw std::runtime_error("The selected area is not on an active display.");
      }

      ComPtr<ID3D11Device> d3dDevice;
      ComPtr<ID3D11DeviceContext> d3dContext;
      Closable<IDirect3DDevice> captureDevice(
          CreateCaptureDevice(d3dDevice, d3dContext));
      auto interop = winrt::get_activation_factory<
          GraphicsCaptureItem, IGraphicsCaptureItemInterop>();
      std::vector<MonitorCapture> sources;
      sources.reserve(slices.size());
      for (const auto& slice : slices) {
        MonitorCapture source;
        source.slice = slice;
        winrt::check_hresult(interop->CreateForMonitor(
            slice.monitor, winrt::guid_of<GraphicsCaptureItem>(),
            winrt::put_abi(source.item)));
        source.pool = Closable(Direct3D11CaptureFramePool::CreateFreeThreaded(
            captureDevice.value, DirectXPixelFormat::B8G8R8A8UIntNormalized, 2,
            source.item.Size()));
        source.session =
            Closable(source.pool.value.CreateCaptureSession(source.item));
        source.session.value.IsCursorCaptureEnabled(true);
        sources.push_back(std::move(source));
      }
      for (auto& source : sources) source.session.value.StartCapture();

      const auto initialDeadline = std::chrono::steady_clock::now() + 5s;
      while (!stopRequested_ && !token.stop_requested()) {
        bool ready = true;
        for (auto& source : sources) {
          DrainLatestFrame(source, d3dDevice.Get(), d3dContext.Get());
          ready = ready && source.received;
        }
        if (ready) break;
        if (std::chrono::steady_clock::now() >= initialDeadline) {
          throw std::runtime_error(
              "Windows did not provide the first recording frame.");
        }
        std::this_thread::sleep_for(10ms);
      }
      if (stopRequested_ || token.stop_requested()) {
        Complete({CaptureEventKind::Completed, CaptureOperation::Recording,
                  scope, bounds, {}, L"Recording canceled."});
        return;
      }

      mediaFoundation.Start();
      const auto output = NextOutputPaths(CaptureOperation::Recording);
      partialPath = output.partialPath;
      const auto [outputWidth, outputHeight] = EvenRecordingSize(bounds);
      SinkWriter sink;
      try {
        sink =
            CreateSinkWriter(partialPath, outputWidth, outputHeight, true);
      } catch (...) {
        std::error_code ignored;
        std::filesystem::remove(partialPath, ignored);
        sink =
            CreateSinkWriter(partialPath, outputWidth, outputHeight, false);
      }
      bool started = false;
      {
        std::lock_guard events(eventMutex_);
        {
          std::lock_guard lock(stateMutex_);
          if (state_.load() == CaptureState::StartingRecording) {
            clock_.Start(QpcNow());
            state_ = CaptureState::Recording;
            started = true;
          }
        }
        if (started) {
          keepPartial = true;
          Emit({CaptureEventKind::Started, CaptureOperation::Recording, scope,
                bounds, partialPath});
        }
      }
      if (!started) {
        if (sink.writer) {
          sink.writer->Finalize();
          sink.writer.Reset();
        }
        std::error_code ignored;
        std::filesystem::remove(partialPath, ignored);
        partialPath.clear();
        Complete({CaptureEventKind::Completed, CaptureOperation::Recording,
                  scope, bounds, {}, L"Recording canceled."});
        return;
      }

      auto frameBufferPool = std::make_shared<FrameBufferPool>(4);
      const std::size_t frameBytes =
          static_cast<std::size_t>(outputWidth) * outputHeight * 4;
      const auto frameInterval = RecordingTimestamp(1);
      const LONGLONG frameDuration =
          static_cast<LONGLONG>(frameInterval.count() / 100);
      auto nextFrame = std::chrono::steady_clock::now();
      bool finalizeAttempted = false;
      try {
        while (!stopRequested_ && !token.stop_requested()) {
          if (state_ == CaptureState::Paused) {
            std::unique_lock lock(stateMutex_);
            wake_.wait(lock, [&] {
              return stopRequested_.load() || token.stop_requested() ||
                     state_.load() != CaptureState::Paused;
            });
            nextFrame = std::chrono::steady_clock::now();
            continue;
          }
          for (auto& source : sources) {
            DrainLatestFrame(source, d3dDevice.Get(), d3dContext.Get());
          }
          auto framePixels = frameBufferPool->Acquire(frameBytes);
          ComposeFrame(sources, bounds, outputWidth, outputHeight, framePixels);
          LONGLONG sampleTime = 0;
          {
            std::lock_guard lock(stateMutex_);
            sampleTime = clock_.SampleTime(QpcNow());
          }
          WriteVideoFrame(sink, frameBufferPool, std::move(framePixels),
                          outputWidth, outputHeight, sampleTime, frameDuration);
          // Pace to the next frame slot. When encoding fell behind, skip the
          // missed slots instead of bursting frames to catch up; sample times
          // come from the capture clock, so playback speed stays correct.
          nextFrame += frameInterval;
          const auto now = std::chrono::steady_clock::now();
          if (nextFrame <= now) {
            nextFrame += ((now - nextFrame) / frameInterval + 1) * frameInterval;
          }
          std::unique_lock lock(stateMutex_);
          wake_.wait_until(lock, nextFrame, [&] {
            return stopRequested_.load() || token.stop_requested() ||
                   state_.load() == CaptureState::Paused;
          });
        }
        SetState(CaptureState::Stopping);
        finalizeAttempted = true;
        winrt::check_hresult(sink.writer->Finalize());
        sink.writer.Reset();
      } catch (...) {
        auto failure = std::current_exception();
        if (!finalizeAttempted && sink.writer) {
          try {
            sink.writer->Finalize();
          } catch (...) {
          }
        }
        sink.writer.Reset();
        std::rethrow_exception(failure);
      }
      if (!MoveFileExW(partialPath.c_str(), output.finalPath.c_str(),
                       MOVEFILE_WRITE_THROUGH)) {
        winrt::check_hresult(HRESULT_FROM_WIN32(GetLastError()));
      }
      partialPath.clear();
      Complete({CaptureEventKind::Completed, CaptureOperation::Recording,
                scope, bounds, output.finalPath, {},
                Elapsed(), false});
    } catch (...) {
      if (!keepPartial && !partialPath.empty()) {
        std::error_code ignored;
        std::filesystem::remove(partialPath, ignored);
        partialPath.clear();
      }
      Fail(CaptureOperation::Recording, scope, bounds, partialPath);
    }
  }

  std::mutex mutex_;  // guards worker_ and activeWorkers_
  std::condition_variable workerExitedCv_;
  int activeWorkers_ = 0;
  std::mutex callbackMutex_;
  std::recursive_mutex eventMutex_;
  std::mutex stateMutex_;  // guards state_ writes, context_, and clock_
  std::condition_variable wake_;
  Callback callback_;
  std::jthread worker_;
  std::atomic<CaptureState> state_ = CaptureState::Idle;
  std::atomic<bool> stopRequested_ = false;
  std::int64_t qpcFrequency_ = 1;
  RecordingClock clock_;
  Context context_;
};

CaptureService::CaptureService(Callback callback)
    : impl_(new Impl(std::move(callback))) {}
CaptureService::~CaptureService() { delete impl_; }
void CaptureService::SetCallback(Callback callback) {
  impl_->SetCallback(std::move(callback));
}
bool CaptureService::PrepareScreenshot(PixelRect sourceBounds,
                                       CaptureScope scope) {
  return impl_->PrepareScreenshot(sourceBounds, scope);
}
bool CaptureService::FinalizeScreenshot(
    std::shared_ptr<const screenshot::Draft> draft, screenshot::Rect crop,
    std::vector<screenshot::Annotation> annotations,
    screenshot::Destination destination) {
  return impl_->FinalizeScreenshot(std::move(draft), crop,
                                   std::move(annotations), destination);
}
bool CaptureService::CancelScreenshot() {
  return impl_->CancelScreenshot();
}
bool CaptureService::StartRecording(PixelRect bounds, CaptureScope scope) {
  return impl_->StartRecording(bounds, scope);
}
bool CaptureService::Pause() { return impl_->Pause(); }
bool CaptureService::Resume() { return impl_->Resume(); }
bool CaptureService::Stop() { return impl_->Stop(); }
void CaptureService::Shutdown() { impl_->Shutdown(); }
CaptureState CaptureService::State() const noexcept { return impl_->State(); }

}  // namespace feathercast::capture
