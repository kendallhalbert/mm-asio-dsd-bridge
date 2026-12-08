#include "plugin/wasapi_devices.hpp"

#include "common/text.hpp"

#include <mmdeviceapi.h>

#include <functiondiscoverykeys_devpkey.h>

#include <propvarutil.h>

namespace mmb::plugin {
namespace {

std::string WideProperty(IPropertyStore& store, const PROPERTYKEY& key) {
    PROPVARIANT value;
    PropVariantInit(&value);
    std::string text;
    if (SUCCEEDED(store.GetValue(key, &value)) && value.vt == VT_LPWSTR && value.pwszVal != nullptr) {
        text = mmb::Utf8FromWide(value.pwszVal);
    }
    PropVariantClear(&value);
    return text;
}

class ComInit {
public:
    ComInit() {
        const HRESULT hr = ::CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        own_ = SUCCEEDED(hr);
        ok_ = own_ || hr == RPC_E_CHANGED_MODE;
    }
    ~ComInit() {
        if (own_) {
            ::CoUninitialize();
        }
    }
    ComInit(const ComInit&) = delete;
    ComInit& operator=(const ComInit&) = delete;
    bool ok() const noexcept { return ok_; }

private:
    bool own_ = false;
    bool ok_ = false;
};

template <typename T>
class ComPtr {
public:
    ComPtr() = default;
    ~ComPtr() { Reset(); }
    ComPtr(const ComPtr&) = delete;
    ComPtr& operator=(const ComPtr&) = delete;
    T** Put() { Reset(); return &ptr_; }
    T* Get() const noexcept { return ptr_; }
    T* operator->() const noexcept { return ptr_; }
    explicit operator bool() const noexcept { return ptr_ != nullptr; }
    void Reset() {
        if (ptr_ != nullptr) {
            ptr_->Release();
            ptr_ = nullptr;
        }
    }

private:
    T* ptr_ = nullptr;
};

}  // namespace

std::vector<WasapiEndpoint> EnumerateRenderDevices(std::string* error) {
    std::vector<WasapiEndpoint> devices;
    ComInit com;
    if (!com.ok()) {
        if (error != nullptr) {
            *error = "COM initialization failed";
        }
        return devices;
    }

    ComPtr<IMMDeviceEnumerator> enumerator;
    HRESULT hr = ::CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, __uuidof(IMMDeviceEnumerator),
                                    reinterpret_cast<void**>(enumerator.Put()));
    if (FAILED(hr)) {
        if (error != nullptr) {
            *error = "the audio device enumerator could not be created";
        }
        return devices;
    }

    std::wstring default_id;
    ComPtr<IMMDevice> default_device;
    if (SUCCEEDED(enumerator->GetDefaultAudioEndpoint(eRender, eConsole, default_device.Put()))) {
        wchar_t* raw = nullptr;
        if (SUCCEEDED(default_device->GetId(&raw)) && raw != nullptr) {
            default_id = raw;
            ::CoTaskMemFree(raw);
        }
    }

    ComPtr<IMMDeviceCollection> collection;
    hr = enumerator->EnumAudioEndpoints(eRender, DEVICE_STATE_ACTIVE, collection.Put());
    if (FAILED(hr)) {
        if (error != nullptr) {
            *error = "the render endpoints could not be listed";
        }
        return devices;
    }

    UINT count = 0;
    collection->GetCount(&count);
    devices.reserve(count);
    for (UINT index = 0; index < count; ++index) {
        ComPtr<IMMDevice> device;
        if (FAILED(collection->Item(index, device.Put()))) {
            continue;
        }
        wchar_t* raw = nullptr;
        if (FAILED(device->GetId(&raw)) || raw == nullptr) {
            continue;
        }
        WasapiEndpoint endpoint;
        endpoint.id = mmb::Utf8FromWide(raw);
        endpoint.is_default = default_id == raw;
        ::CoTaskMemFree(raw);

        ComPtr<IPropertyStore> store;
        if (SUCCEEDED(device->OpenPropertyStore(STGM_READ, store.Put()))) {
            endpoint.name = WideProperty(*store.Get(), PKEY_Device_FriendlyName);
        }
        if (endpoint.name.empty()) {
            endpoint.name = endpoint.id;
        }
        devices.push_back(std::move(endpoint));
    }
    return devices;
}

}  // namespace mmb::plugin
