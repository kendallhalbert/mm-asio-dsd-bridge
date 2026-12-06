#include "host/driver_probe.hpp"

#include "host/dsf_reader.hpp"

#include <nlohmann/json.hpp>

namespace mmb::host {
namespace {

constexpr std::uint32_t kDsdClocks[] = {2822400u, 5644800u, 11289600u, 22579200u};

struct DriverGuard {
    explicit DriverGuard(IASIO* driver) : driver(driver) {}
    ~DriverGuard() {
        if (driver != nullptr) {
            driver->Release();
        }
    }
    DriverGuard(const DriverGuard&) = delete;
    DriverGuard& operator=(const DriverGuard&) = delete;
    IASIO* driver;
};

std::string FirstOutputType(IASIO& driver) {
    ASIOChannelInfo info{};
    info.channel = 0;
    info.isInput = ASIOFalse;
    if (driver.getChannelInfo(&info) != ASE_OK) {
        return "unknown";
    }
    return AsioSampleTypeName(info.type);
}

}  // namespace

ProbeReport ProbeDriver(const DriverFactory& factory, const std::string& clsid, void* window) {
    ProbeReport report;
    report.clsid = clsid;

    std::string error;
    IASIO* raw = factory(clsid, &error);
    if (raw == nullptr) {
        report.error = error.empty() ? "could not create the ASIO driver" : error;
        return report;
    }
    DriverGuard guard(raw);
    IASIO& driver = *raw;

    if (driver.init(window) == ASIOFalse) {
        char message[256] = {};
        driver.getErrorMessage(message);
        message[sizeof(message) - 1] = '\0';
        report.error = std::string("the ASIO driver failed to initialize: ") + message;
        return report;
    }
    report.online = true;

    char name[256] = {};
    driver.getDriverName(name);
    name[sizeof(name) - 1] = '\0';
    report.driver_name = name;
    report.driver_version = driver.getDriverVersion();

    if (driver.getChannels(&report.input_channels, &report.output_channels) != ASE_OK) {
        report.error = "getChannels failed";
        return report;
    }
    if (driver.getBufferSize(&report.buffer_min, &report.buffer_max, &report.buffer_preferred,
                             &report.buffer_granularity) != ASE_OK) {
        report.error = "getBufferSize failed";
        return report;
    }
    report.pcm_sample_type = FirstOutputType(driver);

    for (const std::uint32_t clock : kDsdClocks) {
        RateSupport rate;
        rate.dsd_hz = clock;
        rate.name = DsdRateName(clock);
        rate.dop = driver.canSampleRate(static_cast<double>(clock / 16u)) == ASE_OK;
        report.rates.push_back(rate);
    }

    ASIOIoFormat dsd{};
    dsd.FormatType = kASIODSDFormat;
    if (driver.future(kAsioCanDoIoFormat, &dsd) == ASE_SUCCESS &&
        driver.future(kAsioSetIoFormat, &dsd) == ASE_SUCCESS) {
        report.native_dsd = true;
        report.dsd_sample_type = FirstOutputType(driver);
        for (RateSupport& rate : report.rates) {
            rate.native = driver.canSampleRate(static_cast<double>(rate.dsd_hz)) == ASE_OK;
        }
        ASIOIoFormat pcm{};
        pcm.FormatType = kASIOPCMFormat;
        driver.future(kAsioSetIoFormat, &pcm);
    }

    report.ok = true;
    return report;
}

std::string SerializeProbeReport(const ProbeReport& report) {
    using nlohmann::ordered_json;
    ordered_json root = ordered_json::object();
    root["ok"] = report.ok;
    root["online"] = report.online;
    root["error"] = report.error;
    root["clsid"] = report.clsid;
    root["driver"] = {{"name", report.driver_name}, {"version", report.driver_version}};
    root["input_channels"] = report.input_channels;
    root["output_channels"] = report.output_channels;
    root["buffer"] = {{"min", report.buffer_min},
                      {"max", report.buffer_max},
                      {"preferred", report.buffer_preferred},
                      {"granularity", report.buffer_granularity}};
    root["pcm_sample_type"] = report.pcm_sample_type;
    root["native_dsd"] = {{"supported", report.native_dsd}, {"sample_type", report.dsd_sample_type}};

    ordered_json rates = ordered_json::object();
    for (const RateSupport& rate : report.rates) {
        rates[rate.name] = {{"dsd_hz", rate.dsd_hz},
                            {"dop_carrier_hz", rate.dsd_hz / 16u},
                            {"native", rate.native},
                            {"dop", rate.dop}};
    }
    root["rates"] = rates;
    // Driver-supplied names are not guaranteed UTF-8; never let one abort the report.
    return root.dump(2, ' ', false, nlohmann::json::error_handler_t::replace);
}

}  // namespace mmb::host
