#include "dsf_fixture.hpp"
#include "host/dsf_reader.hpp"

#include <catch2/catch_test_macros.hpp>

#include <cstring>
#include <fstream>

using namespace mmb::host;
using namespace mmb_test;

namespace {

std::vector<std::uint8_t> Bytes(const std::string& text) {
    return std::vector<std::uint8_t>(text.begin(), text.end());
}

std::optional<DsfInfo> Parse(const std::string& file, std::string* error = nullptr) {
    const std::vector<std::uint8_t> bytes = Bytes(file);
    return ParseDsfHeader(bytes.data(), bytes.size(), bytes.size(), error);
}

// Overwrites `size` little-endian bytes at `offset`.
void Poke(std::string& file, std::size_t offset, std::uint64_t value, int size) {
    for (int index = 0; index < size; ++index) {
        file[offset + static_cast<std::size_t>(index)] = static_cast<char>((value >> (8 * index)) & 0xFFu);
    }
}

}  // namespace

TEST_CASE("a stereo DSD64 header parses", "[dsf]") {
    DsfSpec spec;
    spec.bytes_per_channel = 20000;
    std::string error;
    const std::optional<DsfInfo> info = Parse(BuildDsf(spec), &error);
    REQUIRE(info);
    CHECK(info->channels == 2);
    CHECK(info->sample_frequency == 2822400);
    CHECK(info->DsdMultiple() == 64);
    CHECK(info->bits_per_sample == 1);
    CHECK(info->block_size == 4096);
    CHECK(info->sample_count == 160000);
    CHECK(info->valid_bytes_per_channel == 20000);
    CHECK(info->StreamBytesPerChannel() == 20000);
    CHECK(info->data_offset == 92);
    CHECK_FALSE(info->clamped);
    // 20000 bytes * 8 samples at 2,822,400 Hz.
    CHECK(info->DurationMs() == 56);
    CHECK(DsdRateName(info->sample_frequency) == "DSD64");
}

TEST_CASE("every supported DSD clock is named", "[dsf]") {
    CHECK(DsdRateName(2822400) == "DSD64");
    CHECK(DsdRateName(5644800) == "DSD128");
    CHECK(DsdRateName(11289600) == "DSD256");
    CHECK(DsdRateName(22579200) == "DSD512");
}

TEST_CASE("an odd number of valid bytes is padded to a whole DoP pair", "[dsf]") {
    DsfSpec spec;
    spec.bytes_per_channel = 4097;
    const std::optional<DsfInfo> info = Parse(BuildDsf(spec));
    REQUIRE(info);
    CHECK(info->valid_bytes_per_channel == 4097);
    CHECK(info->StreamBytesPerChannel() == 4098);
}

TEST_CASE("multichannel files up to six channels parse", "[dsf]") {
    DsfSpec spec;
    spec.channels = 6;
    spec.bytes_per_channel = 8192;
    const std::optional<DsfInfo> info = Parse(BuildDsf(spec));
    REQUIRE(info);
    CHECK(info->channels == 6);
    CHECK(info->valid_bytes_per_channel == 8192);
}

TEST_CASE("DSD128 header with 8-bit samples and a non-default block size", "[dsf]") {
    DsfSpec spec;
    spec.frequency = 5644800;
    spec.bits_per_sample = 8;
    spec.block_size = 2048;
    spec.bytes_per_channel = 5000;
    const std::optional<DsfInfo> info = Parse(BuildDsf(spec));
    REQUIRE(info);
    CHECK(info->DsdMultiple() == 128);
    CHECK(info->bits_per_sample == 8);
    CHECK(info->block_size == 2048);
}

TEST_CASE("headers the bridge cannot play are rejected with a reason", "[dsf]") {
    DsfSpec spec;
    const std::string good = BuildDsf(spec);
    std::string error;

    SECTION("too short") {
        const std::vector<std::uint8_t> bytes = Bytes(good.substr(0, 91));
        CHECK_FALSE(ParseDsfHeader(bytes.data(), bytes.size(), bytes.size(), &error));
        CHECK(error.find("too short") != std::string::npos);
    }
    SECTION("not a DSF") {
        std::string bad = good;
        bad[0] = 'X';
        CHECK_FALSE(Parse(bad, &error));
        CHECK(error.find("DSD ") != std::string::npos);
    }
    SECTION("fmt chunk missing") {
        std::string bad = good;
        bad[0x1C] = 'x';
        CHECK_FALSE(Parse(bad, &error));
        CHECK(error.find("fmt ") != std::string::npos);
    }
    SECTION("data chunk missing") {
        std::string bad = good;
        bad[0x50] = 'x';
        CHECK_FALSE(Parse(bad, &error));
        CHECK(error.find("data") != std::string::npos);
    }
    SECTION("format version") {
        std::string bad = good;
        Poke(bad, 0x28, 2, 4);
        CHECK_FALSE(Parse(bad, &error));
        CHECK(error.find("version") != std::string::npos);
    }
    SECTION("format id") {
        std::string bad = good;
        Poke(bad, 0x2C, 1, 4);
        CHECK_FALSE(Parse(bad, &error));
        CHECK(error.find("format id") != std::string::npos);
    }
    SECTION("zero channels") {
        std::string bad = good;
        Poke(bad, 0x34, 0, 4);
        CHECK_FALSE(Parse(bad, &error));
        CHECK(error.find("channel") != std::string::npos);
    }
    SECTION("seven channels") {
        std::string bad = good;
        Poke(bad, 0x34, 7, 4);
        CHECK_FALSE(Parse(bad, &error));
        CHECK(error.find("channel") != std::string::npos);
    }
    SECTION("sample frequency") {
        std::string bad = good;
        Poke(bad, 0x38, 44100, 4);
        CHECK_FALSE(Parse(bad, &error));
        CHECK(error.find("44100") != std::string::npos);
    }
    SECTION("bits per sample") {
        std::string bad = good;
        Poke(bad, 0x3C, 16, 4);
        CHECK_FALSE(Parse(bad, &error));
        CHECK(error.find("bits_per_sample") != std::string::npos);
    }
    SECTION("zero block size") {
        std::string bad = good;
        Poke(bad, 0x48, 0, 4);
        CHECK_FALSE(Parse(bad, &error));
        CHECK(error.find("block size") != std::string::npos);
    }
    SECTION("block size over one MiB") {
        std::string bad = good;
        Poke(bad, 0x48, (1u << 20) + 1, 4);
        CHECK_FALSE(Parse(bad, &error));
        CHECK(error.find("block size") != std::string::npos);
    }
    SECTION("data chunk smaller than its header") {
        std::string bad = good;
        Poke(bad, 0x54, 4, 8);
        CHECK_FALSE(Parse(bad, &error));
        CHECK(error.find("data chunk") != std::string::npos);
    }
    SECTION("no audio") {
        DsfSpec empty;
        empty.bytes_per_channel = 0;
        empty.sample_count = 0;
        std::string bad = BuildDsf(empty);
        CHECK_FALSE(Parse(bad, &error));
        CHECK(error.find("no audio") != std::string::npos);
    }
}

TEST_CASE("a file shorter than its header promises is clamped to the audio it holds", "[dsf]") {
    DsfSpec spec;
    spec.bytes_per_channel = 3 * 4096;  // three block groups on disk
    spec.sample_count = 8ull * 5 * 4096;  // the header claims five
    std::string file = BuildDsf(spec);

    const std::optional<DsfInfo> declared = Parse(file);
    REQUIRE(declared);
    // The data chunk is complete here; only sample_count overstates it.
    CHECK(declared->valid_bytes_per_channel == 3 * 4096);
    CHECK(declared->clamped);

    // Cut the file in the middle of the third block group.
    file.resize(92 + 2 * 2 * 4096 + 100);
    const std::optional<DsfInfo> cut = Parse(file);
    REQUIRE(cut);
    CHECK(cut->valid_bytes_per_channel == 2 * 4096);
    CHECK(cut->clamped);
}

TEST_CASE("the data chunk size bounds the audio ahead of trailing tags", "[dsf]") {
    DsfSpec spec;
    spec.bytes_per_channel = 8192;
    spec.trailing_bytes = 500;
    const std::optional<DsfInfo> info = Parse(BuildDsf(spec));
    REQUIRE(info);
    CHECK(info->valid_bytes_per_channel == 8192);
    CHECK_FALSE(info->clamped);
}

TEST_CASE("DsfReader opens a file and reads across block boundaries", "[dsf]") {
    TempDir dir;
    DsfSpec spec;
    spec.channels = 2;
    spec.bytes_per_channel = 10000;  // two full blocks and a partial third
    const std::filesystem::path path = WriteDsf(dir, spec);
    const std::vector<std::vector<std::uint8_t>> expected = ExpectedChannels(spec);

    DsfReader reader;
    std::string error;
    REQUIRE(reader.Open(path, &error));
    CHECK(reader.IsOpen());

    std::vector<std::uint8_t> left(6000);
    std::vector<std::uint8_t> right(6000);
    std::uint8_t* dst[2] = {left.data(), right.data()};

    // 4000..9999 spans the second block, the block boundary at 8192 and the third.
    REQUIRE(reader.ReadRange(4000, 6000, dst, &error));
    CHECK(std::memcmp(left.data(), expected[0].data() + 4000, 6000) == 0);
    CHECK(std::memcmp(right.data(), expected[1].data() + 4000, 6000) == 0);

    // A read that starts exactly on a block boundary.
    REQUIRE(reader.ReadRange(4096, 100, dst, &error));
    CHECK(std::memcmp(left.data(), expected[0].data() + 4096, 100) == 0);
}

TEST_CASE("reads past the valid audio are DSD silence", "[dsf]") {
    TempDir dir;
    DsfSpec spec;
    spec.bytes_per_channel = 5000;
    const std::filesystem::path path = WriteDsf(dir, spec);
    const std::vector<std::vector<std::uint8_t>> expected = ExpectedChannels(spec);

    DsfReader reader;
    std::string error;
    REQUIRE(reader.Open(path, &error));

    std::vector<std::uint8_t> left(300);
    std::vector<std::uint8_t> right(300);
    std::uint8_t* dst[2] = {left.data(), right.data()};
    REQUIRE(reader.ReadRange(4900, 300, dst, &error));
    // 100 real bytes, then 200 of padding. The block's own zero fill must not leak.
    for (std::size_t index = 0; index < 300; ++index) {
        const std::uint8_t want_left = index < 100 ? expected[0][4900 + index] : kDsfPadByte;
        const std::uint8_t want_right = index < 100 ? expected[1][4900 + index] : kDsfPadByte;
        REQUIRE(left[index] == want_left);
        REQUIRE(right[index] == want_right);
    }

    // Entirely beyond the audio.
    REQUIRE(reader.ReadRange(1000000, 64, dst, &error));
    for (std::size_t index = 0; index < 64; ++index) {
        CHECK(left[index] == kDsfPadByte);
        CHECK(right[index] == kDsfPadByte);
    }
}

TEST_CASE("the cursor API reads the stream in order, then reports the end", "[dsf]") {
    TempDir dir;
    DsfSpec spec;
    spec.bytes_per_channel = 4097;  // odd: the stream carries one pad byte
    const std::filesystem::path path = WriteDsf(dir, spec);
    const std::vector<std::vector<std::uint8_t>> expected = ExpectedChannels(spec);

    DsfReader reader;
    std::string error;
    REQUIRE(reader.Open(path, &error));
    REQUIRE(reader.info().StreamBytesPerChannel() == 4098);

    std::vector<std::uint8_t> left(1500);
    std::vector<std::uint8_t> right(1500);
    std::uint8_t* dst[2] = {left.data(), right.data()};
    std::vector<std::uint8_t> collected_left;

    for (;;) {
        const std::size_t got = reader.ReadChannelBytes(dst, 1500, &error);
        if (got == 0) {
            break;
        }
        collected_left.insert(collected_left.end(), left.begin(), left.begin() + static_cast<std::ptrdiff_t>(got));
    }
    REQUIRE(collected_left.size() == 4098);
    CHECK(std::memcmp(collected_left.data(), expected[0].data(), 4097) == 0);
    CHECK(collected_left[4097] == kDsfPadByte);
    CHECK(reader.cursor() == 4098);
}

TEST_CASE("seek positions land on DoP pair boundaries", "[dsf]") {
    TempDir dir;
    DsfSpec spec;
    spec.bytes_per_channel = 400000;  // about 1.13 s of DSD64
    const std::filesystem::path path = WriteDsf(dir, spec);

    DsfReader reader;
    std::string error;
    REQUIRE(reader.Open(path, &error));

    CHECK(reader.ByteOffsetForMs(0) == 0);
    // 10 ms is 28224 samples, which is 1764 pairs of 16 samples, 3528 bytes.
    CHECK(reader.ByteOffsetForMs(10) == 3528);
    // 1000 ms is 2,822,400 samples: 176400 pairs, 352800 bytes.
    CHECK(reader.ByteOffsetForMs(1000) == 352800);
    // Past the end clamps to the stream length.
    CHECK(reader.ByteOffsetForMs(60000) == 400000);

    for (const std::uint32_t ms : {1u, 7u, 33u, 123u, 999u}) {
        CHECK(reader.ByteOffsetForMs(ms) % 2 == 0);
    }

    reader.SeekMs(10);
    CHECK(reader.cursor() == 3528);

    // Reading from the seek point returns that exact audio.
    const std::vector<std::vector<std::uint8_t>> expected = ExpectedChannels(spec);
    std::vector<std::uint8_t> left(64);
    std::vector<std::uint8_t> right(64);
    std::uint8_t* dst[2] = {left.data(), right.data()};
    REQUIRE(reader.ReadChannelBytes(dst, 64, &error) == 64);
    CHECK(std::memcmp(left.data(), expected[0].data() + 3528, 64) == 0);
    CHECK(std::memcmp(right.data(), expected[1].data() + 3528, 64) == 0);
}

TEST_CASE("seek math follows the sample frequency", "[dsf]") {
    TempDir dir;
    DsfSpec spec;
    spec.frequency = 11289600;  // DSD256
    spec.bytes_per_channel = 10000;
    const std::filesystem::path path = WriteDsf(dir, spec);

    DsfReader reader;
    std::string error;
    REQUIRE(reader.Open(path, &error));
    // 1 ms is 11289 samples; 11289 / 16 = 705 pairs = 1410 bytes.
    CHECK(reader.ByteOffsetForMs(1) == 1410);
}

TEST_CASE("DsfReader reports a missing or malformed file", "[dsf]") {
    TempDir dir;
    DsfReader reader;
    std::string error;
    CHECK_FALSE(reader.Open(dir.path() / L"missing.dsf", &error));
    CHECK(error.find("opening the DSF file") != std::string::npos);
    CHECK_FALSE(reader.IsOpen());

    WriteFile(dir.path() / L"junk.dsf", std::string(200, 'x'));
    CHECK_FALSE(reader.Open(dir.path() / L"junk.dsf", &error));
    CHECK(error.find("not a DSF") != std::string::npos);
    CHECK_FALSE(reader.IsOpen());
}

TEST_CASE("a DSF stays readable by others while the reader has it open", "[dsf]") {
    TempDir dir;
    DsfSpec spec;
    const std::filesystem::path path = WriteDsf(dir, spec);

    DsfReader reader;
    std::string error;
    REQUIRE(reader.Open(path, &error));

    // Share flags allow another reader and even a writer, as MediaMonkey's own
    // f_dsd.dll may be scanning the same file.
    std::ifstream other(path, std::ios::binary);
    CHECK(other.good());
    std::ofstream appender(path, std::ios::binary | std::ios::app);
    CHECK(appender.good());
}
