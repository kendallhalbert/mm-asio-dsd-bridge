#include "common/bit_reverse.hpp"
#include "host/dsd_packer.hpp"

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstdint>
#include <vector>

using namespace mmb;
using namespace mmb::host;

namespace {

std::vector<std::uint8_t> Pack(OutputKind kind, unsigned bps, const std::vector<std::uint8_t>& src, std::uint32_t phase = 0) {
    const std::size_t units = src.size() / SourceBytesPerUnit(kind);
    std::vector<std::uint8_t> out(units * OutputBytesPerUnit(kind), 0xEE);
    PackUnits(kind, bps, src.data(), units, out.data(), phase);
    return out;
}

}  // namespace

TEST_CASE("unit sizes per output kind", "[packer]") {
    CHECK(OutputBytesPerUnit(OutputKind::NativeLSB1) == 1);
    CHECK(OutputBytesPerUnit(OutputKind::NativeMSB1) == 1);
    CHECK(OutputBytesPerUnit(OutputKind::DoPInt32LSB) == 4);
    CHECK(OutputBytesPerUnit(OutputKind::DoPInt32MSB) == 4);
    CHECK(OutputBytesPerUnit(OutputKind::DoPInt24LSB) == 3);
    CHECK(OutputBytesPerUnit(OutputKind::DoPInt24MSB) == 3);
    CHECK(SourceBytesPerUnit(OutputKind::NativeLSB1) == 1);
    CHECK(SourceBytesPerUnit(OutputKind::DoPInt24MSB) == 2);
    CHECK_FALSE(IsDoP(OutputKind::NativeMSB1));
    CHECK(IsDoP(OutputKind::DoPInt32LSB));
}

TEST_CASE("DoP markers alternate 0x05 then 0xFA", "[packer]") {
    CHECK(DoPMarker(0) == 0x05);
    CHECK(DoPMarker(1) == 0xFA);
    CHECK(DoPMarker(2) == 0x05);
    CHECK(DoPMarker(0xFFFFFFFFu) == 0xFA);
}

TEST_CASE("native LSB1 copies an LSB-first source and reverses an MSB-first one", "[packer]") {
    const std::vector<std::uint8_t> src = {0x01, 0x80, 0x69, 0xF0, 0x00};
    CHECK(Pack(OutputKind::NativeLSB1, 1, src) == src);

    const std::vector<std::uint8_t> reversed = {0x80, 0x01, 0x96, 0x0F, 0x00};
    CHECK(Pack(OutputKind::NativeLSB1, 8, src) == reversed);
}

TEST_CASE("native MSB1 reverses an LSB-first source and copies an MSB-first one", "[packer]") {
    const std::vector<std::uint8_t> src = {0x01, 0x80, 0x69, 0xF0, 0x00};
    const std::vector<std::uint8_t> reversed = {0x80, 0x01, 0x96, 0x0F, 0x00};
    CHECK(Pack(OutputKind::NativeMSB1, 1, src) == reversed);
    CHECK(Pack(OutputKind::NativeMSB1, 8, src) == src);
}

TEST_CASE("native packing is a bijection over every byte value", "[packer]") {
    std::vector<std::uint8_t> all(256);
    for (std::size_t index = 0; index < all.size(); ++index) {
        all[index] = static_cast<std::uint8_t>(index);
    }
    for (const unsigned bps : {1u, 8u}) {
        for (const OutputKind kind : {OutputKind::NativeLSB1, OutputKind::NativeMSB1}) {
            const std::vector<std::uint8_t> out = Pack(kind, bps, all);
            const bool reverse = (kind == OutputKind::NativeLSB1) ? bps == 8 : bps == 1;
            for (std::size_t index = 0; index < all.size(); ++index) {
                CHECK(out[index] == (reverse ? kBitRev[index] : all[index]));
            }
        }
    }
}

TEST_CASE("DoP from an LSB-first source puts the oldest sample in bit 15", "[packer]") {
    // The first DSD sample is bit 0 of the first byte; it must land in bit 15.
    // Marker 0x05 is the first frame.
    const std::vector<std::uint8_t> src = {0x01, 0x00};
    CHECK(Pack(OutputKind::DoPInt32LSB, 1, src) == std::vector<std::uint8_t>{0x00, 0x00, 0x80, 0x05});
    CHECK(Pack(OutputKind::DoPInt24LSB, 1, src) == std::vector<std::uint8_t>{0x00, 0x80, 0x05});
    CHECK(Pack(OutputKind::DoPInt32MSB, 1, src) == std::vector<std::uint8_t>{0x05, 0x80, 0x00, 0x00});
    CHECK(Pack(OutputKind::DoPInt24MSB, 1, src) == std::vector<std::uint8_t>{0x05, 0x80, 0x00});

    // The newest sample of the pair is bit 7 of the second byte; it lands in bit 0.
    const std::vector<std::uint8_t> newest = {0x00, 0x80};
    CHECK(Pack(OutputKind::DoPInt32LSB, 1, newest) == std::vector<std::uint8_t>{0x00, 0x01, 0x00, 0x05});
}

TEST_CASE("DoP from an MSB-first source is not reversed", "[packer]") {
    const std::vector<std::uint8_t> src = {0x80, 0x01};
    CHECK(Pack(OutputKind::DoPInt32LSB, 8, src) == std::vector<std::uint8_t>{0x00, 0x01, 0x80, 0x05});
}

TEST_CASE("DoP pairs the older byte with the high payload byte", "[packer]") {
    const std::vector<std::uint8_t> src = {0xA5, 0x3C};  // MSB-first source, so used as is
    const std::vector<std::uint8_t> out = Pack(OutputKind::DoPInt24MSB, 8, src);
    CHECK(out == std::vector<std::uint8_t>{0x05, 0xA5, 0x3C});
}

TEST_CASE("DoP markers follow the frame phase across calls", "[packer]") {
    const std::vector<std::uint8_t> src = {0x11, 0x22, 0x33, 0x44, 0x55, 0x66};  // 3 frames
    const std::vector<std::uint8_t> from_even = Pack(OutputKind::DoPInt24LSB, 8, src, 0);
    CHECK(from_even[2] == 0x05);
    CHECK(from_even[5] == 0xFA);
    CHECK(from_even[8] == 0x05);

    const std::vector<std::uint8_t> from_odd = Pack(OutputKind::DoPInt24LSB, 8, src, 1);
    CHECK(from_odd[2] == 0xFA);
    CHECK(from_odd[5] == 0x05);
    CHECK(from_odd[8] == 0xFA);

    // Splitting a run in two keeps the alternation unbroken.
    const std::vector<std::uint8_t> first(src.begin(), src.begin() + 2);
    const std::vector<std::uint8_t> rest(src.begin() + 2, src.end());
    std::vector<std::uint8_t> joined = Pack(OutputKind::DoPInt24LSB, 8, first, 0);
    const std::vector<std::uint8_t> tail = Pack(OutputKind::DoPInt24LSB, 8, rest, 1);
    joined.insert(joined.end(), tail.begin(), tail.end());
    CHECK(joined == from_even);
}

TEST_CASE("DoP frame phase wraps without breaking the alternation", "[packer]") {
    const std::vector<std::uint8_t> src = {0, 0, 0, 0};
    const std::vector<std::uint8_t> out = Pack(OutputKind::DoPInt24LSB, 8, src, 0xFFFFFFFFu);
    CHECK(out[2] == 0xFA);
    CHECK(out[5] == 0x05);
}

TEST_CASE("silence is 0x69 natively and 0x69/0x69 under running markers in DoP", "[packer]") {
    std::array<std::uint8_t, 6> native{};
    FillSilence(OutputKind::NativeLSB1, native.data(), native.size(), 0);
    for (const std::uint8_t value : native) {
        CHECK(value == 0x69);
    }
    FillSilence(OutputKind::NativeMSB1, native.data(), native.size(), 0);
    for (const std::uint8_t value : native) {
        CHECK(value == 0x69);
    }

    std::array<std::uint8_t, 12> dop{};
    FillSilence(OutputKind::DoPInt32LSB, dop.data(), 3, 0);
    CHECK(std::vector<std::uint8_t>(dop.begin(), dop.end()) ==
          std::vector<std::uint8_t>{0x00, 0x69, 0x69, 0x05, 0x00, 0x69, 0x69, 0xFA, 0x00, 0x69, 0x69, 0x05});

    std::array<std::uint8_t, 6> dop24{};
    FillSilence(OutputKind::DoPInt24MSB, dop24.data(), 2, 1);
    CHECK(std::vector<std::uint8_t>(dop24.begin(), dop24.end()) ==
          std::vector<std::uint8_t>{0xFA, 0x69, 0x69, 0x05, 0x69, 0x69});
}

TEST_CASE("zero units write nothing", "[packer]") {
    std::uint8_t sentinel = 0xEE;
    PackUnits(OutputKind::DoPInt32LSB, 1, nullptr, 0, &sentinel, 0);
    FillSilence(OutputKind::DoPInt32LSB, &sentinel, 0, 0);
    CHECK(sentinel == 0xEE);
}
