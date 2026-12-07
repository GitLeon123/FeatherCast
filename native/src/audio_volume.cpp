#include "audio_volume.hpp"

#include <windows.h>
#include <endpointvolume.h>
#include <propkey.h>
#include <functiondiscoverykeys_devpkey.h>
#include <mmdeviceapi.h>
#include <objbase.h>
#include <propsys.h>
#include <wrl/client.h>

#include <atomic>
#include <utility>

namespace feathercast::audio {
namespace {

using Microsoft::WRL::ComPtr;

// Lock-free dirty flags written by Core Audio MTA callback threads and read on
// the UI thread. Keeping callbacks mutex-free avoids deadlocks when
// Unregister* waits for an in-flight callback to return.
std::atomic<bool> deviceDirty{true};
std::atomic<bool> volumeDirty{true};
std::atomic<bool> nameDirty{true};

class VolumeCallback final : public IAudioEndpointVolumeCallback {
 public:
  STDMETHODIMP QueryInterface(REFIID riid, void** ppv) override {
    if (!ppv) return E_POINTER;
    if (riid == __uuidof(IUnknown) ||
        riid == __uuidof(IAudioEndpointVolumeCallback)) {
      *ppv = static_cast<IAudioEndpointVolumeCallback*>(this);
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
    if (remaining == 0) delete this;
    return remaining;
  }

  STDMETHODIMP OnNotify(PAUDIO_VOLUME_NOTIFICATION_DATA) override {
    volumeDirty.store(true, std::memory_order_release);
    return S_OK;
  }

 private:
  std::atomic<ULONG> refCount_{1};
};

class NotificationClient final : public IMMNotificationClient {
 public:
  STDMETHODIMP QueryInterface(REFIID riid, void** ppv) override {
    if (!ppv) return E_POINTER;
    if (riid == __uuidof(IUnknown) || riid == __uuidof(IMMNotificationClient)) {
      *ppv = static_cast<IMMNotificationClient*>(this);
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
    if (remaining == 0) delete this;
    return remaining;
  }

  STDMETHODIMP OnDeviceStateChanged(LPCWSTR, DWORD) override {
    deviceDirty.store(true, std::memory_order_release);
    volumeDirty.store(true, std::memory_order_release);
    nameDirty.store(true, std::memory_order_release);
    return S_OK;
  }

  STDMETHODIMP OnDeviceAdded(LPCWSTR) override { return S_OK; }

  STDMETHODIMP OnDeviceRemoved(LPCWSTR) override {
    deviceDirty.store(true, std::memory_order_release);
    volumeDirty.store(true, std::memory_order_release);
    nameDirty.store(true, std::memory_order_release);
    return S_OK;
  }

  STDMETHODIMP OnDefaultDeviceChanged(EDataFlow flow, ERole role,
                                      LPCWSTR) override {
    if (flow == eRender && role == eConsole) {
      deviceDirty.store(true, std::memory_order_release);
      volumeDirty.store(true, std::memory_order_release);
      nameDirty.store(true, std::memory_order_release);
    }
    return S_OK;
  }

  STDMETHODIMP OnPropertyValueChanged(LPCWSTR, const PROPERTYKEY key) override {
    if (key.pid == PKEY_Device_FriendlyName.pid &&
        IsEqualGUID(key.fmtid, PKEY_Device_FriendlyName.fmtid)) {
      nameDirty.store(true, std::memory_order_release);
    }
    return S_OK;
  }

 private:
  std::atomic<ULONG> refCount_{1};
};

struct CachedAudioState {
  ComPtr<IAudioEndpointVolume> endpoint;
  ComPtr<IMMDevice> device;
  ComPtr<IMMDeviceEnumerator> enumerator;
  ComPtr<IAudioEndpointVolumeCallback> volumeCallback;
  ComPtr<IMMNotificationClient> notificationClient;
  std::wstring endpointId;
  std::wstring deviceName;
  int percent = 0;
  bool muted = false;
  bool hasVolume = false;
  bool volumeCallbackRegistered = false;
  bool notificationRegistered = false;

  void UnregisterVolumeCallback() {
    if (volumeCallbackRegistered && endpoint && volumeCallback) {
      endpoint->UnregisterControlChangeNotify(volumeCallback.Get());
    }
    volumeCallbackRegistered = false;
    volumeCallback.Reset();
  }

  void Reset() {
    UnregisterVolumeCallback();
    if (notificationRegistered && enumerator && notificationClient) {
      enumerator->UnregisterEndpointNotificationCallback(
          notificationClient.Get());
    }
    notificationRegistered = false;
    notificationClient.Reset();
    endpoint.Reset();
    device.Reset();
    enumerator.Reset();
    endpointId.clear();
    deviceName.clear();
    percent = 0;
    muted = false;
    hasVolume = false;
    deviceDirty.store(true, std::memory_order_release);
    volumeDirty.store(true, std::memory_order_release);
    nameDirty.store(true, std::memory_order_release);
  }

  ~CachedAudioState() {
    if (!endpoint && !device && !enumerator && !volumeCallback &&
        !notificationClient) {
      return;
    }
    APTTYPE aptType{};
    APTTYPEQUALIFIER aptQualifier{};
    if (SUCCEEDED(CoGetApartmentType(&aptType, &aptQualifier))) {
      Reset();
    } else {
      // COM was already uninitialized on process exit; releasing COM proxies
      // after CoUninitialize can crash inside combase/audioses.
      endpoint.Detach();
      device.Detach();
      enumerator.Detach();
      volumeCallback.Detach();
      notificationClient.Detach();
    }
  }
};

CachedAudioState cached;
bool endpointCacheEnabled = false;

struct EndpointInfo {
  ComPtr<IMMDeviceEnumerator> enumerator;
  ComPtr<IMMDevice> device;
  ComPtr<IAudioEndpointVolume> volume;
  std::wstring id;
  bool cachedMetadata = false;
};

void ResetCachedEndpoint() { cached.Reset(); }

std::wstring DeviceFriendlyName(IMMDevice* device) {
  if (!device) return {};
  ComPtr<IPropertyStore> store;
  if (FAILED(device->OpenPropertyStore(STGM_READ, store.GetAddressOf()))) {
    return {};
  }

  PROPVARIANT value;
  PropVariantInit(&value);
  std::wstring name;
  if (SUCCEEDED(store->GetValue(PKEY_Device_FriendlyName, &value))) {
    if (value.vt == VT_LPWSTR && value.pwszVal) {
      name = value.pwszVal;
    } else if (value.vt == VT_BSTR && value.bstrVal) {
      name = value.bstrVal;
    }
  }
  PropVariantClear(&value);
  return name;
}

void EnsureVolumeCallbackRegistered() {
  if (!endpointCacheEnabled || !cached.endpoint ||
      cached.volumeCallbackRegistered) {
    return;
  }
  ComPtr<IAudioEndpointVolumeCallback> callback;
  callback.Attach(new VolumeCallback());
  if (SUCCEEDED(cached.endpoint->RegisterControlChangeNotify(callback.Get()))) {
    cached.volumeCallback = std::move(callback);
    cached.volumeCallbackRegistered = true;
  }
}

std::optional<EndpointInfo> DefaultOutputEndpointInfo() {
  if (endpointCacheEnabled && cached.endpoint && cached.device &&
      cached.enumerator && cached.notificationRegistered &&
      !deviceDirty.load(std::memory_order_acquire)) {
    EnsureVolumeCallbackRegistered();
    return EndpointInfo{cached.enumerator, cached.device, cached.endpoint,
                        cached.endpointId, true};
  }

  if (endpointCacheEnabled) {
    static_cast<void>(deviceDirty.exchange(false, std::memory_order_acq_rel));
  }

  ComPtr<IMMDeviceEnumerator> enumerator;
  if (endpointCacheEnabled && cached.enumerator) {
    enumerator = cached.enumerator;
  } else if (FAILED(CoCreateInstance(
                 __uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                 IID_PPV_ARGS(enumerator.GetAddressOf())))) {
    ResetCachedEndpoint();
    return std::nullopt;
  }

  if (endpointCacheEnabled && !cached.notificationRegistered) {
    ComPtr<IMMNotificationClient> client;
    client.Attach(new NotificationClient());
    if (SUCCEEDED(enumerator->RegisterEndpointNotificationCallback(
            client.Get()))) {
      cached.enumerator = enumerator;
      cached.notificationClient = std::move(client);
      cached.notificationRegistered = true;
    }
  }

  ComPtr<IMMDevice> device;
  if (FAILED(enumerator->GetDefaultAudioEndpoint(eRender, eConsole,
                                                 device.GetAddressOf()))) {
    ResetCachedEndpoint();
    return std::nullopt;
  }

  std::wstring id;
  LPWSTR rawId = nullptr;
  if (SUCCEEDED(device->GetId(&rawId)) && rawId) {
    id = rawId;
  }
  CoTaskMemFree(rawId);
  if (endpointCacheEnabled && cached.endpoint && cached.device &&
      !id.empty() && id == cached.endpointId) {
    if (nameDirty.exchange(false, std::memory_order_acq_rel)) {
      cached.deviceName = DeviceFriendlyName(cached.device.Get());
    }
    EnsureVolumeCallbackRegistered();
    return EndpointInfo{enumerator, cached.device, cached.endpoint, id, true};
  }

  ComPtr<IAudioEndpointVolume> volume;
  if (FAILED(device->Activate(__uuidof(IAudioEndpointVolume), CLSCTX_ALL,
                              nullptr, reinterpret_cast<void**>(
                                           volume.GetAddressOf())))) {
    ResetCachedEndpoint();
    return std::nullopt;
  }
  if (endpointCacheEnabled) {
    cached.UnregisterVolumeCallback();
    cached.enumerator = enumerator;
    cached.device = device;
    cached.endpoint = volume;
    cached.endpointId = id;
    static_cast<void>(nameDirty.exchange(false, std::memory_order_acq_rel));
    cached.deviceName = DeviceFriendlyName(device.Get());
    cached.hasVolume = false;
    volumeDirty.store(true, std::memory_order_release);
    EnsureVolumeCallbackRegistered();
    return EndpointInfo{std::move(enumerator), std::move(device),
                        std::move(volume), std::move(id), true};
  }
  return EndpointInfo{std::move(enumerator), std::move(device),
                       std::move(volume), std::move(id), false};
}

}  // namespace

std::optional<DefaultOutputState> ReadDefaultOutputState() {
  if (endpointCacheEnabled && cached.endpoint && cached.device &&
      cached.hasVolume && cached.notificationRegistered &&
      cached.volumeCallbackRegistered &&
      !deviceDirty.load(std::memory_order_acquire) &&
      !volumeDirty.load(std::memory_order_acquire)) {
    if (nameDirty.exchange(false, std::memory_order_acq_rel)) {
      cached.deviceName = DeviceFriendlyName(cached.device.Get());
    }
    return DefaultOutputState{cached.percent, cached.muted, cached.deviceName};
  }

  const auto endpoint = DefaultOutputEndpointInfo();
  if (!endpoint) return std::nullopt;

  if (endpointCacheEnabled) {
    static_cast<void>(volumeDirty.exchange(false, std::memory_order_acq_rel));
  }
  float scalar = 0.0f;
  BOOL muted = FALSE;
  if (FAILED(endpoint->volume->GetMasterVolumeLevelScalar(&scalar)) ||
      FAILED(endpoint->volume->GetMute(&muted))) {
    ResetCachedEndpoint();
    return std::nullopt;
  }

  const int percent =
      ClampPercent(static_cast<int>(std::lround(scalar * 100.0f)));
  const bool isMuted = muted != FALSE;
  if (endpoint->cachedMetadata) {
    if (nameDirty.exchange(false, std::memory_order_acq_rel)) {
      cached.deviceName = DeviceFriendlyName(endpoint->device.Get());
    }
    cached.percent = percent;
    cached.muted = isMuted;
    cached.hasVolume = true;
    return DefaultOutputState{percent, isMuted, cached.deviceName};
  }
  return DefaultOutputState{percent, isMuted,
                            DeviceFriendlyName(endpoint->device.Get())};
}

bool SetDefaultOutputVolumePercent(int percent) {
  const auto endpoint = DefaultOutputEndpointInfo();
  if (!endpoint) return false;
  const float scalar = static_cast<float>(ClampPercent(percent)) / 100.0f;
  const bool succeeded = SUCCEEDED(
      endpoint->volume->SetMasterVolumeLevelScalar(scalar, nullptr));
  if (!succeeded) {
    ResetCachedEndpoint();
  } else if (endpointCacheEnabled) {
    volumeDirty.store(true, std::memory_order_release);
  }
  return succeeded;
}

bool StepDefaultOutputVolume(bool increase) {
  const auto endpoint = DefaultOutputEndpointInfo();
  if (!endpoint) return false;
  const bool succeeded = SUCCEEDED(
      increase ? endpoint->volume->VolumeStepUp(nullptr)
               : endpoint->volume->VolumeStepDown(nullptr));
  if (!succeeded) {
    ResetCachedEndpoint();
  } else if (endpointCacheEnabled) {
    volumeDirty.store(true, std::memory_order_release);
  }
  return succeeded;
}

bool SetDefaultOutputMute(bool muted) {
  const auto endpoint = DefaultOutputEndpointInfo();
  if (!endpoint) return false;
  const bool succeeded = SUCCEEDED(
      endpoint->volume->SetMute(muted ? TRUE : FALSE, nullptr));
  if (!succeeded) {
    ResetCachedEndpoint();
  } else if (endpointCacheEnabled) {
    volumeDirty.store(true, std::memory_order_release);
  }
  return succeeded;
}

bool ToggleDefaultOutputMute() {
  const auto endpoint = DefaultOutputEndpointInfo();
  if (!endpoint) return false;

  BOOL muted = FALSE;
  if (FAILED(endpoint->volume->GetMute(&muted))) {
    ResetCachedEndpoint();
    return false;
  }
  const bool succeeded =
      SUCCEEDED(endpoint->volume->SetMute(muted == FALSE, nullptr));
  if (!succeeded) {
    ResetCachedEndpoint();
  } else if (endpointCacheEnabled) {
    volumeDirty.store(true, std::memory_order_release);
  }
  return succeeded;
}

void SetDefaultOutputEndpointCacheEnabled(bool enabled) {
  endpointCacheEnabled = enabled;
  if (!enabled) ResetCachedEndpoint();
}

}  // namespace feathercast::audio
