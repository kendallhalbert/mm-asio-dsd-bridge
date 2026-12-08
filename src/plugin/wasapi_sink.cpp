#include "plugin/wasapi_sink.hpp"

#include "common/text.hpp"

#include <audioclient.h>

#include <mmdeviceapi.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <memory>

namespace mmb::plugin {
namespace {

#ifndef AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM
#define AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM 0x80000000
#endif
#ifndef AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY
#define AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY 0x08000000
#endif

std::string Hresult(const char* action, HRESULT hr) {
    char code[16] = {};
    std::snprintf(code, sizeof(code), "0x%08lX", static_cast<unsigned long>(hr));
    return std::string(action) + " failed (" + code + ")";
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
    T** Put() {
        Reset();
        return &ptr_;
    }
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

int FrameBytes(const WasapiSink::Format& format) {
    return format.channels * (format.bits / 8);
}

// Copies `frames` and scales them by `gain` when the device has no volume control.
void CopyFrames(std::uint8_t* dest, const std::uint8_t* src, int frames, int channels, int bits, float gain) {
    const int bytes = frames * channels * (bits / 8);
    if (gain >= 0.999f) {
        std::memcpy(dest, src, static_cast<std::size_t>(bytes));
        return;
    }
    const auto scale = [gain](std::int32_t sample) {
        return static_cast<std::int32_t>(static_cast<float>(sample) * gain);
    };
    if (bits == 16) {
        auto* out = reinterpret_cast<std::int16_t*>(dest);
        const auto* in = reinterpret_cast<const std::int16_t*>(src);
        const int count = frames * channels;
        for (int index = 0; index < count; ++index) {
            out[index] = static_cast<std::int16_t>(scale(in[index]));
        }
        return;
    }
    if (bits == 32) {
        auto* out = reinterpret_cast<std::int32_t*>(dest);
        const auto* in = reinterpret_cast<const std::int32_t*>(src);
        const int count = frames * channels;
        for (int index = 0; index < count; ++index) {
            out[index] = scale(in[index]);
        }
        return;
    }
    // 24-bit, little-endian, packed.
    for (int index = 0; index < frames * channels; ++index) {
        const std::uint8_t* in = src + static_cast<std::ptrdiff_t>(index) * 3;
        std::int32_t sample = static_cast<std::int32_t>(in[0] | (in[1] << 8) | (in[2] << 16));
        if ((sample & 0x800000) != 0) {
            sample |= ~0xFFFFFF;
        }
        sample = scale(sample);
        std::uint8_t* out = dest + static_cast<std::ptrdiff_t>(index) * 3;
        out[0] = static_cast<std::uint8_t>(sample);
        out[1] = static_cast<std::uint8_t>(sample >> 8);
        out[2] = static_cast<std::uint8_t>(sample >> 16);
    }
}

}  // namespace

struct WasapiSink::Engine {
    ComPtr<IMMDevice> device;
    ComPtr<IAudioClient> client;
    ComPtr<IAudioRenderClient> render;
    ComPtr<ISimpleAudioVolume> volume;
    ComPtr<IAudioStreamVolume> stream;
    std::uint32_t buffer_frames = 0;
};

WasapiSink::WasapiSink() = default;

WasapiSink::~WasapiSink() {
    Close();
}

void WasapiSink::Publish(std::uint32_t padding) {
    const int frame = FrameBytes(format_);
    if (frame <= 0 || format_.rate <= 0) {
        return;
    }
    const std::int64_t played = written_frames_ > static_cast<std::int64_t>(padding)
                                    ? written_frames_ - static_cast<std::int64_t>(padding)
                                    : 0;
    const auto to_ms = [this](std::int64_t frames) {
        const std::int64_t ms = base_ms_ + frames * 1000 / format_.rate;
        return ms > 0x7FFFFFFF ? 0x7FFFFFFF : static_cast<int>(ms);
    };
    output_ms_.store(to_ms(played), std::memory_order_relaxed);
    written_ms_.store(to_ms(written_frames_), std::memory_order_relaxed);
    if (!paused_ && wrote_audio_ && padding == 0) {
        played_out_.store(1, std::memory_order_relaxed);
    }
}

void WasapiSink::ApplyVolume() {
    if (engine_ == nullptr || !engine_->volume) {
        return;
    }
    const float level = std::clamp(volume_, 0, 255) / 255.0f;
    engine_->volume->SetMasterVolume(level, nullptr);
}

void WasapiSink::ApplyPan() {
    if (engine_ == nullptr || !engine_->stream || format_.channels <= 0) {
        return;
    }
    const float pan = std::clamp(pan_, -128, 128) / 128.0f;
    const float left = pan > 0.0f ? 1.0f - pan : 1.0f;
    const float right = pan < 0.0f ? 1.0f + pan : 1.0f;
    const UINT32 channels = static_cast<UINT32>(format_.channels);
    for (UINT32 channel = 0; channel < channels; ++channel) {
        const float gain = (channel % 2 == 0) ? left : right;
        engine_->stream->SetChannelVolume(channel, gain);
    }
}

bool WasapiSink::Open(const std::wstring& device_id, bool exclusive, const Format& format, int /*buffer_ms*/, int volume,
                      int pan, bool* fell_back, std::string* error) {
    Close();
    if (fell_back != nullptr) {
        *fell_back = false;
    }
    if (format.rate <= 0 || format.channels <= 0 || format.channels > 8 ||
        (format.bits != 16 && format.bits != 24 && format.bits != 32)) {
        if (error != nullptr) {
            *error = "unsupported PCM format";
        }
        return false;
    }

    ComInit com;
    if (!com.ok()) {
        if (error != nullptr) {
            *error = "COM initialization failed";
        }
        return false;
    }

    ComPtr<IMMDeviceEnumerator> enumerator;
    HRESULT hr = ::CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, __uuidof(IMMDeviceEnumerator),
                                    reinterpret_cast<void**>(enumerator.Put()));
    if (FAILED(hr)) {
        if (error != nullptr) {
            *error = Hresult("creating the audio enumerator", hr);
        }
        return false;
    }

    auto engine = std::make_unique<Engine>();
    bool used_default = device_id.empty();
    if (!device_id.empty()) {
        hr = enumerator->GetDevice(device_id.c_str(), engine->device.Put());
        if (FAILED(hr)) {
            used_default = true;
            if (fell_back != nullptr) {
                *fell_back = true;
            }
        }
    }
    if (used_default) {
        hr = enumerator->GetDefaultAudioEndpoint(eRender, eConsole, engine->device.Put());
        if (FAILED(hr)) {
            if (error != nullptr) {
                *error = Hresult("opening the default playback device", hr);
            }
            return false;
        }
    }

    hr = engine->device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, reinterpret_cast<void**>(engine->client.Put()));
    if (FAILED(hr)) {
        if (error != nullptr) {
            *error = Hresult("activating the audio client", hr);
        }
        return false;
    }

    WAVEFORMATEX wave{};
    wave.wFormatTag = WAVE_FORMAT_PCM;
    wave.nChannels = static_cast<WORD>(format.channels);
    wave.nSamplesPerSec = static_cast<DWORD>(format.rate);
    wave.wBitsPerSample = static_cast<WORD>(format.bits);
    wave.nBlockAlign = static_cast<WORD>(FrameBytes(format));
    wave.nAvgBytesPerSec = wave.nBlockAlign * wave.nSamplesPerSec;

    const REFERENCE_TIME buffer = 5000000;  // 500 ms, in 100 ns units
    const DWORD shared_flags = AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY;
    if (exclusive) {
        hr = engine->client->Initialize(AUDCLNT_SHAREMODE_EXCLUSIVE, 0, buffer, buffer, &wave, nullptr);
    } else {
        hr = engine->client->Initialize(AUDCLNT_SHAREMODE_SHARED, shared_flags, buffer, 0, &wave, nullptr);
        if (FAILED(hr)) {
            hr = engine->client->Initialize(AUDCLNT_SHAREMODE_SHARED, 0, buffer, 0, &wave, nullptr);
        }
    }
    if (FAILED(hr)) {
        if (error != nullptr) {
            *error = Hresult(exclusive ? "opening the device in exclusive mode" : "opening the device in shared mode", hr);
        }
        return false;
    }

    hr = engine->client->GetBufferSize(&engine->buffer_frames);
    if (FAILED(hr) || engine->buffer_frames == 0) {
        if (error != nullptr) {
            *error = "the device reported no buffer";
        }
        return false;
    }
    hr = engine->client->GetService(__uuidof(IAudioRenderClient), reinterpret_cast<void**>(engine->render.Put()));
    if (FAILED(hr)) {
        if (error != nullptr) {
            *error = Hresult("getting the render client", hr);
        }
        return false;
    }
    engine->client->GetService(__uuidof(ISimpleAudioVolume), reinterpret_cast<void**>(engine->volume.Put()));
    engine->client->GetService(__uuidof(IAudioStreamVolume), reinterpret_cast<void**>(engine->stream.Put()));

    format_ = format;
    volume_ = volume;
    pan_ = pan;
    exclusive_ = exclusive;
    fell_back_volume_ = !engine->volume;
    engine_ = engine.release();
    ApplyVolume();
    ApplyPan();

    hr = engine_->client->Start();
    if (FAILED(hr)) {
        if (error != nullptr) {
            *error = Hresult("starting the audio client", hr);
        }
        Close();
        return false;
    }
    open_ = true;
    paused_ = false;
    played_out_.store(0, std::memory_order_relaxed);
    wrote_audio_ = false;
    written_frames_ = 0;
    base_ms_ = 0;
    Publish(0);
    return true;
}

void WasapiSink::Close() {
    if (engine_ != nullptr) {
        if (engine_->client) {
            engine_->client->Stop();
        }
        delete engine_;
        engine_ = nullptr;
    }
    open_ = false;
}

int WasapiSink::Write(const char* data, int len) {
    if (!open_ || engine_ == nullptr || data == nullptr || len <= 0) {
        return 0;
    }
    const int frame = FrameBytes(format_);
    if (frame <= 0 || len % frame != 0) {
        return 1;
    }
    const UINT32 frames = static_cast<UINT32>(len / frame);
    UINT32 padding = 0;
    if (FAILED(engine_->client->GetCurrentPadding(&padding))) {
        return 1;
    }
    if (padding > engine_->buffer_frames || engine_->buffer_frames - padding < frames) {
        return 1;
    }
    BYTE* dest = nullptr;
    if (FAILED(engine_->render->GetBuffer(frames, &dest)) || dest == nullptr) {
        return 1;
    }
    const float gain = fell_back_volume_ ? std::clamp(volume_, 0, 255) / 255.0f : 1.0f;
    CopyFrames(dest, reinterpret_cast<const std::uint8_t*>(data), static_cast<int>(frames), format_.channels, format_.bits, gain);
    if (FAILED(engine_->render->ReleaseBuffer(frames, 0))) {
        return 1;
    }
    written_frames_ += frames;
    wrote_audio_ = true;
    played_out_.store(0, std::memory_order_relaxed);
    Publish(padding + frames);
    return 0;
}

int WasapiSink::CanWrite() {
    if (!open_ || engine_ == nullptr) {
        return 0;
    }
    UINT32 padding = 0;
    if (FAILED(engine_->client->GetCurrentPadding(&padding))) {
        return 0;
    }
    Publish(padding);
    const UINT32 available = padding < engine_->buffer_frames ? engine_->buffer_frames - padding : 0;
    const std::uint64_t bytes = static_cast<std::uint64_t>(available) * static_cast<unsigned>(FrameBytes(format_));
    return bytes > 0x7FFFFFFF ? 0x7FFFFFFF : static_cast<int>(bytes);
}

int WasapiSink::Pause(int pause) {
    const int previous = paused_ ? 1 : 0;
    if (!open_ || engine_ == nullptr) {
        paused_ = pause != 0;
        return previous;
    }
    const bool want = pause != 0;
    if (want == paused_) {
        return previous;
    }
    if (want) {
        engine_->client->Stop();
    } else if (FAILED(engine_->client->Start())) {
        return previous;
    }
    paused_ = want;
    if (!paused_) {
        played_out_.store(0, std::memory_order_relaxed);
    }
    return previous;
}

void WasapiSink::SetVolume(int volume) {
    volume_ = volume;
    ApplyVolume();
}

void WasapiSink::SetPan(int pan) {
    pan_ = pan;
    ApplyPan();
}

void WasapiSink::Flush(int time_ms) {
    if (!open_ || engine_ == nullptr) {
        base_ms_ = time_ms;
        return;
    }
    engine_->client->Stop();
    engine_->client->Reset();
    written_frames_ = 0;
    wrote_audio_ = false;
    played_out_.store(0, std::memory_order_relaxed);
    base_ms_ = time_ms < 0 ? 0 : time_ms;
    Publish(0);
    if (!paused_) {
        engine_->client->Start();
    }
}

}  // namespace mmb::plugin
