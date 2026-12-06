#pragma once

// A scripted IASIO driver for tests. It plays nothing: its own thread calls
// bufferSwitch on a timer, like a real driver's interrupt thread, and records
// every byte the host wrote so a test can inspect the stream a DAC would have
// received. Every call is logged so tests can assert the negotiation order.

#include "common/asio_defs.hpp"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include <mmsystem.h>

namespace mmb_test {

struct FakeScript {
    bool init_ok = true;
    std::string error_message = "fake driver error";
    long outputs = 2;

    bool can_do_dsd = true;                       // kAsioCanDoIoFormat(DSD)
    ASIOError set_dsd_result = ASE_SUCCESS;       // kAsioSetIoFormat(DSD)
    ASIOSampleType dsd_type = ASIOSTDSDInt8LSB1;  // reported after the switch to DSD
    ASIOSampleType pcm_type = ASIOSTInt32LSB;
    std::set<double> dsd_rates = {2822400, 5644800, 11289600, 22579200};
    std::set<double> pcm_rates = {44100, 48000, 88200, 96000, 176400, 192000, 352800, 384000, 705600, 1411200};
    bool wrong_rate_after_set = false;  // getSampleRate lies

    long buffer_min = 128;
    long buffer_max = 8192;
    long buffer_preferred = 1024;
    long buffer_granularity = 8;
    ASIOError create_buffers_result = ASE_OK;
    long output_latency = 0;  // 0: twice the buffer size
    bool output_ready = false;
    ASIOError start_result = ASE_OK;
    unsigned tick_ms = 1;  // time between bufferSwitch calls
};

struct FakeState {
    FakeScript script;

    std::mutex mutex;
    std::vector<std::string> calls;                  // in order
    std::vector<std::vector<std::uint8_t>> captured;  // per channel, everything played
    std::atomic<int> released{0};
    std::atomic<int> created{0};
    std::atomic<int> buffer_switches{0};

    // Live driver state, read by tests after the fact.
    std::atomic<int> io_format{0};  // 0 PCM, 1 DSD
    std::atomic<double> rate{0};
    std::atomic<bool> running{false};
    ASIOCallbacks callbacks = {};
    long buffer_size = 0;

    void Log(const std::string& call) {
        std::lock_guard<std::mutex> lock(mutex);
        calls.push_back(call);
    }
    std::vector<std::string> Calls() {
        std::lock_guard<std::mutex> lock(mutex);
        return calls;
    }
    bool Called(const std::string& call) {
        for (const std::string& entry : Calls()) {
            if (entry == call) {
                return true;
            }
        }
        return false;
    }
    int IndexOf(const std::string& call) {
        const std::vector<std::string> list = Calls();
        for (std::size_t index = 0; index < list.size(); ++index) {
            if (list[index] == call) {
                return static_cast<int>(index);
            }
        }
        return -1;
    }
    std::vector<std::uint8_t> Captured(std::size_t channel) {
        std::lock_guard<std::mutex> lock(mutex);
        return channel < captured.size() ? captured[channel] : std::vector<std::uint8_t>{};
    }
};

inline std::size_t PcmBytes(ASIOSampleType type) {
    return type == ASIOSTInt24LSB || type == ASIOSTInt24MSB ? 3 : type == ASIOSTInt16LSB || type == ASIOSTInt16MSB ? 2 : 4;
}

class FakeAsioDriver final : public IASIO {
public:
    explicit FakeAsioDriver(std::shared_ptr<FakeState> state) : state_(std::move(state)) {
        state_->created.fetch_add(1);
    }

    // --- IUnknown ---
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** object) override {
        if (object == nullptr) {
            return E_POINTER;
        }
        if (IsEqualIID(riid, __uuidof(IUnknown))) {
            *object = static_cast<IUnknown*>(this);
            AddRef();
            return S_OK;
        }
        *object = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return static_cast<ULONG>(++refs_); }
    ULONG STDMETHODCALLTYPE Release() override {
        const long left = --refs_;
        if (left == 0) {
            StopThread();
            state_->released.fetch_add(1);
            delete this;
        }
        return static_cast<ULONG>(left);
    }

    // --- IASIO ---
    ASIOBool init(void*) override {
        state_->Log("init");
        return state_->script.init_ok ? ASIOTrue : ASIOFalse;
    }
    void getDriverName(char* name) override { strcpy_s(name, 32, "Fake ASIO"); }
    long getDriverVersion() override { return 1; }
    void getErrorMessage(char* text) override { strncpy_s(text, 124, state_->script.error_message.c_str(), _TRUNCATE); }

    ASIOError start() override {
        state_->Log("start");
        if (state_->script.start_result != ASE_OK) {
            return state_->script.start_result;
        }
        state_->running = true;
        thread_ = std::thread([this] { Run(); });
        return ASE_OK;
    }
    ASIOError stop() override {
        state_->Log("stop");
        StopThread();
        return ASE_OK;
    }
    ASIOError getChannels(long* inputs, long* outputs) override {
        *inputs = 0;
        *outputs = state_->script.outputs;
        return ASE_OK;
    }
    ASIOError getLatencies(long* input, long* output) override {
        *input = 0;
        *output = state_->script.output_latency != 0 ? state_->script.output_latency : 2 * state_->buffer_size;
        return ASE_OK;
    }
    ASIOError getBufferSize(long* min, long* max, long* preferred, long* granularity) override {
        *min = state_->script.buffer_min;
        *max = state_->script.buffer_max;
        *preferred = state_->script.buffer_preferred;
        *granularity = state_->script.buffer_granularity;
        return ASE_OK;
    }
    ASIOError canSampleRate(ASIOSampleRate rate) override {
        state_->Log("canSampleRate:" + std::to_string(static_cast<long long>(rate)));
        const std::set<double>& rates = state_->io_format == 1 ? state_->script.dsd_rates : state_->script.pcm_rates;
        return rates.count(rate) != 0 ? ASE_OK : ASE_NoClock;
    }
    ASIOError getSampleRate(ASIOSampleRate* rate) override {
        *rate = state_->script.wrong_rate_after_set ? 44100.0 : state_->rate.load();
        return ASE_OK;
    }
    ASIOError setSampleRate(ASIOSampleRate rate) override {
        state_->Log("setSampleRate:" + std::to_string(static_cast<long long>(rate)));
        const std::set<double>& rates = state_->io_format == 1 ? state_->script.dsd_rates : state_->script.pcm_rates;
        if (rates.count(rate) == 0) {
            return ASE_NoClock;
        }
        state_->rate = rate;
        return ASE_OK;
    }
    ASIOError getClockSources(ASIOClockSource*, long*) override { return ASE_NotPresent; }
    ASIOError setClockSource(long) override { return ASE_NotPresent; }
    ASIOError getSamplePosition(ASIOSamples*, ASIOTimeStamp*) override { return ASE_NotPresent; }
    ASIOError getChannelInfo(ASIOChannelInfo* info) override {
        state_->Log("getChannelInfo");
        if (info->isInput != ASIOFalse || info->channel < 0 || info->channel >= state_->script.outputs) {
            return ASE_InvalidParameter;
        }
        info->isActive = ASIOFalse;
        info->channelGroup = 0;
        info->type = state_->io_format == 1 ? state_->script.dsd_type : state_->script.pcm_type;
        strcpy_s(info->name, "Fake out");
        return ASE_OK;
    }
    ASIOError createBuffers(ASIOBufferInfo* infos, long channels, long buffer_size, ASIOCallbacks* callbacks) override {
        state_->Log("createBuffers:" + std::to_string(buffer_size));
        if (state_->script.create_buffers_result != ASE_OK) {
            return state_->script.create_buffers_result;
        }
        state_->callbacks = *callbacks;
        state_->buffer_size = buffer_size;
        const std::size_t bytes =
            state_->io_format == 1 ? static_cast<std::size_t>(buffer_size / 8)
                                   : static_cast<std::size_t>(buffer_size) * PcmBytes(state_->script.pcm_type);
        buffer_bytes_ = bytes;
        storage_.assign(static_cast<std::size_t>(channels) * 2, std::vector<std::uint8_t>(bytes, 0));
        channels_ = static_cast<std::size_t>(channels);
        for (long channel = 0; channel < channels; ++channel) {
            infos[channel].buffers[0] = storage_[static_cast<std::size_t>(channel) * 2].data();
            infos[channel].buffers[1] = storage_[static_cast<std::size_t>(channel) * 2 + 1].data();
        }
        {
            std::lock_guard<std::mutex> lock(state_->mutex);
            state_->captured.assign(channels_, {});
        }
        return ASE_OK;
    }
    ASIOError disposeBuffers() override {
        state_->Log("disposeBuffers");
        StopThread();
        storage_.clear();
        return ASE_OK;
    }
    ASIOError controlPanel() override { return ASE_OK; }
    ASIOError future(long selector, void* opt) override {
        auto* format = static_cast<ASIOIoFormat*>(opt);
        switch (selector) {
        case kAsioCanDoIoFormat:
            state_->Log(format->FormatType == kASIODSDFormat ? "CanDoIoFormat:DSD" : "CanDoIoFormat:PCM");
            if (format->FormatType == kASIODSDFormat) {
                return state_->script.can_do_dsd ? ASE_SUCCESS : ASE_NotPresent;
            }
            return ASE_SUCCESS;
        case kAsioSetIoFormat:
            state_->Log(format->FormatType == kASIODSDFormat ? "SetIoFormat:DSD" : "SetIoFormat:PCM");
            if (format->FormatType == kASIODSDFormat) {
                if (state_->script.set_dsd_result == ASE_SUCCESS) {
                    state_->io_format = 1;
                }
                return state_->script.set_dsd_result;
            }
            state_->io_format = 0;
            return ASE_SUCCESS;
        case kAsioGetIoFormat:
            format->FormatType = state_->io_format;
            return ASE_SUCCESS;
        default:
            return ASE_NotPresent;
        }
    }
    ASIOError outputReady() override {
        return state_->script.output_ready ? ASE_OK : ASE_NotPresent;
    }

    // Lets a test raise driver-to-host messages from the "driver thread".
    static long RaiseMessage(FakeState& state, long selector, long value) {
        return state.callbacks.asioMessage(selector, value, nullptr, nullptr);
    }

private:
    void StopThread() {
        state_->running = false;
        if (thread_.joinable()) {
            thread_.join();
        }
    }

    // The driver's interrupt thread: play buffer (tick & 1), then ask the host
    // to refill it. The host pre-filled both halves before start(), so the
    // captured stream is the exact byte sequence a DAC would have received.
    void Run() {
        ::timeBeginPeriod(1);
        for (unsigned tick = 0; state_->running.load(); ++tick) {
            const std::size_t half = tick & 1u;
            {
                std::lock_guard<std::mutex> lock(state_->mutex);
                for (std::size_t channel = 0; channel < channels_; ++channel) {
                    const std::vector<std::uint8_t>& buffer = storage_[channel * 2 + half];
                    state_->captured[channel].insert(state_->captured[channel].end(), buffer.begin(), buffer.end());
                }
            }
            state_->callbacks.bufferSwitch(static_cast<long>(half), ASIOFalse);
            state_->buffer_switches.fetch_add(1);
            std::this_thread::sleep_for(std::chrono::milliseconds(state_->script.tick_ms));
        }
        ::timeEndPeriod(1);
    }

    std::shared_ptr<FakeState> state_;
    std::atomic<long> refs_{1};
    std::thread thread_;
    std::vector<std::vector<std::uint8_t>> storage_;
    std::size_t buffer_bytes_ = 0;
    std::size_t channels_ = 0;
};

}  // namespace mmb_test
