#pragma once

// WASAPI render sink for non-DSF audio. Calls are serialized by the plugin.
// GetOutputTime is answered from atomics written here, so the UI thread does
// not call into WASAPI.

#include <atomic>
#include <cstdint>
#include <string>

namespace mmb::plugin {

class WasapiSink {
public:
    struct Format {
        int rate = 0;
        int channels = 0;
        int bits = 0;
    };

    WasapiSink();
    ~WasapiSink();
    WasapiSink(const WasapiSink&) = delete;
    WasapiSink& operator=(const WasapiSink&) = delete;

    // `device_id` empty opens the Windows default render endpoint. When a
    // specific id cannot be opened, the default is used and `fell_back` is set.
    bool Open(const std::wstring& device_id, bool exclusive, const Format& format, int buffer_ms, int volume, int pan,
              bool* fell_back, std::string* error);
    void Close();
    bool IsOpen() const noexcept { return open_; }

    // 0 when every byte was accepted, 1 when the caller should retry.
    int Write(const char* data, int len);
    int CanWrite();
    // Previous pause state, 0 or 1.
    int Pause(int pause);
    void SetVolume(int volume);
    void SetPan(int pan);
    void Flush(int time_ms);

    int output_time_ms() const noexcept { return output_ms_.load(std::memory_order_relaxed); }
    int written_time_ms() const noexcept { return written_ms_.load(std::memory_order_relaxed); }
    // True once the buffer has emptied while not paused, after some audio was written.
    bool played_out() const noexcept { return played_out_.load(std::memory_order_relaxed) != 0; }

private:
    struct Engine;
    void Publish(std::uint32_t padding);
    void ApplyVolume();
    void ApplyPan();

    Engine* engine_ = nullptr;
    Format format_{};
    int volume_ = 255;
    int pan_ = 0;
    bool open_ = false;
    bool paused_ = false;
    bool exclusive_ = false;
    bool fell_back_volume_ = false;
    std::int64_t base_ms_ = 0;
    std::int64_t written_frames_ = 0;
    std::atomic<int> output_ms_{0};
    std::atomic<int> written_ms_{0};
    std::atomic<int> played_out_{0};
    bool wrote_audio_ = false;
};

}  // namespace mmb::plugin
