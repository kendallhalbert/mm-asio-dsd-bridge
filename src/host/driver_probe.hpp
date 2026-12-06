#pragma once

// Capability probe for one ASIO driver: what it offers for native DSD and for
// DoP. It never creates buffers and never starts a stream, so it makes no
// sound on the DAC. It only asks questions (canSampleRate, getChannelInfo,
// kAsioCanDoIoFormat) and switches the driver to DSD and straight back to PCM
// to read the DSD sample type.

#include "host/asio_engine.hpp"

#include <cstdint>
#include <string>
#include <vector>

namespace mmb::host {

struct RateSupport {
    std::string name;  // "DSD64", ...
    std::uint32_t dsd_hz = 0;
    bool native = false;  // canSampleRate(dsd_hz) in DSD mode
    bool dop = false;     // canSampleRate(dsd_hz / 16) in PCM mode
};

struct ProbeReport {
    bool ok = false;
    // The driver loaded and initialized. False for an unplugged or powered-off
    // DAC, whose driver usually fails init().
    bool online = false;
    std::string error;
    std::string clsid;
    std::string driver_name;
    long driver_version = 0;
    long input_channels = 0;
    long output_channels = 0;
    long buffer_min = 0;
    long buffer_max = 0;
    long buffer_preferred = 0;
    long buffer_granularity = 0;
    std::string pcm_sample_type;
    bool native_dsd = false;   // the driver accepts kAsioSetIoFormat(DSD)
    std::string dsd_sample_type;
    std::vector<RateSupport> rates;
};

ProbeReport ProbeDriver(const DriverFactory& factory, const std::string& clsid, void* window);

// Pretty-printed JSON for the report, for docs/field_results/.
std::string SerializeProbeReport(const ProbeReport& report);

}  // namespace mmb::host
