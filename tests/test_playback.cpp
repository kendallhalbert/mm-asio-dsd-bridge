#include "dsf_fixture.hpp"
#include "host/dsd_stream.hpp"
#include "host/playback_pump.hpp"
#include "output_decode.hpp"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <chrono>
#include <functional>
#include <memory>
#include <thread>

using namespace mmb::host;
using namespace mmb_test;

namespace {

constexpr std::size_t kSmallChunk = 64;
constexpr std::size_t kSmallRing = 8;

DsdStreamOptions ManualRing() {
    DsdStreamOptions options;
    options.chunk_bytes = kSmallChunk;
    options.chunk_count = kSmallRing;
    options.start_worker = false;
    return options;
}

std::unique_ptr<DsfReader> OpenReader(const TempDir& dir, const DsfSpec& spec) {
    auto reader = std::make_unique<DsfReader>();
    std::string error;
    REQUIRE(reader->Open(WriteDsf(dir, spec), &error));
    return reader;
}

// The whole stream of one channel as the stream delivers it: the valid audio, then the pad byte of an odd length.
std::vector<std::uint8_t> ExpectedStream(const DsfSpec& spec, std::uint32_t channel) {
    std::vector<std::uint8_t> bytes = ExpectedChannels(spec)[channel];
    if (bytes.size() % 2 != 0) {
        bytes.push_back(kDsfPadByte);
    }
    return bytes;
}

struct Rig {
    DsfSpec spec;
    TempDir dir;
    DsdStream stream;
    std::unique_ptr<PlaybackPump> pump;
    PumpConfig config;

    Rig(const DsfSpec& s, OutputKind kind, std::size_t lead, std::size_t drain, std::uint32_t start_ms = 0) : spec(s) {
        std::string error;
        REQUIRE(stream.Start(OpenReader(dir, spec), start_ms, ManualRing(), &error));
        config.kind = kind;
        config.channels = spec.channels;
        config.source_bits_per_sample = spec.bits_per_sample;
        config.lead_silence_units = lead;
        config.drain_units = drain;
        config.max_units_per_buffer = 256;
        pump = std::make_unique<PlaybackPump>(stream, config);
    }

    std::size_t out_bytes() const { return OutputBytesPerUnit(config.kind); }

    // One Fill of `units` units; returns the raw per-channel output.
    OutputBuffers Fill(std::size_t units) {
        OutputBuffers out(spec.channels, std::vector<std::uint8_t>(units * out_bytes(), 0xEE));
        std::vector<void*> pointers;
        for (auto& channel : out) {
            pointers.push_back(channel.data());
        }
        pump->Fill(pointers.data(), units);
        return out;
    }

    // Fills in slices of `slice` units until `stop` is true, topping up the ring between slices.
    OutputBuffers Run(std::size_t slice, const std::function<bool()>& stop, std::size_t max_slices = 100000) {
        OutputBuffers all(spec.channels);
        for (std::size_t count = 0; count < max_slices && !stop(); ++count) {
            stream.Prefetch(kSmallRing);
            const OutputBuffers part = Fill(slice);
            for (std::size_t channel = 0; channel < all.size(); ++channel) {
                all[channel].insert(all[channel].end(), part[channel].begin(), part[channel].end());
            }
        }
        return all;
    }
};

bool AllSilence(OutputKind kind, const std::vector<std::uint8_t>& channel, std::size_t first_unit, std::size_t units) {
    const std::vector<DecodedUnit> decoded = DecodeUnits(kind, channel);
    for (std::size_t index = first_unit; index < first_unit + units; ++index) {
        if (decoded[index].hi != 0x69 || (IsDoP(kind) && decoded[index].lo != 0x69)) {
            return false;
        }
    }
    return true;
}

// Decodes every channel back to source-order DSD bytes (the .dsf byte order the file had) and
// returns the audio units, dropping silence.
std::vector<std::uint8_t> AudioBytes(OutputKind kind, unsigned source_bps, const std::vector<std::uint8_t>& channel) {
    return ExtractAudio(kind, source_bps, channel);
}

}  // namespace

TEST_CASE("the stream delivers the whole file, then the end", "[stream]") {
    TempDir dir;
    DsfSpec spec;
    spec.bytes_per_channel = 9001;  // odd: ends with a pad byte
    DsdStream stream;
    DsdStreamOptions options;
    options.chunk_bytes = 1024;
    options.chunk_count = 4;
    std::string error;
    REQUIRE(stream.Start(OpenReader(dir, spec), 0, options, &error));
    REQUIRE(stream.WaitPrimed(2000));

    std::vector<std::uint8_t> left;
    std::vector<std::uint8_t> right;
    std::vector<std::uint8_t> l(700);
    std::vector<std::uint8_t> r(700);
    std::uint8_t* dst[2] = {l.data(), r.data()};
    bool end = false;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while (!end && std::chrono::steady_clock::now() < deadline) {
        const StreamRead read = stream.Read(dst, 700);
        left.insert(left.end(), l.begin(), l.begin() + static_cast<std::ptrdiff_t>(read.bytes));
        right.insert(right.end(), r.begin(), r.begin() + static_cast<std::ptrdiff_t>(read.bytes));
        end = read.end;
        if (read.bytes == 0 && !read.end) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    }
    REQUIRE(end);
    CHECK(left == ExpectedStream(spec, 0));
    CHECK(right == ExpectedStream(spec, 1));
    CHECK(stream.TakeError().empty());
    // After the end, further reads stay at the end.
    const StreamRead again = stream.Read(dst, 700);
    CHECK(again.bytes == 0);
    CHECK(again.end);
}

TEST_CASE("a seek discards what was buffered and resumes at the target", "[stream]") {
    TempDir dir;
    DsfSpec spec;
    spec.bytes_per_channel = 40000;
    DsdStream stream;
    std::string error;
    REQUIRE(stream.Start(OpenReader(dir, spec), 0, ManualRing(), &error));

    // Fill the ring completely with data for epoch 1.
    CHECK(stream.Prefetch(100) == kSmallRing);
    std::vector<std::uint8_t> l(32);
    std::vector<std::uint8_t> r(32);
    std::uint8_t* dst[2] = {l.data(), r.data()};
    REQUIRE(stream.Read(dst, 32).bytes == 32);
    CHECK(l[0] == PatternByte(0, 0));

    // 10 ms is byte 3528 of every channel.
    stream.Seek(10);
    CHECK(stream.HasData() == false);  // every buffered chunk is stale
    CHECK(stream.Read(dst, 32).bytes == 0);

    CHECK(stream.Prefetch(100) > 0);
    REQUIRE(stream.HasData());
    REQUIRE(stream.Read(dst, 32).bytes == 32);
    for (std::size_t index = 0; index < 32; ++index) {
        REQUIRE(l[index] == PatternByte(0, 3528 + index));
        REQUIRE(r[index] == PatternByte(1, 3528 + index));
    }
    CHECK(stream.position_bytes() == 3528 + 32);
    CHECK(stream.position_ms() == (3528u + 32u) * 8u * 1000u / 2822400u);
}

TEST_CASE("starting at an offset starts the audio there", "[stream]") {
    TempDir dir;
    DsfSpec spec;
    spec.bytes_per_channel = 40000;
    DsdStream stream;
    std::string error;
    REQUIRE(stream.Start(OpenReader(dir, spec), 10, ManualRing(), &error));
    stream.Prefetch(100);
    std::vector<std::uint8_t> l(16);
    std::vector<std::uint8_t> r(16);
    std::uint8_t* dst[2] = {l.data(), r.data()};
    REQUIRE(stream.Read(dst, 16).bytes == 16);
    CHECK(l[0] == PatternByte(0, 3528));
}

TEST_CASE("seeking past the end yields an immediate end", "[stream]") {
    TempDir dir;
    DsfSpec spec;
    spec.bytes_per_channel = 4000;
    DsdStream stream;
    std::string error;
    REQUIRE(stream.Start(OpenReader(dir, spec), 0, ManualRing(), &error));
    stream.Seek(60000);
    stream.Prefetch(10);
    std::vector<std::uint8_t> l(16);
    std::vector<std::uint8_t> r(16);
    std::uint8_t* dst[2] = {l.data(), r.data()};
    const StreamRead read = stream.Read(dst, 16);
    CHECK(read.bytes == 0);
    CHECK(read.end);
}

TEST_CASE("a stream rejects options it cannot honor", "[stream]") {
    TempDir dir;
    DsfSpec spec;
    DsdStream stream;
    std::string error;
    DsdStreamOptions odd = ManualRing();
    odd.chunk_bytes = 63;
    CHECK_FALSE(stream.Start(OpenReader(dir, spec), 0, odd, &error));
    DsdStreamOptions tiny = ManualRing();
    tiny.chunk_count = 1;
    CHECK_FALSE(stream.Start(OpenReader(dir, spec), 0, tiny, &error));
    CHECK_FALSE(stream.Start(nullptr, 0, ManualRing(), &error));
    CHECK_FALSE(stream.running());
}

// --- pump ----------------------------------------------------------------------------------

TEST_CASE("native playback is exactly lead-in, audio, drain", "[pump]") {
    for (const OutputKind kind : {OutputKind::NativeLSB1, OutputKind::NativeMSB1}) {
        DsfSpec spec;
        spec.bytes_per_channel = 1000;
        const std::size_t lead = 10;
        const std::size_t drain = 5;
        Rig rig(spec, kind, lead, drain);
        rig.pump->Play();
        // Slices of 7 units put every state change in the middle of a buffer.
        const OutputBuffers out = rig.Run(7, [&] { return rig.pump->finished(); });

        REQUIRE(rig.pump->finished());
        for (std::uint32_t channel = 0; channel < spec.channels; ++channel) {
            const std::vector<std::uint8_t>& bytes = out[channel];
            REQUIRE(bytes.size() >= lead + 1000 + drain);
            CHECK(AllSilence(kind, bytes, 0, lead));
            const std::vector<std::uint8_t> expected = ExpectedStream(spec, channel);
            for (std::size_t index = 0; index < expected.size(); ++index) {
                const std::uint8_t source = expected[index];
                const bool reversed = (kind == OutputKind::NativeLSB1) ? false : true;
                REQUIRE(bytes[lead + index] == (reversed ? mmb::kBitRev[source] : source));
            }
            // The tail is silence: the drain plus the rest of the last slice.
            const std::size_t tail = bytes.size() - (lead + expected.size());
            CHECK(tail >= drain);
            CHECK(tail < drain + 2 * 7);
            CHECK(AllSilence(kind, bytes, lead + expected.size(), tail));
        }
        const PumpCounters counters = rig.pump->counters();
        CHECK(counters.audio_units == 1000);
        CHECK(counters.underruns == 0);
    }
}

TEST_CASE("DoP output keeps unbroken alternating markers and the right payload in every format", "[pump]") {
    const OutputKind kinds[] = {OutputKind::DoPInt32LSB, OutputKind::DoPInt24LSB, OutputKind::DoPInt32MSB,
                                OutputKind::DoPInt24MSB};
    for (const OutputKind kind : kinds) {
        for (const unsigned bps : {1u, 8u}) {
            DsfSpec spec;
            spec.bits_per_sample = bps;
            spec.bytes_per_channel = 1000;
            Rig rig(spec, kind, 4, 6);  // a lead of 4 is raised to the 32-frame minimum
            REQUIRE(rig.pump->config().lead_silence_units == kMinDoPMarkerFrames);
            rig.pump->Play();
            const OutputBuffers out = rig.Run(13, [&] { return rig.pump->finished(); });
            REQUIRE(rig.pump->finished());

            for (std::uint32_t channel = 0; channel < spec.channels; ++channel) {
                const std::vector<DecodedUnit> units = DecodeUnits(kind, out[channel]);
                REQUIRE(units.size() >= kMinDoPMarkerFrames + 500);
                // Markers alternate from the very first frame to the last, across every state change.
                for (std::size_t index = 0; index < units.size(); ++index) {
                    REQUIRE(units[index].marker == ((index & 1) != 0 ? 0xFA : 0x05));
                }
                // 32 silent frames, then 500 audio frames carrying the 1000 source bytes.
                CHECK(AllSilence(kind, out[channel], 0, kMinDoPMarkerFrames));
                const std::vector<std::uint8_t> expected = ExpectedStream(spec, channel);
                for (std::size_t frame = 0; frame < 500; ++frame) {
                    const DecodedUnit& unit = units[kMinDoPMarkerFrames + frame];
                    const std::uint8_t b0 = expected[frame * 2];
                    const std::uint8_t b1 = expected[frame * 2 + 1];
                    // DoP wants the oldest sample in bit 15: an LSB-first source is reversed.
                    REQUIRE(unit.hi == (bps == 1 ? mmb::kBitRev[b0] : b0));
                    REQUIRE(unit.lo == (bps == 1 ? mmb::kBitRev[b1] : b1));
                }
                CHECK(AllSilence(kind, out[channel], kMinDoPMarkerFrames + 500, units.size() - kMinDoPMarkerFrames - 500));
            }
            CHECK(rig.pump->counters().audio_units == 500);
        }
    }
}

TEST_CASE("a new pump is silent until Play and Stop ends it from idle", "[pump]") {
    DsfSpec spec;
    Rig rig(spec, OutputKind::NativeLSB1, 3, 3);
    rig.stream.Prefetch(kSmallRing);
    const OutputBuffers idle = rig.Fill(20);
    CHECK(AllSilence(OutputKind::NativeLSB1, idle[0], 0, 20));
    CHECK(rig.pump->state() == PumpState::Idle);

    rig.pump->Stop();
    rig.Fill(4);
    CHECK(rig.pump->stopped());
    CHECK(rig.pump->counters().audio_units == 0);
}

TEST_CASE("pause fades through exact silence and resume loses no audio", "[pump]") {
    DsfSpec spec;
    spec.bytes_per_channel = 2000;
    const std::size_t lead = 16;
    Rig rig(spec, OutputKind::NativeLSB1, lead, 4);
    rig.pump->Play();

    OutputBuffers all(spec.channels);
    const auto append = [&](const OutputBuffers& part) {
        for (std::size_t channel = 0; channel < all.size(); ++channel) {
            all[channel].insert(all[channel].end(), part[channel].begin(), part[channel].end());
        }
    };

    rig.stream.Prefetch(kSmallRing);
    append(rig.Fill(lead + 100));  // lead-in, then 100 audio units
    CHECK(rig.pump->state() == PumpState::Playing);

    rig.pump->Pause();
    rig.stream.Prefetch(kSmallRing);
    const OutputBuffers lead_out = rig.Fill(lead);
    append(lead_out);
    CHECK(AllSilence(OutputKind::NativeLSB1, lead_out[0], 0, lead));
    CHECK(rig.pump->state() == PumpState::Paused);

    append(rig.Fill(50));  // paused: silence
    CHECK(rig.pump->state() == PumpState::Paused);

    rig.pump->Play();
    append(rig.Fill(lead));  // lead-in again
    CHECK(rig.pump->state() == PumpState::Playing);

    append(rig.Run(11, [&] { return rig.pump->finished(); }));

    // Everything that is not silence is the file, in order, with nothing repeated or skipped.
    for (std::uint32_t channel = 0; channel < spec.channels; ++channel) {
        const std::vector<std::uint8_t> audio = AudioBytes(OutputKind::NativeLSB1, 1, all[channel]);
        CHECK(audio == ExpectedStream(spec, channel));
    }
}

TEST_CASE("stop plays the lead-out and then reports stopped", "[pump]") {
    DsfSpec spec;
    spec.bytes_per_channel = 2000;
    const std::size_t lead = 12;
    Rig rig(spec, OutputKind::NativeLSB1, lead, 4);
    rig.pump->Play();
    rig.stream.Prefetch(kSmallRing);
    rig.Fill(lead + 40);

    rig.pump->Stop();
    CHECK_FALSE(rig.pump->stopped());
    const OutputBuffers out = rig.Fill(lead - 1);
    CHECK(AllSilence(OutputKind::NativeLSB1, out[0], 0, lead - 1));
    CHECK_FALSE(rig.pump->stopped());
    rig.Fill(1);
    CHECK(rig.pump->stopped());
    CHECK_FALSE(rig.pump->finished());
    // Stays silent afterwards.
    const OutputBuffers after = rig.Fill(30);
    CHECK(AllSilence(OutputKind::NativeLSB1, after[0], 0, 30));
}

TEST_CASE("a seek goes silent, then lead-in, then audio from the target", "[pump]") {
    DsfSpec spec;
    spec.bytes_per_channel = 20000;
    const std::size_t lead = 8;
    Rig rig(spec, OutputKind::NativeLSB1, lead, 4);
    rig.pump->Play();
    rig.stream.Prefetch(kSmallRing);
    rig.Fill(lead + 30);
    REQUIRE(rig.pump->state() == PumpState::Playing);

    rig.stream.Seek(10);  // byte 3528
    rig.pump->NotifySeek();

    // Nothing has been read for the new position yet, so the output is silence.
    const OutputBuffers waiting = rig.Fill(40);
    CHECK(AllSilence(OutputKind::NativeLSB1, waiting[0], 0, 40));
    CHECK(rig.pump->state() == PumpState::Seeking);

    rig.stream.Prefetch(kSmallRing);
    const OutputBuffers resumed = rig.Fill(lead + 20);
    CHECK(AllSilence(OutputKind::NativeLSB1, resumed[0], 0, lead));
    for (std::size_t index = 0; index < 20; ++index) {
        REQUIRE(resumed[0][lead + index] == PatternByte(0, 3528 + index));
        REQUIRE(resumed[1][lead + index] == PatternByte(1, 3528 + index));
    }
    CHECK(rig.pump->state() == PumpState::Playing);
}

TEST_CASE("a seek while paused takes effect when playback resumes", "[pump]") {
    DsfSpec spec;
    spec.bytes_per_channel = 20000;
    Rig rig(spec, OutputKind::NativeLSB1, 4, 4);
    rig.pump->Play();
    rig.stream.Prefetch(kSmallRing);
    rig.Fill(40);
    rig.pump->Pause();
    rig.Fill(4);
    REQUIRE(rig.pump->state() == PumpState::Paused);

    rig.stream.Seek(10);
    rig.pump->NotifySeek();
    rig.Fill(10);
    CHECK(rig.pump->state() == PumpState::Paused);

    rig.pump->Play();
    // The first Fill after the seek frees the stale chunks (the worker thread
    // would refill them at once); nothing for the new position exists yet.
    const OutputBuffers waiting = rig.Fill(1);
    CHECK(AllSilence(OutputKind::NativeLSB1, waiting[0], 0, 1));
    CHECK(rig.pump->state() == PumpState::Seeking);
    rig.stream.Prefetch(kSmallRing);
    const OutputBuffers out = rig.Fill(4 + 8);
    CHECK(AllSilence(OutputKind::NativeLSB1, out[0], 0, 4));
    for (std::size_t index = 0; index < 8; ++index) {
        REQUIRE(out[0][4 + index] == PatternByte(0, 3528 + index));
    }
}

TEST_CASE("an empty ring is an underrun: silence, counted, nothing lost", "[pump]") {
    DsfSpec spec;
    spec.bytes_per_channel = 1000;
    Rig rig(spec, OutputKind::NativeLSB1, 0, 2);
    rig.pump->Play();

    OutputBuffers all(spec.channels);
    const auto append = [&](const OutputBuffers& part) {
        for (std::size_t channel = 0; channel < all.size(); ++channel) {
            all[channel].insert(all[channel].end(), part[channel].begin(), part[channel].end());
        }
    };

    rig.stream.Prefetch(1);  // one 64-byte chunk
    append(rig.Fill(100));   // 64 audio units, then 36 units of underrun
    CHECK(rig.pump->counters().underruns == 1);
    append(rig.Fill(10));  // still empty
    CHECK(rig.pump->counters().underruns == 2);

    append(rig.Run(50, [&] { return rig.pump->finished(); }));
    const std::vector<std::uint8_t> audio = AudioBytes(OutputKind::NativeLSB1, 1, all[0]);
    CHECK(audio == ExpectedStream(spec, 0));
    CHECK(rig.pump->counters().underruns >= 2);
}

TEST_CASE("every buffer size works when states change mid-buffer", "[pump]") {
    for (const std::size_t slice : {1u, 2u, 3u, 5u, 64u, 255u, 256u}) {
        DsfSpec spec;
        spec.bytes_per_channel = 700;
        Rig rig(spec, OutputKind::DoPInt24LSB, 40, 9);
        rig.pump->Play();
        const OutputBuffers out = rig.Run(slice, [&] { return rig.pump->finished(); });
        REQUIRE(rig.pump->finished());
        const std::vector<DecodedUnit> units = DecodeUnits(OutputKind::DoPInt24LSB, out[0]);
        for (std::size_t index = 0; index < units.size(); ++index) {
            REQUIRE(units[index].marker == ((index & 1) != 0 ? 0xFA : 0x05));
        }
        CHECK(rig.pump->counters().audio_units == 350);
    }
}
