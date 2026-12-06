#include "dsf_fixture.hpp"
#include "fake_asio_driver.hpp"
#include "host/asio_engine.hpp"
#include "host/driver_probe.hpp"
#include "host/host_session.hpp"
#include "common/text.hpp"
#include "output_decode.hpp"

#include <catch2/catch_test_macros.hpp>

#include <nlohmann/json.hpp>

#include <algorithm>
#include <chrono>
#include <functional>
#include <thread>
#include <utility>

using namespace mmb;
using namespace mmb::host;
using namespace mmb_test;

namespace {

template <typename Predicate>
bool WaitFor(Predicate predicate, std::chrono::milliseconds timeout = std::chrono::seconds(15)) {
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (!predicate()) {
        if (std::chrono::steady_clock::now() >= deadline) {
            return false;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return true;
}

constexpr const char* kClsid = "{11111111-2222-3333-4444-555555555555}";
constexpr int kSilenceMs = 10;
// 10 ms of native DSD64 at 2,822,400 / 8 units per second, and of its DoP carrier at 176,400.
constexpr std::size_t kNativeLead = 3528;
constexpr std::size_t kDoPLead = 1764;

struct Harness {
    TempDir dir;
    std::shared_ptr<FakeState> state = std::make_shared<FakeState>();
    std::function<IASIO*(const std::string&, std::string*)> factory;
    DsfSpec spec;
    EngineOpenParams params;

    Harness() {
        spec.bytes_per_channel = 12000;
        factory = [this](const std::string&, std::string*) -> IASIO* { return new FakeAsioDriver(state); };
        params.clsid = kClsid;
        params.profile.silence_ms = kSilenceMs;
    }

    void Write() { params.path = WriteDsf(dir, spec); }

    std::unique_ptr<AsioEngine> MakeEngine() {
        return std::make_unique<AsioEngine>(factory, nullptr, nullptr);
    }

    // Opens and plays until the track has played out.
    bool PlayToEnd(AsioEngine& engine, std::string* error) {
        Write();
        if (!engine.Open(params, error)) {
            return false;
        }
        if (!engine.Play(error)) {
            return false;
        }
        return WaitFor([&] { return engine.Snapshot().eof; });
    }

    OutputKind Kind(AsioEngine& engine) { return engine.output_kind(); }

    std::vector<std::uint8_t> Audio(AsioEngine& engine, std::size_t channel) {
        return ExtractAudio(engine.output_kind(), spec.bits_per_sample, state->Captured(channel));
    }

    std::size_t FirstAudioUnit(AsioEngine& engine, std::size_t channel) {
        const std::vector<DecodedUnit> units = DecodeUnits(engine.output_kind(), state->Captured(channel));
        for (std::size_t index = 0; index < units.size(); ++index) {
            if (units[index].hi != 0x69) {
                return index;
            }
        }
        return units.size();
    }
};

}  // namespace

// --- buffer size choice -------------------------------------------------------------------

TEST_CASE("buffer size follows the driver's granularity", "[engine][buffer]") {
    // granularity > 0: min + k * granularity, nearest to preferred.
    CHECK(ChooseBufferSize(64, 2048, 512, 8, 1) == 512);
    CHECK(ChooseBufferSize(64, 2048, 515, 8, 1) == 512);
    CHECK(ChooseBufferSize(64, 2048, 516, 8, 1) == 520);  // a tie goes to the larger size
    CHECK(ChooseBufferSize(64, 2048, 100000, 8, 1) == 2048);
    CHECK(ChooseBufferSize(64, 2048, 1, 8, 1) == 64);

    // granularity -1: powers of two from min.
    CHECK(ChooseBufferSize(64, 4096, 512, -1, 1) == 512);
    CHECK(ChooseBufferSize(64, 4096, 600, -1, 1) == 512);
    CHECK(ChooseBufferSize(64, 4096, 900, -1, 1) == 1024);
    CHECK(ChooseBufferSize(48, 768, 300, -1, 1) == 384);  // 48, 96, 192, 384, 768

    // granularity 0, or min == max: only one size exists.
    CHECK(ChooseBufferSize(256, 256, 1024, 0, 1) == 256);
    CHECK(ChooseBufferSize(256, 256, 1024, 16, 1) == 256);
    CHECK(ChooseBufferSize(256, 1024, 512, 0, 1) == 256);
}

TEST_CASE("native DSD buffers are a multiple of eight samples", "[engine][buffer]") {
    CHECK(ChooseBufferSize(64, 2048, 515, 1, 8) == 512);
    CHECK(ChooseBufferSize(64, 2048, 517, 1, 8) == 520);
    CHECK(ChooseBufferSize(100, 2000, 513, 1, 8) == 512);
    // Nothing fits: every size is odd.
    CHECK(ChooseBufferSize(101, 301, 201, 2, 8) == 0);
    // A single size that is not a multiple.
    CHECK(ChooseBufferSize(100, 100, 100, 0, 8) == 0);
}

TEST_CASE("nonsense buffer ranges are refused", "[engine][buffer]") {
    CHECK(ChooseBufferSize(0, 100, 50, 1, 1) == 0);
    CHECK(ChooseBufferSize(-1, 100, 50, 1, 1) == 0);
    CHECK(ChooseBufferSize(200, 100, 150, 1, 1) == 0);
}

// --- negotiation -----------------------------------------------------------------------------

TEST_CASE("native DSD is used when the driver offers LSB1", "[engine][native]") {
    Harness h;
    auto engine = h.MakeEngine();
    std::string error;
    REQUIRE(h.PlayToEnd(*engine, &error));

    CHECK(engine->mode() == "DSD64 Native (LSB1)");
    CHECK(engine->native_dsd());
    CHECK(engine->output_kind() == OutputKind::NativeLSB1);
    CHECK(engine->sample_rate() == 2822400.0);
    // 1024 one-bit samples are 128 bytes per channel.
    CHECK(engine->buffer_size() == 1024);
    CHECK(engine->buffer_units() == 128);
    CHECK(engine->lead_silence_units() == kNativeLead);

    // Negotiation order: init, probe, switch, rate, then the sample type, then buffers.
    const int init = h.state->IndexOf("init");
    const int can = h.state->IndexOf("CanDoIoFormat:DSD");
    const int set = h.state->IndexOf("SetIoFormat:DSD");
    const int rate = h.state->IndexOf("setSampleRate:2822400");
    const int buffers = h.state->IndexOf("createBuffers:1024");
    CHECK(init >= 0);
    CHECK(init < can);
    CHECK(can < set);
    CHECK(set < rate);
    CHECK(rate < buffers);
    CHECK(h.state->Called("canSampleRate:2822400"));
    CHECK_FALSE(h.state->Called("setSampleRate:176400"));

    // The DAC received silence, then exactly the file, in file order.
    for (std::size_t channel = 0; channel < 2; ++channel) {
        CHECK(h.FirstAudioUnit(*engine, channel) == kNativeLead);
        CHECK(h.Audio(*engine, channel) == ExpectedChannels(h.spec)[channel]);
    }

    const EngineSnapshot snapshot = engine->Snapshot();
    CHECK(snapshot.eof);
    CHECK_FALSE(snapshot.playing);
    CHECK(snapshot.duration_ms == 34);
    CHECK(snapshot.position_ms == snapshot.duration_ms);
    CHECK(snapshot.error.empty());

    const EngineCounters counters = engine->Counters();
    CHECK(counters.audio_units == 12000);
    CHECK(counters.underruns == 0);
    CHECK(counters.callbacks > 0);
    CHECK(counters.silence_units >= kNativeLead);

    engine->Close();
    CHECK(h.state->released.load() == 1);
    // The driver is handed back in PCM mode.
    CHECK(h.state->io_format.load() == 0);
    CHECK(h.state->Called("disposeBuffers"));
    CHECK_FALSE(engine->is_open());
}

TEST_CASE("an MSB1 driver gets bit-reversed LSB-first data", "[engine][native]") {
    Harness h;
    h.state->script.dsd_type = ASIOSTDSDInt8MSB1;
    auto engine = h.MakeEngine();
    std::string error;
    REQUIRE(h.PlayToEnd(*engine, &error));
    CHECK(engine->mode() == "DSD64 Native (MSB1)");
    CHECK(engine->output_kind() == OutputKind::NativeMSB1);

    // The raw bytes the DAC saw are the reversed file bytes.
    const std::vector<std::uint8_t> captured = h.state->Captured(0);
    const std::vector<std::uint8_t> expected = ExpectedChannels(h.spec)[0];
    REQUIRE(captured.size() >= kNativeLead + expected.size());
    for (std::size_t index = 0; index < expected.size(); ++index) {
        REQUIRE(captured[kNativeLead + index] == kBitRev[expected[index]]);
    }
}

TEST_CASE("an MSB-first DSF is reversed for an LSB1 driver and copied for an MSB1 driver", "[engine][native]") {
    {
        Harness h;
        h.spec.bits_per_sample = 8;
        auto engine = h.MakeEngine();
        std::string error;
        REQUIRE(h.PlayToEnd(*engine, &error));
        const std::vector<std::uint8_t> captured = h.state->Captured(1);
        const std::vector<std::uint8_t> expected = ExpectedChannels(h.spec)[1];
        for (std::size_t index = 0; index < expected.size(); ++index) {
            REQUIRE(captured[kNativeLead + index] == kBitRev[expected[index]]);
        }
    }
    {
        Harness h;
        h.spec.bits_per_sample = 8;
        h.state->script.dsd_type = ASIOSTDSDInt8MSB1;
        auto engine = h.MakeEngine();
        std::string error;
        REQUIRE(h.PlayToEnd(*engine, &error));
        const std::vector<std::uint8_t> captured = h.state->Captured(1);
        const std::vector<std::uint8_t> expected = ExpectedChannels(h.spec)[1];
        for (std::size_t index = 0; index < expected.size(); ++index) {
            REQUIRE(captured[kNativeLead + index] == expected[index]);
        }
    }
}

TEST_CASE("a bit_order override beats what the driver reports", "[engine][native]") {
    Harness h;
    h.state->script.dsd_type = ASIOSTDSDInt8LSB1;  // the driver says LSB1 ...
    h.params.profile.bit_order = BitOrder::MSB1;   // ... the profile knows better
    auto engine = h.MakeEngine();
    std::string error;
    REQUIRE(h.PlayToEnd(*engine, &error));
    CHECK(engine->output_kind() == OutputKind::NativeMSB1);
    const std::vector<std::uint8_t> captured = h.state->Captured(0);
    const std::vector<std::uint8_t> expected = ExpectedChannels(h.spec)[0];
    CHECK(captured[kNativeLead] == kBitRev[expected[0]]);
}

TEST_CASE("DSD128 uses its own clock and lead-in length", "[engine][native]") {
    Harness h;
    h.spec.frequency = 5644800;
    h.spec.bytes_per_channel = 20000;
    auto engine = h.MakeEngine();
    std::string error;
    REQUIRE(h.PlayToEnd(*engine, &error));
    CHECK(engine->mode() == "DSD128 Native (LSB1)");
    CHECK(engine->sample_rate() == 5644800.0);
    CHECK(h.state->Called("setSampleRate:5644800"));
    CHECK(engine->lead_silence_units() == 7056);  // 10 ms of 705,600 bytes per second
    CHECK(h.FirstAudioUnit(*engine, 0) == 7056);
}

// --- DoP fallback ----------------------------------------------------------------------------

namespace {

void CheckDoP(Harness& h, AsioEngine& engine, OutputKind kind) {
    REQUIRE(engine.output_kind() == kind);
    CHECK_FALSE(engine.native_dsd());
    CHECK(engine.mode() == "DSD64 DoP");
    CHECK(engine.sample_rate() == 176400.0);
    CHECK(h.state->Called("setSampleRate:176400"));
    CHECK(engine.lead_silence_units() == kDoPLead);

    for (std::size_t channel = 0; channel < 2; ++channel) {
        const std::vector<DecodedUnit> units = DecodeUnits(kind, h.state->Captured(channel));
        REQUIRE(units.size() > kDoPLead + 6000);
        // Markers alternate without a break from the first frame, through lead-in, audio and tail.
        for (std::size_t index = 0; index < units.size(); ++index) {
            REQUIRE(units[index].marker == ((index & 1) != 0 ? 0xFA : 0x05));
        }
        CHECK(h.FirstAudioUnit(engine, channel) == kDoPLead);
        CHECK(h.Audio(engine, channel) == ExpectedChannels(h.spec)[channel]);
    }
}

}  // namespace

TEST_CASE("DoP is used when the driver has no DSD mode", "[engine][dop]") {
    Harness h;
    h.state->script.can_do_dsd = false;
    auto engine = h.MakeEngine();
    std::string error;
    REQUIRE(h.PlayToEnd(*engine, &error));
    CheckDoP(h, *engine, OutputKind::DoPInt32LSB);
    CHECK(h.state->Called("CanDoIoFormat:DSD"));
    CHECK_FALSE(h.state->Called("SetIoFormat:DSD"));
}

TEST_CASE("DoP is used when the driver rejects the switch to DSD", "[engine][dop]") {
    Harness h;
    h.state->script.set_dsd_result = ASE_NotPresent;
    auto engine = h.MakeEngine();
    std::string error;
    REQUIRE(h.PlayToEnd(*engine, &error));
    CheckDoP(h, *engine, OutputKind::DoPInt32LSB);
    CHECK(h.state->Called("SetIoFormat:DSD"));
}

TEST_CASE("DoP is used, and PCM restored, when the DSD rate is refused", "[engine][dop]") {
    Harness h;
    h.state->script.dsd_rates.clear();
    auto engine = h.MakeEngine();
    std::string error;
    REQUIRE(h.PlayToEnd(*engine, &error));
    CheckDoP(h, *engine, OutputKind::DoPInt32LSB);
    // The driver was switched to DSD, then put back before the carrier rate was set.
    const int set_dsd = h.state->IndexOf("SetIoFormat:DSD");
    const int set_pcm = h.state->IndexOf("SetIoFormat:PCM");
    const int carrier = h.state->IndexOf("setSampleRate:176400");
    REQUIRE(set_dsd >= 0);
    CHECK(set_pcm > set_dsd);
    CHECK(carrier > set_pcm);
}

TEST_CASE("DoP is used when native DSD reports an unusable sample type", "[engine][dop]") {
    Harness h;
    h.state->script.dsd_type = ASIOSTDSDInt8NER8;
    auto engine = h.MakeEngine();
    std::string error;
    REQUIRE(h.PlayToEnd(*engine, &error));
    CheckDoP(h, *engine, OutputKind::DoPInt32LSB);
}

TEST_CASE("ForceDoP never asks about native DSD", "[engine][dop]") {
    Harness h;
    h.params.profile.dsd_mode = DsdMode::ForceDoP;
    auto engine = h.MakeEngine();
    std::string error;
    REQUIRE(h.PlayToEnd(*engine, &error));
    CheckDoP(h, *engine, OutputKind::DoPInt32LSB);
    CHECK_FALSE(h.state->Called("CanDoIoFormat:DSD"));
    CHECK_FALSE(h.state->Called("SetIoFormat:DSD"));
}

TEST_CASE("DoP packs every PCM sample format the driver may use", "[engine][dop]") {
    const std::pair<ASIOSampleType, OutputKind> formats[] = {
        {ASIOSTInt32LSB, OutputKind::DoPInt32LSB},
        {ASIOSTInt24LSB, OutputKind::DoPInt24LSB},
        {ASIOSTInt32MSB, OutputKind::DoPInt32MSB},
        {ASIOSTInt24MSB, OutputKind::DoPInt24MSB},
    };
    for (const auto& [type, kind] : formats) {
        Harness h;
        h.params.profile.dsd_mode = DsdMode::ForceDoP;
        h.state->script.pcm_type = type;
        auto engine = h.MakeEngine();
        std::string error;
        REQUIRE(h.PlayToEnd(*engine, &error));
        CheckDoP(h, *engine, kind);
    }
}

TEST_CASE("DoP from an MSB-first file is not reversed", "[engine][dop]") {
    Harness h;
    h.params.profile.dsd_mode = DsdMode::ForceDoP;
    h.spec.bits_per_sample = 8;
    auto engine = h.MakeEngine();
    std::string error;
    REQUIRE(h.PlayToEnd(*engine, &error));
    const std::vector<DecodedUnit> units = DecodeUnits(OutputKind::DoPInt32LSB, h.state->Captured(0));
    const std::vector<std::uint8_t> expected = ExpectedChannels(h.spec)[0];
    CHECK(units[kDoPLead].hi == expected[0]);
    CHECK(units[kDoPLead].lo == expected[1]);
}

TEST_CASE("DoP lead-in is at least 32 marker frames", "[engine][dop]") {
    Harness h;
    h.params.profile.dsd_mode = DsdMode::ForceDoP;
    h.params.profile.silence_ms = 0;
    auto engine = h.MakeEngine();
    std::string error;
    REQUIRE(h.PlayToEnd(*engine, &error));
    CHECK(engine->lead_silence_units() == 32);
    CHECK(h.FirstAudioUnit(*engine, 0) == 32);
}

TEST_CASE("native DSD with no lead-in starts on audio", "[engine][native]") {
    Harness h;
    h.params.profile.silence_ms = 0;
    auto engine = h.MakeEngine();
    std::string error;
    REQUIRE(h.PlayToEnd(*engine, &error));
    CHECK(h.FirstAudioUnit(*engine, 0) == 0);
    CHECK(h.Audio(*engine, 0) == ExpectedChannels(h.spec)[0]);
}

// --- failures release the driver ---------------------------------------------------------------

namespace {

void CheckFailedOpen(Harness& h, const std::string& expected_text) {
    auto engine = h.MakeEngine();
    h.Write();
    std::string error;
    CHECK_FALSE(engine->Open(h.params, &error));
    CHECK(error.find(expected_text) != std::string::npos);
    INFO("error was: " << error);
    CHECK_FALSE(engine->is_open());
    // Whatever was created was released exactly once.
    CHECK(h.state->released.load() == h.state->created.load());
    CHECK(h.state->created.load() <= 1);
    CHECK(engine->Snapshot().open == false);
}

}  // namespace

TEST_CASE("a driver that fails init is released and reported", "[engine][failure]") {
    Harness h;
    h.state->script.init_ok = false;
    CheckFailedOpen(h, "fake driver error");
    CHECK(h.state->created.load() == 1);
}

TEST_CASE("a DAC with too few outputs fails cleanly", "[engine][failure]") {
    Harness h;
    h.spec.channels = 6;
    h.state->script.outputs = 2;
    CheckFailedOpen(h, "2 ASIO output channels but the file has 6");
}

TEST_CASE("DoP over a sample type that cannot carry it fails", "[engine][failure]") {
    Harness h;
    h.params.profile.dsd_mode = DsdMode::ForceDoP;
    h.state->script.pcm_type = ASIOSTInt16LSB;
    CheckFailedOpen(h, "Int16LSB");
}

TEST_CASE("a DAC that cannot run the DoP carrier rate fails", "[engine][failure]") {
    Harness h;
    h.params.profile.dsd_mode = DsdMode::ForceDoP;
    h.state->script.pcm_rates = {44100, 48000};
    CheckFailedOpen(h, "176400");
}

TEST_CASE("a driver that ignores setSampleRate is refused rather than played at the wrong rate", "[engine][failure]") {
    Harness h;
    h.state->script.wrong_rate_after_set = true;
    CheckFailedOpen(h, "not running at");
}

TEST_CASE("a driver with no usable buffer size fails", "[engine][failure]") {
    Harness h;
    h.state->script.buffer_min = 100;
    h.state->script.buffer_max = 100;
    h.state->script.buffer_granularity = 0;
    CheckFailedOpen(h, "no usable buffer size");
}

TEST_CASE("createBuffers failure releases the driver", "[engine][failure]") {
    Harness h;
    h.state->script.create_buffers_result = ASE_NoMemory;
    CheckFailedOpen(h, "createBuffers failed");
}

TEST_CASE("an unreadable DSF never loads the driver", "[engine][failure]") {
    Harness h;
    auto engine = h.MakeEngine();
    h.params.path = h.dir.path() / L"missing.dsf";
    std::string error;
    CHECK_FALSE(engine->Open(h.params, &error));
    CHECK(error.find("opening the DSF file") != std::string::npos);
    CHECK(h.state->created.load() == 0);

    WriteFile(h.dir.path() / L"junk.dsf", std::string(300, 'x'));
    h.params.path = h.dir.path() / L"junk.dsf";
    CHECK_FALSE(engine->Open(h.params, &error));
    CHECK(h.state->created.load() == 0);
}

TEST_CASE("a factory that fails reports its reason", "[engine][failure]") {
    Harness h;
    h.factory = [](const std::string&, std::string* error) -> IASIO* {
        *error = "driver not registered";
        return nullptr;
    };
    auto engine = h.MakeEngine();
    h.Write();
    std::string error;
    CHECK_FALSE(engine->Open(h.params, &error));
    CHECK(error == "driver not registered");
}

TEST_CASE("a failed ASIOStart is reported and the engine still closes cleanly", "[engine][failure]") {
    Harness h;
    h.state->script.start_result = ASE_HWMalfunction;
    auto engine = h.MakeEngine();
    h.Write();
    std::string error;
    REQUIRE(engine->Open(h.params, &error));
    CHECK_FALSE(engine->Play(&error));
    CHECK(error.find("ASIOStart failed") != std::string::npos);
    engine->Close();
    CHECK(h.state->released.load() == 1);
}

TEST_CASE("Play without a track fails", "[engine][failure]") {
    Harness h;
    auto engine = h.MakeEngine();
    std::string error;
    CHECK_FALSE(engine->Play(&error));
    CHECK(error == "no track is open");
}

TEST_CASE("destroying an engine releases its driver, even mid-track", "[engine][failure]") {
    Harness h;
    h.spec.bytes_per_channel = 40000;
    h.state->script.tick_ms = 2;
    {
        auto engine = h.MakeEngine();
        h.Write();
        std::string error;
        REQUIRE(engine->Open(h.params, &error));
        REQUIRE(engine->Play(&error));
        REQUIRE(WaitFor([&] { return engine->Counters().audio_units > 500; }));
    }
    CHECK(h.state->released.load() == 1);
    CHECK(h.state->created.load() == 1);
    CHECK(h.state->Called("stop"));
    CHECK(h.state->Called("disposeBuffers"));
}

TEST_CASE("opening a second track closes the first driver", "[engine]") {
    Harness h;
    auto engine = h.MakeEngine();
    h.Write();
    std::string error;
    REQUIRE(engine->Open(h.params, &error));
    REQUIRE(engine->Open(h.params, &error));
    CHECK(h.state->created.load() == 2);
    CHECK(h.state->released.load() == 1);
    engine->Close();
    CHECK(h.state->released.load() == 2);
}

// --- transport ---------------------------------------------------------------------------------

TEST_CASE("pause holds the stream on silence and resume continues without loss", "[engine][transport]") {
    Harness h;
    h.spec.bytes_per_channel = 40000;
    h.state->script.tick_ms = 2;
    auto engine = h.MakeEngine();
    h.Write();
    std::string error;
    REQUIRE(engine->Open(h.params, &error));
    REQUIRE(engine->Play(&error));
    REQUIRE(WaitFor([&] { return engine->Counters().audio_units > 3000; }));

    engine->Pause();
    CHECK(engine->Snapshot().paused);
    CHECK_FALSE(engine->Snapshot().playing);

    // The lead-out is 3528 units of silence (28 callbacks at 128 units); then audio stops.
    std::this_thread::sleep_for(std::chrono::milliseconds(150));
    const std::uint64_t held = engine->Counters().audio_units;
    std::this_thread::sleep_for(std::chrono::milliseconds(60));
    CHECK(engine->Counters().audio_units == held);

    REQUIRE(engine->Play(&error));
    CHECK_FALSE(engine->Snapshot().paused);
    REQUIRE(WaitFor([&] { return engine->Snapshot().eof; }));
    CHECK(h.Audio(*engine, 0) == ExpectedChannels(h.spec)[0]);
    CHECK(h.Audio(*engine, 1) == ExpectedChannels(h.spec)[1]);
}

TEST_CASE("stop ends on silence and stops the driver once", "[engine][transport]") {
    Harness h;
    h.spec.bytes_per_channel = 40000;
    h.state->script.tick_ms = 2;
    auto engine = h.MakeEngine();
    h.Write();
    std::string error;
    REQUIRE(engine->Open(h.params, &error));
    REQUIRE(engine->Play(&error));
    REQUIRE(WaitFor([&] { return engine->Counters().audio_units > 2000; }));

    engine->Stop();
    CHECK_FALSE(engine->Snapshot().started);
    CHECK_FALSE(engine->Snapshot().eof);

    const std::vector<std::uint8_t> captured = h.state->Captured(0);
    std::size_t trailing = 0;
    while (trailing < captured.size() && captured[captured.size() - 1 - trailing] == 0x69) {
        ++trailing;
    }
    CHECK(trailing >= kNativeLead);  // the full lead-out

    engine->Close();
    int stops = 0;
    for (const std::string& call : h.state->Calls()) {
        stops += call == "stop" ? 1 : 0;
    }
    CHECK(stops == 1);
    CHECK(h.state->IndexOf("stop") < h.state->IndexOf("disposeBuffers"));
    CHECK(h.state->released.load() == 1);
}

TEST_CASE("a seek before play starts the audio at the target", "[engine][transport]") {
    Harness h;
    h.spec.bytes_per_channel = 40000;
    auto engine = h.MakeEngine();
    h.Write();
    std::string error;
    REQUIRE(engine->Open(h.params, &error));
    REQUIRE(engine->Seek(10));  // byte 3528
    REQUIRE(engine->Play(&error));
    REQUIRE(WaitFor([&] { return engine->Snapshot().eof; }));

    const std::vector<std::uint8_t> audio = h.Audio(*engine, 0);
    const std::vector<std::uint8_t> expected = ExpectedChannels(h.spec)[0];
    REQUIRE(audio.size() == expected.size() - 3528);
    CHECK(std::equal(audio.begin(), audio.end(), expected.begin() + 3528));
}

TEST_CASE("a seek during play jumps and keeps playing to the end", "[engine][transport]") {
    Harness h;
    h.spec.bytes_per_channel = 60000;
    h.state->script.tick_ms = 2;
    auto engine = h.MakeEngine();
    h.Write();
    std::string error;
    REQUIRE(engine->Open(h.params, &error));
    REQUIRE(engine->Play(&error));
    REQUIRE(WaitFor([&] { return engine->Counters().audio_units > 2000; }));

    REQUIRE(engine->Seek(10));  // back to byte 3528
    REQUIRE(WaitFor([&] { return engine->Snapshot().eof; }));

    // The stream ends with the file from the seek target to its end, unbroken.
    const std::vector<std::uint8_t> audio = h.Audio(*engine, 1);
    const std::vector<std::uint8_t> expected = ExpectedChannels(h.spec)[1];
    const std::size_t tail = expected.size() - 3528;
    REQUIRE(audio.size() >= tail);
    CHECK(std::equal(audio.end() - static_cast<std::ptrdiff_t>(tail), audio.end(), expected.begin() + 3528));
    // And before the jump it was the start of the file.
    CHECK(audio[0] == expected[0]);
}

TEST_CASE("position advances during play and never passes the duration", "[engine][transport]") {
    Harness h;
    h.spec.bytes_per_channel = 60000;
    h.state->script.tick_ms = 2;
    auto engine = h.MakeEngine();
    h.Write();
    std::string error;
    REQUIRE(engine->Open(h.params, &error));
    REQUIRE(engine->Play(&error));

    std::uint64_t last = 0;
    bool advanced = false;
    while (!engine->Snapshot().eof) {
        const EngineSnapshot snapshot = engine->Snapshot();
        CHECK(snapshot.position_ms >= last);
        CHECK(snapshot.position_ms <= snapshot.duration_ms);
        advanced = advanced || snapshot.position_ms > 0;
        last = snapshot.position_ms;
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    CHECK(advanced);
    CHECK(engine->Snapshot().position_ms == engine->Snapshot().duration_ms);
}

TEST_CASE("outputReady is honored when the driver supports it", "[engine][transport]") {
    Harness h;
    h.state->script.output_ready = true;
    auto engine = h.MakeEngine();
    std::string error;
    REQUIRE(h.PlayToEnd(*engine, &error));
    CHECK(h.Audio(*engine, 0) == ExpectedChannels(h.spec)[0]);
}

// --- driver messages ---------------------------------------------------------------------------

TEST_CASE("asioMessage answers the selectors the bridge supports", "[engine][messages]") {
    Harness h;
    auto engine = h.MakeEngine();
    h.Write();
    std::string error;
    REQUIRE(engine->Open(h.params, &error));
    FakeState& state = *h.state;
    using Fake = FakeAsioDriver;

    CHECK(Fake::RaiseMessage(state, kAsioSelectorSupported, kAsioEngineVersion) == 1);
    CHECK(Fake::RaiseMessage(state, kAsioSelectorSupported, kAsioResetRequest) == 1);
    CHECK(Fake::RaiseMessage(state, kAsioSelectorSupported, kAsioSupportsTimeInfo) == 0);
    CHECK(Fake::RaiseMessage(state, kAsioSelectorSupported, kAsioSupportsTimeCode) == 0);
    CHECK(Fake::RaiseMessage(state, kAsioEngineVersion, 0) == 2);
    CHECK(Fake::RaiseMessage(state, kAsioSupportsTimeInfo, 0) == 0);
    CHECK(Fake::RaiseMessage(state, kAsioResyncRequest, 0) == 1);
    CHECK(Fake::RaiseMessage(state, kAsioLatenciesChanged, 0) == 1);
    CHECK(Fake::RaiseMessage(state, kAsioOverload, 0) == 1);
    CHECK(engine->Counters().overloads == 1);
    CHECK(engine->Snapshot().error.empty());

    CHECK(Fake::RaiseMessage(state, kAsioResetRequest, 0) == 1);
    CHECK(engine->Snapshot().error.find("reset") != std::string::npos);
}

TEST_CASE("a sample rate change from the driver is surfaced as an error", "[engine][messages]") {
    Harness h;
    auto engine = h.MakeEngine();
    h.Write();
    std::string error;
    REQUIRE(engine->Open(h.params, &error));
    h.state->callbacks.sampleRateDidChange(2822400.0);  // unchanged: harmless
    CHECK(engine->Snapshot().error.empty());
    h.state->callbacks.sampleRateDidChange(44100.0);
    CHECK(engine->Snapshot().error.find("sample rate") != std::string::npos);
}

// --- diagnostics -------------------------------------------------------------------------------

TEST_CASE("the engine logs the negotiation milestones", "[engine][log]") {
    Harness h;
    h.spec.bytes_per_channel = 40000;
    h.state->script.tick_ms = 2;
    h.state->script.dsd_rates.clear();  // forces the DoP fallback
    h.Write();

    Logger logger;
    Logger::Options options;
    options.file = h.dir.path() / L"host.log";
    options.level = LogLevel::Debug;
    REQUIRE(logger.Open(options));
    logger.SetDebugSink([](std::wstring_view) {});

    {
        AsioEngine engine(h.factory, nullptr, &logger);
        std::string error;
        REQUIRE(engine.Open(h.params, &error));
        REQUIRE(engine.Play(&error));
        REQUIRE(WaitFor([&] { return engine.Counters().audio_units > 500; }));
        REQUIRE(engine.Seek(50));
        engine.Stop();
        engine.Close();
    }
    logger.Close();

    const std::string log = ReadFile(options.file);
    for (const char* needle : {"DSF header:", "rate=2822400", "channels=2", "bits_per_sample=1", "sample_count=320000",
                               "block_size=4096", "CoCreateInstance succeeded", "kAsioCanDoIoFormat(DSD) returned",
                               "kAsioSetIoFormat(DSD) returned", "native DSD not used", "falling back to DoP",
                               "DoP carrier 176400 Hz, Int32LSB", "ready: DSD64 DoP", "stream started",
                               "seek to 50 ms: sample 141120, byte 17640 per channel (block group 4, offset 1256)",
                               "stream stopped"}) {
        INFO("missing from the log: " << needle);
        CHECK(log.find(needle) != std::string::npos);
    }
}

TEST_CASE("a probe reports what the driver offers and starts nothing", "[engine][probe]") {
    Harness h;
    ProbeReport report = ProbeDriver(h.factory, kClsid, nullptr);
    REQUIRE(report.ok);
    CHECK(report.online);
    CHECK(report.driver_name == "Fake ASIO");
    CHECK(report.output_channels == 2);
    CHECK(report.buffer_preferred == 1024);
    CHECK(report.pcm_sample_type == "Int32LSB");
    CHECK(report.native_dsd);
    CHECK(report.dsd_sample_type == "DSDInt8LSB1");
    REQUIRE(report.rates.size() == 4);
    CHECK(report.rates[0].name == "DSD64");
    CHECK(report.rates[0].native);
    CHECK(report.rates[0].dop);
    CHECK(report.rates[3].name == "DSD512");
    CHECK(report.rates[3].native);
    CHECK(report.rates[3].dop);

    // Questions only: no buffers, no stream, and the driver is back in PCM mode and released.
    CHECK_FALSE(h.state->Called("createBuffers:1024"));
    CHECK_FALSE(h.state->Called("start"));
    CHECK(h.state->io_format.load() == 0);
    CHECK(h.state->released.load() == 1);
    CHECK(h.state->IndexOf("SetIoFormat:PCM") > h.state->IndexOf("SetIoFormat:DSD"));

    const nlohmann::json json = nlohmann::json::parse(SerializeProbeReport(report));
    CHECK(json.at("ok").get<bool>());
    CHECK(json.at("online").get<bool>());
    CHECK(json.at("native_dsd").at("supported").get<bool>());
    CHECK(json.at("native_dsd").at("sample_type").get<std::string>() == "DSDInt8LSB1");
    CHECK(json.at("rates").at("DSD128").at("dop_carrier_hz").get<int>() == 352800);
    CHECK(json.at("rates").at("DSD64").at("dop").get<bool>());
}

TEST_CASE("a probe of a DAC without DSD or high carrier rates says so", "[engine][probe]") {
    Harness h;
    h.state->script.can_do_dsd = false;
    h.state->script.pcm_rates = {44100, 48000, 88200, 96000, 176400};
    const ProbeReport report = ProbeDriver(h.factory, kClsid, nullptr);
    REQUIRE(report.ok);
    CHECK_FALSE(report.native_dsd);
    CHECK(report.dsd_sample_type.empty());
    CHECK(report.rates[0].dop);       // DSD64 carrier 176.4 kHz
    CHECK_FALSE(report.rates[1].dop);  // DSD128 needs 352.8 kHz
    for (const RateSupport& rate : report.rates) {
        CHECK_FALSE(rate.native);
    }
    CHECK_FALSE(h.state->Called("SetIoFormat:DSD"));
}

TEST_CASE("a probe of an offline DAC reports online false", "[engine][probe]") {
    Harness h;
    h.state->script.init_ok = false;
    h.state->script.error_message = "no device";
    const ProbeReport report = ProbeDriver(h.factory, kClsid, nullptr);
    CHECK_FALSE(report.ok);
    CHECK_FALSE(report.online);
    CHECK(report.error.find("no device") != std::string::npos);
    CHECK(h.state->released.load() == 1);
    const nlohmann::json json = nlohmann::json::parse(SerializeProbeReport(report));
    CHECK_FALSE(json.at("online").get<bool>());
}

TEST_CASE("a probe of a driver that will not load reports the reason", "[engine][probe]") {
    Harness h;
    h.factory = [](const std::string&, std::string* error) -> IASIO* {
        *error = "CoCreateInstance failed (HRESULT 0x80040154)";
        return nullptr;
    };
    const ProbeReport report = ProbeDriver(h.factory, kClsid, nullptr);
    CHECK_FALSE(report.ok);
    CHECK_FALSE(report.online);
    CHECK(report.error.find("0x80040154") != std::string::npos);
}

// --- host session ------------------------------------------------------------------------------

namespace {

PipeRequest Request(PipeCommand command) {
    PipeRequest request;
    request.cmd = command;
    return request;
}

}  // namespace

TEST_CASE("a session runs open, play, status, pause, seek and stop", "[session]") {
    Harness h;
    h.spec.bytes_per_channel = 40000;
    h.state->script.tick_ms = 2;
    h.Write();
    HostSession session(h.factory, nullptr, nullptr);

    // Nothing is open yet.
    PipeResponse response = session.Handle(Request(PipeCommand::Play));
    CHECK_FALSE(response.ok);
    CHECK(response.error == "no track is open");
    CHECK_FALSE(session.exit_requested());

    PipeRequest open = Request(PipeCommand::Open);
    open.path = Utf8FromWide(h.params.path.wstring());
    open.clsid = kClsid;
    open.profile.silence_ms = kSilenceMs;
    response = session.Handle(open);
    REQUIRE(response.ok);
    CHECK(response.mode == "DSD64 Native (LSB1)");
    CHECK(response.duration_ms == 113);  // 40000 bytes at DSD64
    CHECK_FALSE(response.playing);

    response = session.Handle(Request(PipeCommand::Play));
    REQUIRE(response.ok);
    CHECK(response.playing);

    response = session.Handle(Request(PipeCommand::Status));
    CHECK(response.ok);
    CHECK(response.error.empty());

    PipeRequest pause = Request(PipeCommand::Pause);
    pause.paused = true;
    response = session.Handle(pause);
    CHECK(response.ok);
    CHECK_FALSE(response.playing);
    pause.paused = false;
    response = session.Handle(pause);
    CHECK(response.ok);
    CHECK(response.playing);

    PipeRequest seek = Request(PipeCommand::Seek);
    seek.time_ms = 50;
    CHECK(session.Handle(seek).ok);

    REQUIRE(WaitFor([&] { return session.Handle(Request(PipeCommand::Status)).eof; }));

    response = session.Handle(Request(PipeCommand::Stop));
    CHECK(response.ok);
    CHECK(response.eof);
    CHECK_FALSE(response.playing);
    CHECK(session.exit_requested());
    CHECK_FALSE(session.engine_open());
    CHECK(h.state->released.load() == 1);
}

TEST_CASE("a session reports a failed open and stays usable", "[session]") {
    Harness h;
    h.Write();
    HostSession session(h.factory, nullptr, nullptr);

    PipeRequest open = Request(PipeCommand::Open);
    open.path = Utf8FromWide((h.dir.path() / L"missing.dsf").wstring());
    open.clsid = kClsid;
    PipeResponse response = session.Handle(open);
    CHECK_FALSE(response.ok);
    CHECK_FALSE(response.error.empty());
    CHECK_FALSE(session.exit_requested());

    open.path = Utf8FromWide(h.params.path.wstring());
    response = session.Handle(open);
    CHECK(response.ok);
}

TEST_CASE("Shutdown stops playback and releases the driver", "[session]") {
    Harness h;
    h.spec.bytes_per_channel = 40000;
    h.state->script.tick_ms = 2;
    h.Write();
    HostSession session(h.factory, nullptr, nullptr);

    PipeRequest open = Request(PipeCommand::Open);
    open.path = Utf8FromWide(h.params.path.wstring());
    open.clsid = kClsid;
    REQUIRE(session.Handle(open).ok);
    REQUIRE(session.Handle(Request(PipeCommand::Play)).ok);
    REQUIRE(WaitFor([&] { return h.state->buffer_switches.load() > 5; }));

    session.Shutdown();
    CHECK(session.exit_requested());
    CHECK(h.state->released.load() == 1);
    CHECK(h.state->Called("stop"));
}

TEST_CASE("opening a UTF-8 path with non-ASCII characters works", "[session]") {
    Harness h;
    h.spec.bytes_per_channel = 8000;
    h.params.path = WriteDsf(h.dir, h.spec, L"M\u00fasica \u97f3\u697d.dsf");
    HostSession session(h.factory, nullptr, nullptr);
    PipeRequest open = Request(PipeCommand::Open);
    open.path = Utf8FromWide(h.params.path.wstring());
    open.clsid = kClsid;
    const PipeResponse response = session.Handle(open);
    CHECK(response.ok);
    CHECK(response.duration_ms == 22);
}
