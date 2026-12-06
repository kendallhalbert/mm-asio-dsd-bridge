#include "host/asio_engine.hpp"

#include <windows.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <utility>

namespace mmb::host {
namespace {

// The ASIO callbacks are plain C functions, so they find the engine through
// this pointer. One engine plays at a time.
std::atomic<AsioEngine*> g_active{nullptr};

void BufferSwitch(long index, ASIOBool /*direct_process*/) {
    if (AsioEngine* engine = g_active.load(std::memory_order_acquire)) {
        engine->OnBufferSwitch(index);
    }
}

ASIOTime* BufferSwitchTimeInfo(ASIOTime* params, long index, ASIOBool /*direct_process*/) {
    if (AsioEngine* engine = g_active.load(std::memory_order_acquire)) {
        engine->OnBufferSwitch(index);
    }
    return params;
}

void SampleRateDidChange(ASIOSampleRate rate) {
    if (AsioEngine* engine = g_active.load(std::memory_order_acquire)) {
        engine->OnSampleRateChanged(rate);
    }
}

long AsioMessage(long selector, long value, void* /*message*/, double* /*opt*/) {
    if (AsioEngine* engine = g_active.load(std::memory_order_acquire)) {
        return engine->OnAsioMessage(selector, value);
    }
    return 0;
}

std::string Hex(long value) {
    char text[16] = {};
    std::snprintf(text, sizeof(text), "0x%lX", static_cast<unsigned long>(value));
    return text;
}

std::uint64_t UnitsPerSecond(const DsfInfo& info, bool native) {
    return native ? info.sample_frequency / 8u : info.sample_frequency / 16u;
}

}  // namespace

const char* AsioSampleTypeName(long type) noexcept {
    switch (type) {
    case ASIOSTInt16MSB: return "Int16MSB";
    case ASIOSTInt24MSB: return "Int24MSB";
    case ASIOSTInt32MSB: return "Int32MSB";
    case ASIOSTFloat32MSB: return "Float32MSB";
    case ASIOSTFloat64MSB: return "Float64MSB";
    case ASIOSTInt16LSB: return "Int16LSB";
    case ASIOSTInt24LSB: return "Int24LSB";
    case ASIOSTInt32LSB: return "Int32LSB";
    case ASIOSTFloat32LSB: return "Float32LSB";
    case ASIOSTFloat64LSB: return "Float64LSB";
    case ASIOSTDSDInt8LSB1: return "DSDInt8LSB1";
    case ASIOSTDSDInt8MSB1: return "DSDInt8MSB1";
    case ASIOSTDSDInt8NER8: return "DSDInt8NER8";
    default: return "other";
    }
}

long ChooseBufferSize(long min_size, long max_size, long preferred, long granularity, long multiple_of) noexcept {
    if (min_size <= 0 || max_size < min_size) {
        return 0;
    }
    if (multiple_of < 1) {
        multiple_of = 1;
    }

    long long best = 0;
    long long best_distance = 0;
    const auto consider = [&](long long value) {
        if (value % multiple_of != 0) {
            return;
        }
        const long long distance = value > preferred ? value - preferred : preferred - value;
        if (best == 0 || distance < best_distance || (distance == best_distance && value > best)) {
            best = value;
            best_distance = distance;
        }
    };

    if (granularity == 0 || min_size == max_size) {
        consider(min_size);
    } else if (granularity < 0) {
        for (long long value = min_size; value <= max_size; value *= 2) {
            consider(value);
        }
    } else {
        long long value = min_size;
        for (int step = 0; step < (1 << 20) && value <= max_size; ++step, value += granularity) {
            consider(value);
        }
    }
    return static_cast<long>(best);
}

AsioEngine::AsioEngine(DriverFactory factory, void* window, Logger* logger, EngineTuning tuning)
    : factory_(std::move(factory)), window_(window), logger_(logger), tuning_(tuning) {
    callbacks_.bufferSwitch = &BufferSwitch;
    callbacks_.sampleRateDidChange = &SampleRateDidChange;
    callbacks_.asioMessage = &AsioMessage;
    callbacks_.bufferSwitchTimeInfo = &BufferSwitchTimeInfo;
}

AsioEngine::~AsioEngine() {
    Close();
}

void AsioEngine::Log(LogLevel level, const std::string& message) {
    if (logger_ != nullptr) {
        logger_->Log(level, "engine", message);
    }
}

std::string AsioEngine::DriverMessage() {
    char text[256] = {};
    if (driver_ != nullptr) {
        driver_->getErrorMessage(text);
    }
    text[sizeof(text) - 1] = '\0';
    return text;
}

bool AsioEngine::SetRate(double rate, std::string* error) {
    if (driver_->canSampleRate(rate) != ASE_OK) {
        *error = "the DAC does not support " + std::to_string(static_cast<long long>(rate)) + " Hz";
        return false;
    }
    if (driver_->setSampleRate(rate) != ASE_OK) {
        *error = "the DAC refused to switch to " + std::to_string(static_cast<long long>(rate)) + " Hz";
        return false;
    }
    double actual = 0;
    if (driver_->getSampleRate(&actual) != ASE_OK || std::fabs(actual - rate) > 0.5) {
        // Playing at the wrong rate would turn DSD or DoP into loud noise.
        *error = "the DAC is not running at " + std::to_string(static_cast<long long>(rate)) + " Hz after setSampleRate";
        return false;
    }
    return true;
}

bool AsioEngine::QueryOutputTypes(unsigned channels, ASIOSampleType* type, std::string* error) {
    bool first = true;
    for (unsigned channel = 0; channel < channels; ++channel) {
        ASIOChannelInfo info{};
        info.channel = static_cast<long>(channel);
        info.isInput = ASIOFalse;
        if (driver_->getChannelInfo(&info) != ASE_OK) {
            *error = "getChannelInfo failed for output channel " + std::to_string(channel);
            return false;
        }
        if (first) {
            *type = info.type;
            first = false;
        } else if (info.type != *type) {
            *error = "the output channels use different sample types";
            return false;
        }
    }
    return true;
}

void AsioEngine::RevertToPcm() noexcept {
    if (driver_ == nullptr || !dsd_format_set_) {
        return;
    }
    ASIOIoFormat pcm{};
    pcm.FormatType = kASIOPCMFormat;
    driver_->future(kAsioSetIoFormat, &pcm);
    dsd_format_set_ = false;
}

bool AsioEngine::TryNative(const EngineOpenParams& params, const DsfInfo& info, std::string* reason) {
    ASIOIoFormat dsd{};
    dsd.FormatType = kASIODSDFormat;
    const ASIOError can_do = driver_->future(kAsioCanDoIoFormat, &dsd);
    Log(LogLevel::Info, "kAsioCanDoIoFormat(DSD) returned " + Hex(can_do) + (can_do == ASE_SUCCESS ? " (ASE_SUCCESS)" : ""));
    if (can_do != ASE_SUCCESS) {
        *reason = "the driver does not offer native DSD";
        return false;
    }
    const ASIOError set_format = driver_->future(kAsioSetIoFormat, &dsd);
    Log(LogLevel::Info, "kAsioSetIoFormat(DSD) returned " + Hex(set_format) + (set_format == ASE_SUCCESS ? " (ASE_SUCCESS)" : ""));
    if (set_format != ASE_SUCCESS) {
        *reason = "the driver rejected kAsioSetIoFormat(DSD)";
        return false;
    }
    dsd_format_set_ = true;

    if (!SetRate(static_cast<double>(info.sample_frequency), reason)) {
        return false;
    }

    // The sample type is only meaningful after the format switch.
    ASIOSampleType type = 0;
    if (!QueryOutputTypes(info.channels, &type, reason)) {
        return false;
    }
    if (type != ASIOSTDSDInt8LSB1 && type != ASIOSTDSDInt8MSB1) {
        *reason = std::string("the DSD sample type ") + AsioSampleTypeName(type) + " is not supported";
        return false;
    }

    OutputKind kind = type == ASIOSTDSDInt8LSB1 ? OutputKind::NativeLSB1 : OutputKind::NativeMSB1;
    if (params.profile.bit_order == BitOrder::LSB1) {
        kind = OutputKind::NativeLSB1;
    } else if (params.profile.bit_order == BitOrder::MSB1) {
        kind = OutputKind::NativeMSB1;
    }
    kind_ = kind;
    sample_rate_ = static_cast<double>(info.sample_frequency);
    Log(LogLevel::Info, std::string("native DSD accepted; the driver reports ") + AsioSampleTypeName(type) +
                            (params.profile.bit_order == BitOrder::Auto ? "" : ", bit order overridden by the profile"));
    return true;
}

bool AsioEngine::SetupDoP(const EngineOpenParams& /*params*/, const DsfInfo& info, std::string* error) {
    // Back to PCM first: DoP rides on an ordinary PCM stream.
    RevertToPcm();

    sample_rate_ = static_cast<double>(info.sample_frequency / 16u);
    if (!SetRate(sample_rate_, error)) {
        return false;
    }
    ASIOSampleType type = 0;
    if (!QueryOutputTypes(info.channels, &type, error)) {
        return false;
    }
    switch (type) {
    case ASIOSTInt32LSB: kind_ = OutputKind::DoPInt32LSB; break;
    case ASIOSTInt24LSB: kind_ = OutputKind::DoPInt24LSB; break;
    case ASIOSTInt32MSB: kind_ = OutputKind::DoPInt32MSB; break;
    case ASIOSTInt24MSB: kind_ = OutputKind::DoPInt24MSB; break;
    default:
        *error = std::string("the PCM sample type ") + AsioSampleTypeName(type) + " cannot carry DoP";
        return false;
    }
    Log(LogLevel::Info, std::string("DoP carrier ") + std::to_string(static_cast<long long>(sample_rate_)) + " Hz, " +
                            AsioSampleTypeName(type));
    return true;
}

bool AsioEngine::Negotiate(const EngineOpenParams& params, const DsfInfo& info, std::string* error) {
    if (params.profile.dsd_mode == DsdMode::Auto) {
        std::string reason;
        if (TryNative(params, info, &reason)) {
            return true;
        }
        Log(LogLevel::Info, "native DSD not used (" + reason + "); falling back to DoP");
        RevertToPcm();
    }
    return SetupDoP(params, info, error);
}

bool AsioEngine::Open(const EngineOpenParams& params, std::string* error) {
    std::string local_error;
    std::string& fail = error != nullptr ? *error : local_error;
    fail.clear();
    Close();

    auto reader = std::make_unique<DsfReader>();
    if (!reader->Open(params.path, &fail)) {
        return false;
    }
    info_ = reader->info();
    clsid_ = params.clsid;
    sticky_error_.clear();
    reset_requested_.store(false);
    rate_changed_.store(false);
    callback_count_.store(0);
    overload_count_.store(0);
    paused_ = false;
    seek_floor_ms_ = params.start_ms;

    Log(LogLevel::Info, "DSF header: " + DsdRateName(info_.sample_frequency) + " rate=" + std::to_string(info_.sample_frequency) +
                            " channels=" + std::to_string(info_.channels) + " bits_per_sample=" +
                            std::to_string(info_.bits_per_sample) + " sample_count=" + std::to_string(info_.sample_count) +
                            " block_size=" + std::to_string(info_.block_size) + " valid_bytes_per_ch=" +
                            std::to_string(info_.valid_bytes_per_channel) + " duration_ms=" +
                            std::to_string(info_.DurationMs()) + (info_.clamped ? " (clamped to the file size)" : ""));

    driver_ = factory_(params.clsid, &fail);
    if (driver_ == nullptr) {
        if (fail.empty()) {
            fail = "could not create the ASIO driver " + params.clsid;
        }
        Log(LogLevel::Error, fail);
        return false;
    }
    Log(LogLevel::Info, "driver " + params.clsid + " created (CoCreateInstance succeeded)");

    if (driver_->init(window_) == ASIOFalse) {
        fail = "the ASIO driver failed to initialize: " + DriverMessage();
        ReleaseAll();
        return false;
    }

    long inputs = 0;
    long outputs = 0;
    if (driver_->getChannels(&inputs, &outputs) != ASE_OK || outputs < static_cast<long>(info_.channels)) {
        fail = "the DAC exposes " + std::to_string(outputs) + " ASIO output channels but the file has " +
               std::to_string(info_.channels);
        ReleaseAll();
        return false;
    }

    if (!Negotiate(params, info_, &fail)) {
        ReleaseAll();
        return false;
    }
    const bool native = !IsDoP(kind_);
    mode_ = DsdRateName(info_.sample_frequency) +
            (native ? (kind_ == OutputKind::NativeLSB1 ? " Native (LSB1)" : " Native (MSB1)") : " DoP");

    long min_size = 0;
    long max_size = 0;
    long preferred = 0;
    long granularity = 0;
    if (driver_->getBufferSize(&min_size, &max_size, &preferred, &granularity) != ASE_OK) {
        fail = "getBufferSize failed";
        ReleaseAll();
        return false;
    }
    buffer_size_ = ChooseBufferSize(min_size, max_size, preferred, granularity, native ? 8 : 1);
    if (buffer_size_ <= 0) {
        fail = "the driver offers no usable buffer size (min " + std::to_string(min_size) + ", max " +
               std::to_string(max_size) + ", granularity " + std::to_string(granularity) + ")";
        ReleaseAll();
        return false;
    }
    buffer_units_ = static_cast<std::size_t>(native ? buffer_size_ / 8 : buffer_size_);

    for (unsigned channel = 0; channel < info_.channels; ++channel) {
        buffer_infos_[channel] = ASIOBufferInfo{};
        buffer_infos_[channel].isInput = ASIOFalse;
        buffer_infos_[channel].channelNum = static_cast<long>(channel);
    }
    g_active.store(this, std::memory_order_release);
    const ASIOError created =
        driver_->createBuffers(buffer_infos_, static_cast<long>(info_.channels), buffer_size_, &callbacks_);
    if (created != ASE_OK) {
        fail = "createBuffers failed (" + Hex(created) + "): " + DriverMessage();
        ReleaseAll();
        return false;
    }
    buffers_created_ = true;
    for (unsigned channel = 0; channel < info_.channels; ++channel) {
        channel_ptrs_[0][channel] = buffer_infos_[channel].buffers[0];
        channel_ptrs_[1][channel] = buffer_infos_[channel].buffers[1];
    }

    long input_latency = 0;
    long output_latency = 0;
    if (driver_->getLatencies(&input_latency, &output_latency) != ASE_OK || output_latency < 0) {
        output_latency = buffer_size_;
    }
    const long ahead_samples = std::max(output_latency, buffer_size_);
    ahead_units_ = static_cast<std::size_t>(native ? ahead_samples / 8 : ahead_samples);
    output_ready_ = driver_->outputReady() == ASE_OK;

    lead_units_ = static_cast<std::size_t>(static_cast<std::uint64_t>(std::clamp(params.profile.silence_ms, 0, kMaxSilenceMs)) *
                                           UnitsPerSecond(info_, native) / 1000u);

    stream_ = std::make_unique<DsdStream>();
    if (!stream_->Start(std::move(reader), params.start_ms, tuning_.stream, &fail)) {
        ReleaseAll();
        return false;
    }

    PumpConfig config;
    config.kind = kind_;
    config.channels = info_.channels;
    config.source_bits_per_sample = info_.bits_per_sample;
    config.lead_silence_units = lead_units_;
    config.drain_units = ahead_units_ + buffer_units_;
    config.max_units_per_buffer = buffer_units_;
    pump_ = std::make_unique<PlaybackPump>(*stream_, config);
    lead_units_ = pump_->config().lead_silence_units;

    Log(LogLevel::Info, "ready: " + mode_ + ", " + std::to_string(static_cast<long long>(sample_rate_)) + " Hz, buffer " +
                            std::to_string(buffer_size_) + " (" + std::to_string(buffer_units_) + " units), latency " +
                            std::to_string(output_latency) + ", lead-in " + std::to_string(lead_units_) + " units");
    return true;
}

bool AsioEngine::Play(std::string* error) {
    if (driver_ == nullptr || pump_ == nullptr) {
        if (error != nullptr) {
            *error = "no track is open";
        }
        return false;
    }
    if (driver_started_) {
        paused_ = false;
        pump_->Play();
        return true;
    }

    if (!stream_->WaitPrimed(tuning_.prime_timeout_ms)) {
        Log(LogLevel::Warn, "the prefetch ring was not primed in time; starting anyway");
    }
    pump_->Play();
    // Both halves hold lead-in silence (or the first audio) before the driver runs.
    pump_->Fill(channel_ptrs_[0], buffer_units_);
    pump_->Fill(channel_ptrs_[1], buffer_units_);
    ready_.store(true, std::memory_order_release);

    const ASIOError started = driver_->start();
    if (started != ASE_OK) {
        ready_.store(false, std::memory_order_release);
        if (error != nullptr) {
            *error = "ASIOStart failed (" + Hex(started) + "): " + DriverMessage();
        }
        return false;
    }
    driver_started_ = true;
    paused_ = false;
    Log(LogLevel::Info, "stream started");
    return true;
}

void AsioEngine::Pause() {
    if (pump_ == nullptr || !driver_started_) {
        return;
    }
    paused_ = true;
    pump_->Pause();
}

bool AsioEngine::Seek(std::uint32_t time_ms) {
    if (stream_ == nullptr || pump_ == nullptr) {
        return false;
    }
    const std::uint64_t duration = info_.DurationMs();
    const std::uint32_t clamped = static_cast<std::uint32_t>(std::min<std::uint64_t>(time_ms, duration));
    stream_->Seek(clamped);
    pump_->NotifySeek();
    seek_floor_ms_ = clamped;

    // Same arithmetic as DsfReader::ByteOffsetForMs, spelled out for the log.
    const std::uint64_t target_sample = static_cast<std::uint64_t>(clamped) * info_.sample_frequency / 1000u;
    const std::uint64_t target_byte = std::min((target_sample / 16u) * 2u, info_.StreamBytesPerChannel());
    Log(LogLevel::Info, "seek to " + std::to_string(clamped) + " ms: sample " + std::to_string(target_sample) + ", byte " +
                            std::to_string(target_byte) + " per channel (block group " +
                            std::to_string(target_byte / info_.block_size) + ", offset " +
                            std::to_string(target_byte % info_.block_size) + ")");
    return true;
}

bool AsioEngine::WaitSilence(std::uint64_t units, unsigned timeout_ms) const {
    const std::uint64_t start = pump_->counters().silence_units;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    while (pump_->counters().silence_units < start + units) {
        if (std::chrono::steady_clock::now() >= deadline) {
            return false;
        }
        ::Sleep(1);
    }
    return true;
}

void AsioEngine::Stop() {
    if (driver_ == nullptr || pump_ == nullptr || !driver_started_) {
        return;
    }
    pump_->Stop();

    // The callbacks emit the lead-out silence; wait for it, then for the
    // driver to play out what it has already buffered.
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(tuning_.stop_timeout_ms);
    while (!pump_->stopped() && !pump_->finished()) {
        if (std::chrono::steady_clock::now() >= deadline) {
            Log(LogLevel::Warn, "the lead-out did not finish before the stop timeout");
            break;
        }
        ::Sleep(1);
    }
    if (pump_->stopped()) {
        WaitSilence(ahead_units_, tuning_.stop_timeout_ms);
    }

    ready_.store(false, std::memory_order_release);
    driver_->stop();
    driver_started_ = false;
    paused_ = false;
    Log(LogLevel::Info, "stream stopped");
}

void AsioEngine::ReleaseAll() noexcept {
    ready_.store(false, std::memory_order_release);
    if (driver_ != nullptr) {
        if (driver_started_) {
            driver_->stop();
            driver_started_ = false;
        }
        // No callback can run after stop(); clear the global before the buffers go.
        AsioEngine* self = this;
        g_active.compare_exchange_strong(self, nullptr, std::memory_order_acq_rel);
        if (buffers_created_) {
            driver_->disposeBuffers();
            buffers_created_ = false;
        }
        RevertToPcm();
        driver_->Release();
        driver_ = nullptr;
    } else {
        AsioEngine* self = this;
        g_active.compare_exchange_strong(self, nullptr, std::memory_order_acq_rel);
    }
    pump_.reset();
    stream_.reset();
    dsd_format_set_ = false;
    output_ready_ = false;
}

void AsioEngine::Close() {
    if (driver_ == nullptr && stream_ == nullptr) {
        return;
    }
    if (driver_started_) {
        Stop();
    }
    ReleaseAll();
}

EngineSnapshot AsioEngine::Snapshot() {
    EngineSnapshot snapshot;
    snapshot.open = driver_ != nullptr && pump_ != nullptr;
    if (!snapshot.open) {
        snapshot.error = sticky_error_;
        return snapshot;
    }

    snapshot.started = driver_started_;
    snapshot.paused = paused_;
    snapshot.eof = pump_->finished();
    snapshot.playing = driver_started_ && !paused_ && !snapshot.eof && !pump_->stopped();
    snapshot.duration_ms = info_.DurationMs();
    snapshot.mode = mode_;

    // What the stream has handed out is still queued in the driver, so the
    // audible position trails it by the output latency.
    const bool native = !IsDoP(kind_);
    const std::uint64_t unit_rate = UnitsPerSecond(info_, native);
    const std::uint64_t ahead_ms = unit_rate == 0 ? 0 : static_cast<std::uint64_t>(ahead_units_) * 1000u / unit_rate;
    std::uint64_t position = stream_->position_ms();
    position = position > ahead_ms ? position - ahead_ms : 0;
    position = std::max<std::uint64_t>(position, seek_floor_ms_);
    snapshot.position_ms = snapshot.eof ? snapshot.duration_ms : std::min(position, snapshot.duration_ms);

    const std::string stream_error = stream_->TakeError();
    if (!stream_error.empty() && sticky_error_.empty()) {
        sticky_error_ = stream_error;
    }
    if (reset_requested_.load(std::memory_order_acquire) && sticky_error_.empty()) {
        sticky_error_ = "the ASIO driver asked for a reset";
    }
    if (rate_changed_.load(std::memory_order_acquire) && sticky_error_.empty()) {
        sticky_error_ = "the ASIO driver changed its sample rate";
    }
    snapshot.error = sticky_error_;
    return snapshot;
}

EngineCounters AsioEngine::Counters() const noexcept {
    EngineCounters counters;
    counters.callbacks = callback_count_.load(std::memory_order_relaxed);
    counters.overloads = overload_count_.load(std::memory_order_relaxed);
    if (pump_ != nullptr) {
        const PumpCounters pump = pump_->counters();
        counters.audio_units = pump.audio_units;
        counters.silence_units = pump.silence_units;
        counters.underruns = pump.underruns;
    }
    return counters;
}

std::string AsioEngine::SummaryLine() {
    const EngineCounters counters = Counters();
    const EngineSnapshot snapshot = Snapshot();
    return "callbacks=" + std::to_string(counters.callbacks) + " audio_units=" + std::to_string(counters.audio_units) +
           " silence_units=" + std::to_string(counters.silence_units) + " underruns=" + std::to_string(counters.underruns) +
           " overloads=" + std::to_string(counters.overloads) + " position_ms=" + std::to_string(snapshot.position_ms);
}

void AsioEngine::OnBufferSwitch(long index) noexcept {
    if (!ready_.load(std::memory_order_acquire) || (index != 0 && index != 1)) {
        return;
    }
    callback_count_.fetch_add(1, std::memory_order_relaxed);
    pump_->Fill(channel_ptrs_[index], buffer_units_);
    if (output_ready_) {
        driver_->outputReady();
    }
}

long AsioEngine::OnAsioMessage(long selector, long value) noexcept {
    switch (selector) {
    case kAsioSelectorSupported:
        switch (value) {
        case kAsioEngineVersion:
        case kAsioResetRequest:
        case kAsioBufferSizeChange:
        case kAsioResyncRequest:
        case kAsioLatenciesChanged:
        case kAsioOverload:
            return 1;
        default:
            return 0;
        }
    case kAsioEngineVersion:
        return 2;
    case kAsioResetRequest:
    case kAsioBufferSizeChange:
        reset_requested_.store(true, std::memory_order_release);
        return 1;
    case kAsioResyncRequest:
    case kAsioLatenciesChanged:
        return 1;
    case kAsioOverload:
        overload_count_.fetch_add(1, std::memory_order_relaxed);
        return 1;
    default:
        return 0;  // kAsioSupportsTimeInfo and the rest: plain bufferSwitch only
    }
}

void AsioEngine::OnSampleRateChanged(double rate) noexcept {
    if (std::fabs(rate - sample_rate_) > 0.5) {
        rate_changed_.store(true, std::memory_order_release);
    }
}

}  // namespace mmb::host
