#include "common/asio_defs.hpp"
#include "common/asio_registry.hpp"
#include "common/bit_reverse.hpp"
#include "common/clsid.hpp"
#include "common/config.hpp"
#include "common/ipc_protocol.hpp"
#include "common/logger.hpp"
#include "common/paths.hpp"
#include "common/text.hpp"

#include "test_support.hpp"

#include <catch2/catch_test_macros.hpp>
#include <nlohmann/json.hpp>

#include <windows.h>

#include <regex>
#include <string>
#include <thread>
#include <type_traits>
#include <vector>

using mmb_test::Lines;
using mmb_test::ReadFile;
using mmb_test::TempDir;

namespace {

constexpr char kClsidA[] = "{11111111-2222-3333-4444-555555555555}";
constexpr char kClsidB[] = "{AAAAAAAA-BBBB-CCCC-DDDD-EEEEEEEEEEEE}";
constexpr char kClsidBLower[] = "{aaaaaaaa-bbbb-cccc-dddd-eeeeeeeeeeee}";
constexpr char kWasapiDeviceId[] = "{0.0.0.00000000}.{8f1c2a4e-3b5d-4c7a-9e60-1a2b3c4d5e6f}";

mmb::BridgeConfig SampleConfig() {
    mmb::BridgeConfig config;
    config.active_driver_clsid = kClsidA;
    config.wasapi_mode = mmb::WasapiMode::Exclusive;
    config.wasapi_device_id = kWasapiDeviceId;
    config.settle_ms = 120;
    config.log_level = mmb::LogLevel::Debug;
    config.drivers[kClsidA] = mmb::DriverProfile{mmb::DsdMode::ForceDoP, mmb::BitOrder::MSB1, 250};
    config.drivers[kClsidB] = mmb::DriverProfile{mmb::DsdMode::Auto, mmb::BitOrder::LSB1, 0};
    return config;
}

std::string RejectReason(const std::string& json_text) {
    std::string error;
    const auto parsed = mmb::ParseConfig(json_text, &error);
    REQUIRE_FALSE(parsed.has_value());
    REQUIRE_FALSE(error.empty());
    return error;
}

nlohmann::json SampleJson() {
    return nlohmann::json::parse(mmb::SerializeConfig(SampleConfig()));
}

struct PipePair {
    HANDLE read = nullptr;
    HANDLE write = nullptr;

    PipePair() { REQUIRE(::CreatePipe(&read, &write, nullptr, 0) != FALSE); }
    ~PipePair() {
        CloseWrite();
        if (read != nullptr) {
            ::CloseHandle(read);
        }
    }
    void CloseWrite() {
        if (write != nullptr) {
            ::CloseHandle(write);
            write = nullptr;
        }
    }
    void WriteRaw(const std::string& bytes) const {
        DWORD written = 0;
        REQUIRE(::WriteFile(write, bytes.data(), static_cast<DWORD>(bytes.size()), &written, nullptr) != FALSE);
        REQUIRE(written == bytes.size());
    }
};

std::string LengthPrefix(std::uint32_t length) {
    std::string header(4, '\0');
    header[0] = static_cast<char>(length & 0xFF);
    header[1] = static_cast<char>((length >> 8) & 0xFF);
    header[2] = static_cast<char>((length >> 16) & 0xFF);
    header[3] = static_cast<char>((length >> 24) & 0xFF);
    return header;
}

}  // namespace

// ---------------------------------------------------------------------------
// Bit reversal
// ---------------------------------------------------------------------------

TEST_CASE("bit reversal table reverses every byte", "[bitrev]") {
    CHECK(mmb::kBitRev[0x01] == 0x80);
    CHECK(mmb::kBitRev[0x69] == 0x96);
    CHECK(mmb::kBitRev[0x02] == 0x40);
    CHECK(mmb::kBitRev[0xA5] == 0xA5);

    for (int value = 0; value < 256; ++value) {
        const auto index = static_cast<std::size_t>(value);
        // Reversing twice is the identity.
        CHECK(mmb::kBitRev[mmb::kBitRev[index]] == value);
        // Bit n of the input is bit 7-n of the output.
        for (int bit = 0; bit < 8; ++bit) {
            const bool in_bit = ((value >> bit) & 1) != 0;
            const bool out_bit = ((mmb::kBitRev[index] >> (7 - bit)) & 1) != 0;
            CHECK(in_bit == out_bit);
        }
    }
}

// ---------------------------------------------------------------------------
// Configuration
// ---------------------------------------------------------------------------

TEST_CASE("config round-trips through JSON in the documented shape", "[config]") {
    const mmb::BridgeConfig original = SampleConfig();
    const std::string text = mmb::SerializeConfig(original);

    std::string error;
    const auto parsed = mmb::ParseConfig(text, &error);
    REQUIRE(parsed.has_value());
    CHECK(*parsed == original);

    const auto json = nlohmann::json::parse(text);
    CHECK(json.at("schema_version") == 1);
    CHECK(json.at("active_driver_clsid") == kClsidA);
    CHECK(json.at("wasapi_mode") == "Exclusive");
    CHECK(json.at("wasapi_device_id") == kWasapiDeviceId);
    CHECK(json.at("settle_ms") == 120);
    CHECK(json.at("log_level") == "Debug");
    CHECK(json.at("drivers").at(kClsidA).at("dsd_mode") == "ForceDoP");
    CHECK(json.at("drivers").at(kClsidA).at("bit_order") == "MSB1");
    CHECK(json.at("drivers").at(kClsidA).at("silence_ms") == 250);

    // Field order matches docs/asio_dop_spec.md section 7.
    const auto ordered = nlohmann::ordered_json::parse(text);
    std::vector<std::string> keys;
    for (auto it = ordered.begin(); it != ordered.end(); ++it) {
        keys.push_back(it.key());
    }
    CHECK(keys == std::vector<std::string>{"schema_version", "active_driver_clsid", "wasapi_mode", "wasapi_device_id",
                                           "settle_ms", "log_level", "drivers"});
}

TEST_CASE("every log level survives a config round trip", "[config]") {
    for (const mmb::LogLevel level : {mmb::LogLevel::Error, mmb::LogLevel::Warn, mmb::LogLevel::Info,
                                      mmb::LogLevel::Debug, mmb::LogLevel::Trace}) {
        mmb::BridgeConfig config = SampleConfig();
        config.log_level = level;
        const auto parsed = mmb::ParseConfig(mmb::SerializeConfig(config), nullptr);
        REQUIRE(parsed.has_value());
        CHECK(parsed->log_level == level);
    }
}

TEST_CASE("a minimal config takes the documented defaults", "[config]") {
    const auto parsed = mmb::ParseConfig(R"({"schema_version":1})", nullptr);
    REQUIRE(parsed.has_value());
    CHECK(parsed->active_driver_clsid.empty());
    CHECK(parsed->wasapi_mode == mmb::WasapiMode::Shared);
    CHECK(parsed->wasapi_device_id.empty());  // the Windows default playback device
    CHECK(parsed->settle_ms == 50);
    CHECK(parsed->log_level == mmb::LogLevel::Info);
    CHECK(parsed->drivers.empty());
    CHECK(*parsed == mmb::BridgeConfig{});

    // A profile with no fields is the default profile.
    const auto with_empty_profile =
        mmb::ParseConfig(std::string(R"({"schema_version":1,"drivers":{")") + kClsidA + R"(":{}}})", nullptr);
    REQUIRE(with_empty_profile.has_value());
    CHECK(with_empty_profile->drivers.at(kClsidA) == mmb::DriverProfile{});
}

TEST_CASE("an unknown CLSID falls back to the default profile", "[config]") {
    const mmb::BridgeConfig config = SampleConfig();

    const mmb::DriverProfile unknown = config.ProfileFor("{99999999-9999-9999-9999-999999999999}");
    CHECK(unknown.dsd_mode == mmb::DsdMode::Auto);
    CHECK(unknown.bit_order == mmb::BitOrder::Auto);
    CHECK(unknown.silence_ms == 100);

    CHECK(config.ProfileFor(kClsidA).silence_ms == 250);
    // Lookup ignores letter case.
    CHECK(config.ProfileFor(kClsidBLower) == config.drivers.at(kClsidB));
}

TEST_CASE("CLSIDs are normalized to upper case when parsed", "[config]") {
    auto json = SampleJson();
    json["active_driver_clsid"] = kClsidBLower;
    json["drivers"] = nlohmann::json::object();
    json["drivers"][kClsidBLower] = {{"silence_ms", 7}};

    const auto parsed = mmb::ParseConfig(json.dump(), nullptr);
    REQUIRE(parsed.has_value());
    CHECK(parsed->active_driver_clsid == kClsidB);
    REQUIRE(parsed->drivers.count(kClsidB) == 1);
    CHECK(parsed->drivers.at(kClsidB).silence_ms == 7);
}

TEST_CASE("out-of-range and malformed config values are rejected", "[config]") {
    SECTION("silence_ms") {
        for (const int bad : {-1, 1001, 100000}) {
            auto json = SampleJson();
            json["drivers"][kClsidA]["silence_ms"] = bad;
            CHECK(RejectReason(json.dump()).find("silence_ms") != std::string::npos);
        }
        auto json = SampleJson();
        json["drivers"][kClsidA]["silence_ms"] = 100.5;
        CHECK(RejectReason(json.dump()).find("silence_ms") != std::string::npos);
        json["drivers"][kClsidA]["silence_ms"] = "100";
        CHECK(RejectReason(json.dump()).find("silence_ms") != std::string::npos);

        for (const int good : {0, 1000}) {
            json["drivers"][kClsidA]["silence_ms"] = good;
            CHECK(mmb::ParseConfig(json.dump(), nullptr).has_value());
        }
    }
    SECTION("settle_ms") {
        for (const int bad : {-1, 501}) {
            auto json = SampleJson();
            json["settle_ms"] = bad;
            CHECK(RejectReason(json.dump()).find("settle_ms") != std::string::npos);
        }
        for (const int good : {0, 500}) {
            auto json = SampleJson();
            json["settle_ms"] = good;
            CHECK(mmb::ParseConfig(json.dump(), nullptr).has_value());
        }
    }
    SECTION("log_level") {
        for (const char* bad : {"Verbose", "info", "INFO", ""}) {
            auto json = SampleJson();
            json["log_level"] = bad;
            CHECK(RejectReason(json.dump()).find("log_level") != std::string::npos);
        }
        auto json = SampleJson();
        json["log_level"] = 2;
        CHECK(RejectReason(json.dump()).find("log_level") != std::string::npos);
    }
    SECTION("active_driver_clsid") {
        for (const char* bad : {"11111111-2222-3333-4444-555555555555", "{11111111-2222-3333-4444-55555555555}",
                                "{1111111G-2222-3333-4444-555555555555}", "{11111111x2222-3333-4444-555555555555}",
                                "0", "ASIO4ALL v2"}) {
            auto json = SampleJson();
            json["active_driver_clsid"] = bad;
            CHECK(RejectReason(json.dump()).find("active_driver_clsid") != std::string::npos);
        }
        auto json = SampleJson();
        json["active_driver_clsid"] = 3;
        CHECK(RejectReason(json.dump()).find("active_driver_clsid") != std::string::npos);

        // Empty means "no driver chosen yet" and is valid.
        json["active_driver_clsid"] = "";
        CHECK(mmb::ParseConfig(json.dump(), nullptr).has_value());
    }
    SECTION("drivers key") {
        auto json = SampleJson();
        json["drivers"]["0"] = nlohmann::json::object();
        CHECK(RejectReason(json.dump()).find("drivers") != std::string::npos);
    }
    SECTION("wasapi_device_id") {
        auto json = SampleJson();
        json["wasapi_device_id"] = 5;
        CHECK(RejectReason(json.dump()).find("wasapi_device_id") != std::string::npos);
        json["wasapi_device_id"] = "{0.0.0.00000000}.{x}\n";
        CHECK(RejectReason(json.dump()).find("wasapi_device_id") != std::string::npos);
        json["wasapi_device_id"] = std::string(201, 'a');
        CHECK(RejectReason(json.dump()).find("wasapi_device_id") != std::string::npos);

        // Empty means the Windows default device; the longest accepted ID is 200 bytes.
        json["wasapi_device_id"] = "";
        CHECK(mmb::ParseConfig(json.dump(), nullptr).has_value());
        json["wasapi_device_id"] = std::string(200, 'a');
        CHECK(mmb::ParseConfig(json.dump(), nullptr).has_value());
    }
    SECTION("enumerations") {
        auto json = SampleJson();
        json["wasapi_mode"] = "Loopback";
        CHECK(RejectReason(json.dump()).find("wasapi_mode") != std::string::npos);

        json = SampleJson();
        json["drivers"][kClsidA]["dsd_mode"] = "Native";
        CHECK(RejectReason(json.dump()).find("dsd_mode") != std::string::npos);

        json = SampleJson();
        json["drivers"][kClsidA]["bit_order"] = "LSB";
        CHECK(RejectReason(json.dump()).find("bit_order") != std::string::npos);
    }
    SECTION("schema_version") {
        auto json = SampleJson();
        json["schema_version"] = 2;
        CHECK(RejectReason(json.dump()).find("schema_version") != std::string::npos);
        json.erase("schema_version");
        CHECK(RejectReason(json.dump()).find("schema_version") != std::string::npos);
    }
    SECTION("not an object") {
        RejectReason("[]");
        RejectReason("{ not json");
        RejectReason("");
    }
}

TEST_CASE("ValidateConfig checks a config built in memory", "[config]") {
    std::string error;
    CHECK(mmb::ValidateConfig(SampleConfig(), &error));

    mmb::BridgeConfig config = SampleConfig();
    config.settle_ms = 501;
    CHECK_FALSE(mmb::ValidateConfig(config, &error));
    CHECK(error.find("settle_ms") != std::string::npos);

    config = SampleConfig();
    config.drivers[kClsidA].silence_ms = 1001;
    CHECK_FALSE(mmb::ValidateConfig(config, &error));
    CHECK(error.find("silence_ms") != std::string::npos);

    config = SampleConfig();
    config.wasapi_device_id = "bad\tid";
    CHECK_FALSE(mmb::ValidateConfig(config, &error));
    CHECK(error.find("wasapi_device_id") != std::string::npos);
    CHECK(mmb::IsValidWasapiDeviceId(""));
    CHECK(mmb::IsValidWasapiDeviceId(kWasapiDeviceId));
    CHECK_FALSE(mmb::IsValidWasapiDeviceId(std::string(201, 'a')));

    config = SampleConfig();
    config.active_driver_clsid = "3";
    CHECK_FALSE(mmb::ValidateConfig(config, &error));
    CHECK(error.find("active_driver_clsid") != std::string::npos);
}

TEST_CASE("config is saved atomically and loaded back", "[config]") {
    const TempDir temp;
    const std::filesystem::path path = temp.path() / L"nested" / L"asio-bridge.json";

    SECTION("a missing file reports Missing with defaults") {
        const mmb::ConfigLoadResult result = mmb::LoadConfig(path);
        CHECK(result.status == mmb::ConfigLoadStatus::Missing);
        CHECK(result.config == mmb::BridgeConfig{});
    }
    SECTION("save creates the directory and leaves no temporary file") {
        std::string error;
        REQUIRE(mmb::SaveConfigAtomic(path, SampleConfig(), &error));
        CHECK(std::filesystem::exists(path));
        CHECK_FALSE(std::filesystem::exists(path.native() + L".tmp"));

        const mmb::ConfigLoadResult loaded = mmb::LoadConfig(path);
        REQUIRE(loaded.status == mmb::ConfigLoadStatus::Loaded);
        CHECK(loaded.config == SampleConfig());

        // A second save replaces the first.
        mmb::BridgeConfig changed = SampleConfig();
        changed.log_level = mmb::LogLevel::Trace;
        changed.active_driver_clsid = kClsidB;
        REQUIRE(mmb::SaveConfigAtomic(path, changed, &error));
        CHECK(mmb::LoadConfig(path).config == changed);
    }
    SECTION("an invalid config is not written") {
        mmb::BridgeConfig bad = SampleConfig();
        bad.settle_ms = 9999;
        std::string error;
        CHECK_FALSE(mmb::SaveConfigAtomic(path, bad, &error));
        CHECK(error.find("settle_ms") != std::string::npos);
        CHECK_FALSE(std::filesystem::exists(path));
    }
    SECTION("a corrupt file reports Invalid with defaults") {
        std::filesystem::create_directories(path.parent_path());
        mmb_test::WriteFile(path, "{\"schema_version\":1,\"settle_ms\":900}");
        const mmb::ConfigLoadResult result = mmb::LoadConfig(path);
        CHECK(result.status == mmb::ConfigLoadStatus::Invalid);
        CHECK(result.error.find("settle_ms") != std::string::npos);
        CHECK(result.config == mmb::BridgeConfig{});
    }
    SECTION("a UTF-8 byte order mark is tolerated") {
        std::filesystem::create_directories(path.parent_path());
        mmb_test::WriteFile(path, std::string("\xEF\xBB\xBF") + mmb::SerializeConfig(SampleConfig()));
        const mmb::ConfigLoadResult result = mmb::LoadConfig(path);
        REQUIRE(result.status == mmb::ConfigLoadStatus::Loaded);
        CHECK(result.config == SampleConfig());
    }
}

TEST_CASE("well-known paths end in the documented names", "[paths]") {
    const std::wstring config = mmb::GetConfigPath().wstring();
    const std::wstring logs = mmb::GetLogsDirectory().wstring();
    const std::wstring session = mmb::GetSessionFilePath().wstring();
    REQUIRE_FALSE(config.empty());
    REQUIRE_FALSE(logs.empty());
    CHECK(config.ends_with(L"\\mm-asio-dsd-bridge\\asio-bridge.json"));
    CHECK(logs.ends_with(L"\\mm-asio-dsd-bridge\\logs"));
    CHECK(session.ends_with(L"\\mm-asio-dsd-bridge\\session.json"));
    // Configuration is machine-wide, runtime state is per user.
    CHECK(config.find(L"ProgramData") != std::wstring::npos);
    CHECK(logs.find(L"AppData\\Local") != std::wstring::npos);
}

TEST_CASE("CLSID syntax check", "[clsid]") {
    CHECK(mmb::IsValidClsid(kClsidA));
    CHECK(mmb::IsValidClsid(kClsidBLower));
    CHECK_FALSE(mmb::IsValidClsid(""));
    CHECK_FALSE(mmb::IsValidClsid("{}"));
    CHECK_FALSE(mmb::IsValidClsid("{11111111-2222-3333-4444-5555555555555}"));
    CHECK_FALSE(mmb::IsValidClsid("(11111111-2222-3333-4444-555555555555)"));
    CHECK(mmb::NormalizeClsid(kClsidBLower) == kClsidB);
}

// ---------------------------------------------------------------------------
// Logger
// ---------------------------------------------------------------------------

TEST_CASE("log lines have the documented format and honor the level", "[logger]") {
    const TempDir temp;
    const std::filesystem::path file = temp.path() / L"logs" / L"plugin.log";

    mmb::Logger logger;
    mmb::Logger::Options options;
    options.file = file;
    options.level = mmb::LogLevel::Info;
    REQUIRE(logger.Open(options));
    REQUIRE(logger.IsOpen());

    logger.Log(mmb::LogLevel::Error, "out", "error line");
    logger.Log(mmb::LogLevel::Warn, "out", "warn line");
    logger.Log(mmb::LogLevel::Info, "out", "info line");
    logger.Log(mmb::LogLevel::Debug, "out", "debug line hidden");
    logger.Log(mmb::LogLevel::Trace, "out", "trace line hidden");

    CHECK(logger.ShouldLog(mmb::LogLevel::Info));
    CHECK_FALSE(logger.ShouldLog(mmb::LogLevel::Debug));

    logger.SetLevel(mmb::LogLevel::Trace);
    CHECK(logger.GetLevel() == mmb::LogLevel::Trace);
    logger.Log(mmb::LogLevel::Debug, "host", "debug line shown");
    logger.Log(mmb::LogLevel::Trace, "host", "trace line shown");

    logger.SetLevel(mmb::LogLevel::Error);
    logger.Log(mmb::LogLevel::Warn, "out", "warn line hidden");
    logger.Close();
    CHECK_FALSE(logger.IsOpen());

    const std::vector<std::string> lines = Lines(ReadFile(file));
    REQUIRE(lines.size() == 5);

    const std::string pid_tid =
        "\\[" + std::to_string(::GetCurrentProcessId()) + ":" + std::to_string(::GetCurrentThreadId()) + "\\]";
    const std::string stamp = R"(^\d{4}-\d{2}-\d{2}T\d{2}:\d{2}:\d{2}\.\d{3}Z )";
    CHECK(std::regex_match(lines[0], std::regex(stamp + R"(\[ERROR\] )" + pid_tid + R"( \[out\] error line$)")));
    CHECK(std::regex_match(lines[1], std::regex(stamp + R"(\[WARN\] )" + pid_tid + R"( \[out\] warn line$)")));
    CHECK(std::regex_match(lines[2], std::regex(stamp + R"(\[INFO\] )" + pid_tid + R"( \[out\] info line$)")));
    CHECK(std::regex_match(lines[3], std::regex(stamp + R"(\[DEBUG\] )" + pid_tid + R"( \[host\] debug line shown$)")));
    CHECK(std::regex_match(lines[4], std::regex(stamp + R"(\[TRACE\] )" + pid_tid + R"( \[host\] trace line shown$)")));
}

TEST_CASE("a message with line breaks stays one line", "[logger]") {
    const TempDir temp;
    const std::filesystem::path file = temp.path() / L"plugin.log";

    mmb::Logger logger;
    mmb::Logger::Options options;
    options.file = file;
    REQUIRE(logger.Open(options));
    logger.Log(mmb::LogLevel::Info, "addon", "first\r\n2026-01-01T00:00:00.000Z [ERROR] [1:1] [out] forged");
    logger.Log(mmb::LogLevel::Info, "add\non", "tab\there");
    logger.Close();

    const std::vector<std::string> lines = Lines(ReadFile(file));
    REQUIRE(lines.size() == 2);
    CHECK(lines[0].find("[addon] first  2026-01-01T00:00:00.000Z [ERROR] [1:1] [out] forged") != std::string::npos);
    CHECK(lines[1].find("[add on] tab here") != std::string::npos);
}

TEST_CASE("the log rolls over into three archives and drops older ones", "[logger]") {
    const TempDir temp;
    const std::filesystem::path file = temp.path() / L"host.log";
    constexpr std::uint64_t kMaxBytes = 512;
    constexpr int kLineCount = 80;

    mmb::Logger logger;
    mmb::Logger::Options options;
    options.file = file;
    options.max_bytes = kMaxBytes;
    options.max_archives = 3;
    REQUIRE(logger.Open(options));
    for (int index = 0; index < kLineCount; ++index) {
        char message[64] = {};
        std::snprintf(message, sizeof(message), "line-%04d padding-padding-padding-padding", index);
        logger.Log(mmb::LogLevel::Info, "rot", message);
    }
    logger.Close();

    const std::filesystem::path archive1 = file.native() + L".1";
    const std::filesystem::path archive2 = file.native() + L".2";
    const std::filesystem::path archive3 = file.native() + L".3";
    const std::filesystem::path archive4 = file.native() + L".4";
    REQUIRE(std::filesystem::exists(file));
    REQUIRE(std::filesystem::exists(archive1));
    REQUIRE(std::filesystem::exists(archive2));
    REQUIRE(std::filesystem::exists(archive3));
    CHECK_FALSE(std::filesystem::exists(archive4));

    // Oldest to newest: .3, .2, .1, live file.
    std::vector<int> indices;
    for (const std::filesystem::path& part : {archive3, archive2, archive1, file}) {
        CHECK(std::filesystem::file_size(part) <= kMaxBytes);
        CHECK(std::filesystem::file_size(part) > 0);
        for (const std::string& line : Lines(ReadFile(part))) {
            const auto at = line.find("line-");
            REQUIRE(at != std::string::npos);
            indices.push_back(std::stoi(line.substr(at + 5, 4)));
        }
    }

    // What survives is one unbroken run ending at the last line written;
    // everything before it was dropped with the archives that aged out.
    REQUIRE_FALSE(indices.empty());
    CHECK(indices.front() > 0);
    CHECK(indices.back() == kLineCount - 1);
    for (std::size_t index = 1; index < indices.size(); ++index) {
        CHECK(indices[index] == indices[index - 1] + 1);
    }

    SECTION("reopening appends to the live file instead of truncating it") {
        const auto size_before = std::filesystem::file_size(file);
        mmb::Logger again;
        REQUIRE(again.Open(options));
        again.Log(mmb::LogLevel::Info, "rot", "x");
        again.Close();
        const std::vector<std::string> lines = Lines(ReadFile(file));
        const bool appended = std::filesystem::file_size(file) > size_before;
        const bool rolled = lines.size() == 1;
        CHECK((appended || rolled));
        CHECK(lines.back().ends_with("[rot] x"));
    }
}

TEST_CASE("the default rotation policy is 5 MB and three archives", "[logger]") {
    const mmb::Logger::Options options;
    CHECK(options.max_bytes == 5ull * 1024ull * 1024ull);
    CHECK(options.max_archives == 3);
    CHECK(options.level == mmb::LogLevel::Info);
}

TEST_CASE("RedactSecret removes every occurrence of the token", "[logger]") {
    const std::string token = "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef";
    const std::string upper = "0123456789ABCDEF0123456789ABCDEF0123456789ABCDEF0123456789ABCDEF";

    const std::string redacted =
        mmb::RedactSecret("X-Bridge-Token: " + token + " again " + token + " upper " + upper, token);
    CHECK(redacted == "X-Bridge-Token: [REDACTED] again [REDACTED] upper [REDACTED]");
    CHECK(redacted.find(token) == std::string::npos);

    CHECK(mmb::RedactSecret("nothing secret here", token) == "nothing secret here");
    CHECK(mmb::RedactSecret("unchanged", "") == "unchanged");
    CHECK(mmb::RedactSecret(token, token) == "[REDACTED]");
    CHECK(mmb::RedactSecret("short", token) == "short");
    // Overlapping candidates are consumed left to right.
    CHECK(mmb::RedactSecret("aaaa", "aa") == "[REDACTED][REDACTED]");
}

TEST_CASE("the DebugView mirror is active only at Debug and Trace", "[logger]") {
    const TempDir temp;
    const std::filesystem::path file = temp.path() / L"plugin.log";

    std::vector<std::wstring> mirrored;
    mmb::Logger logger;
    logger.SetDebugSink([&mirrored](std::wstring_view line) { mirrored.emplace_back(line); });

    mmb::Logger::Options options;
    options.file = file;
    REQUIRE(logger.Open(options));

    for (const mmb::LogLevel quiet : {mmb::LogLevel::Error, mmb::LogLevel::Warn, mmb::LogLevel::Info}) {
        logger.SetLevel(quiet);
        logger.Log(mmb::LogLevel::Error, "out", "not mirrored");
    }
    CHECK(mirrored.empty());

    logger.SetLevel(mmb::LogLevel::Debug);
    logger.Log(mmb::LogLevel::Info, "out", "mirrored at debug");
    logger.Log(mmb::LogLevel::Trace, "out", "filtered out entirely");
    REQUIRE(mirrored.size() == 1);
    CHECK(mirrored[0].starts_with(L"[MM-ASIO-BRIDGE] "));
    CHECK(mirrored[0].ends_with(L"[out] mirrored at debug\n"));
    CHECK(mirrored[0].find(L"[INFO]") != std::wstring::npos);

    logger.SetLevel(mmb::LogLevel::Trace);
    logger.Log(mmb::LogLevel::Trace, "host", "mirrored at trace");
    REQUIRE(mirrored.size() == 2);
    CHECK(mirrored[1].ends_with(L"[host] mirrored at trace\n"));

    SECTION("a long line is cut below 1,024 characters and keeps its newline") {
        logger.Log(mmb::LogLevel::Debug, "out", std::string(5000, 'a'));
        REQUIRE(mirrored.size() == 3);
        CHECK(mirrored[2].size() < 1024);
        CHECK(mirrored[2].size() >= 1000);
        CHECK(mirrored[2].starts_with(L"[MM-ASIO-BRIDGE] "));
        CHECK(mirrored[2].back() == L'\n');
        // The file keeps the whole line.
        logger.Close();
        CHECK(ReadFile(file).find(std::string(5000, 'a')) != std::string::npos);
    }
    SECTION("truncation never splits a surrogate pair") {
        // U+1F3B5 (musical note) is one surrogate pair in UTF-16. Two prefix
        // lengths put the cut on either half of a pair.
        for (const char* lead : {"", "x"}) {
            mirrored.clear();
            std::string message(lead);
            for (int index = 0; index < 600; ++index) {
                message.append("\xF0\x9F\x8E\xB5");
            }
            logger.Log(mmb::LogLevel::Debug, "out", message);
            REQUIRE(mirrored.size() == 1);
            const std::wstring& line = mirrored[0];
            REQUIRE(line.size() >= 2);
            CHECK(line.size() < 1024);
            CHECK(line.back() == L'\n');
            const wchar_t last = line[line.size() - 2];
            CHECK_FALSE((last >= 0xD800 && last <= 0xDBFF));
        }
    }
    SECTION("the mirror works without a log file") {
        mmb::Logger detached;
        std::vector<std::wstring> lines;
        detached.SetDebugSink([&lines](std::wstring_view line) { lines.emplace_back(line); });
        detached.SetLevel(mmb::LogLevel::Debug);
        detached.Log(mmb::LogLevel::Warn, "host", "no file");
        REQUIRE(lines.size() == 1);
        CHECK(lines[0].ends_with(L"[host] no file\n"));
    }
}

TEST_CASE("the logger is safe to use from several threads", "[logger]") {
    const TempDir temp;
    const std::filesystem::path file = temp.path() / L"plugin.log";
    constexpr int kThreads = 4;
    constexpr int kPerThread = 200;

    mmb::Logger logger;
    mmb::Logger::Options options;
    options.file = file;
    REQUIRE(logger.Open(options));
    {
        std::vector<std::thread> threads;
        for (int thread = 0; thread < kThreads; ++thread) {
            threads.emplace_back([&logger, thread] {
                for (int index = 0; index < kPerThread; ++index) {
                    logger.Log(mmb::LogLevel::Info, "mt", "t" + std::to_string(thread) + "-" + std::to_string(index));
                }
            });
        }
        for (std::thread& thread : threads) {
            thread.join();
        }
    }
    logger.Close();

    const std::vector<std::string> lines = Lines(ReadFile(file));
    CHECK(lines.size() == static_cast<std::size_t>(kThreads * kPerThread));
    for (const std::string& line : lines) {
        CHECK(line.find(" [INFO] ") != std::string::npos);
        CHECK(line.find("[mt] t") != std::string::npos);
    }
}

// ---------------------------------------------------------------------------
// IPC protocol
// ---------------------------------------------------------------------------

TEST_CASE("pipe name carries the MediaMonkey process id", "[ipc]") {
    CHECK(mmb::PipeNameForProcess(12345) == L"\\\\.\\pipe\\mm_asio_dsd_bridge_12345");
}

TEST_CASE("length-prefixed messages round-trip over an anonymous pipe", "[ipc]") {
    PipePair pipe;
    std::string error;

    mmb::PipeRequest open;
    open.cmd = mmb::PipeCommand::Open;
    open.path = "S:\\Album\\01 - \xC3\x89tude.dsf";
    open.clsid = kClsidA;
    open.profile = mmb::DriverProfile{mmb::DsdMode::ForceDoP, mmb::BitOrder::MSB1, 300};
    open.log_level = mmb::LogLevel::Trace;

    mmb::PipeRequest seek;
    seek.cmd = mmb::PipeCommand::Seek;
    seek.time_ms = 42500;

    // Two frames back to back: the reader must stop exactly at each boundary.
    REQUIRE(mmb::WritePipeMessage(pipe.write, mmb::SerializeRequest(open), &error));
    REQUIRE(mmb::WritePipeMessage(pipe.write, mmb::SerializeRequest(seek), &error));

    std::string payload;
    REQUIRE(mmb::ReadPipeMessage(pipe.read, payload, &error));
    auto parsed = mmb::ParseRequest(payload, &error);
    REQUIRE(parsed.has_value());
    CHECK(*parsed == open);

    REQUIRE(mmb::ReadPipeMessage(pipe.read, payload, &error));
    parsed = mmb::ParseRequest(payload, &error);
    REQUIRE(parsed.has_value());
    CHECK(*parsed == seek);

    SECTION("the header is a little-endian byte count") {
        REQUIRE(mmb::WritePipeMessage(pipe.write, "{\"cmd\":\"play\"}", &error));
        char raw[4 + 14] = {};
        DWORD got = 0;
        REQUIRE(::ReadFile(pipe.read, raw, sizeof(raw), &got, nullptr) != FALSE);
        REQUIRE(got == sizeof(raw));
        CHECK(raw[0] == 14);
        CHECK(raw[1] == 0);
        CHECK(raw[2] == 0);
        CHECK(raw[3] == 0);
        CHECK(std::string(raw + 4, 14) == "{\"cmd\":\"play\"}");
    }
    SECTION("a payload larger than the pipe buffer arrives intact") {
        const std::string big(200 * 1024, 'x');
        std::thread writer([&pipe, &big] {
            std::string write_error;
            mmb::WritePipeMessage(pipe.write, big, &write_error);
        });
        std::string received;
        const bool ok = mmb::ReadPipeMessage(pipe.read, received, &error);
        writer.join();
        REQUIRE(ok);
        CHECK(received == big);
    }
    SECTION("a closed pipe ends the read") {
        pipe.CloseWrite();
        CHECK_FALSE(mmb::ReadPipeMessage(pipe.read, payload, &error));
        CHECK(payload.empty());
        CHECK_FALSE(error.empty());
    }
    SECTION("a truncated frame is rejected") {
        pipe.WriteRaw(LengthPrefix(100) + "only ten b");
        pipe.CloseWrite();
        CHECK_FALSE(mmb::ReadPipeMessage(pipe.read, payload, &error));
        CHECK(payload.empty());
    }
    SECTION("an oversized or zero length prefix is rejected without reading a body") {
        pipe.WriteRaw(LengthPrefix(mmb::kMaxPipeMessageBytes + 1));
        CHECK_FALSE(mmb::ReadPipeMessage(pipe.read, payload, &error));
        pipe.WriteRaw(LengthPrefix(0));
        CHECK_FALSE(mmb::ReadPipeMessage(pipe.read, payload, &error));
    }
    SECTION("empty and oversized payloads are not sent") {
        CHECK_FALSE(mmb::WritePipeMessage(pipe.write, "", &error));
        CHECK_FALSE(mmb::WritePipeMessage(pipe.write, std::string(mmb::kMaxPipeMessageBytes + 1, 'x'), &error));
    }
}

TEST_CASE("requests serialize to the documented JSON", "[ipc]") {
    mmb::PipeRequest request;

    request.cmd = mmb::PipeCommand::Play;
    CHECK(mmb::SerializeRequest(request) == R"({"cmd":"play"})");
    request.cmd = mmb::PipeCommand::Stop;
    CHECK(mmb::SerializeRequest(request) == R"({"cmd":"stop"})");
    request.cmd = mmb::PipeCommand::Status;
    CHECK(mmb::SerializeRequest(request) == R"({"cmd":"status"})");

    request.cmd = mmb::PipeCommand::Pause;
    request.paused = true;
    CHECK(mmb::SerializeRequest(request) == R"({"cmd":"pause","paused":true})");

    request.cmd = mmb::PipeCommand::Seek;
    request.time_ms = 42500;
    CHECK(mmb::SerializeRequest(request) == R"({"cmd":"seek","time_ms":42500})");

    request = mmb::PipeRequest{};
    request.cmd = mmb::PipeCommand::Open;
    request.path = "S:\\Album\\01.dsf";
    request.clsid = kClsidBLower;
    CHECK(mmb::SerializeRequest(request) ==
          std::string(R"({"cmd":"open","path":"S:\\Album\\01.dsf","clsid":")") + kClsidB +
              R"(","profile":{"dsd_mode":"Auto","bit_order":"Auto","silence_ms":100},"log_level":"Info"})");
}

TEST_CASE("every command round-trips through its JSON form", "[ipc]") {
    std::vector<mmb::PipeRequest> requests(6);
    requests[0].cmd = mmb::PipeCommand::Open;
    requests[0].path = "C:\\Music\\a.dsf";
    requests[0].clsid = kClsidA;
    requests[0].profile.silence_ms = 0;
    requests[0].log_level = mmb::LogLevel::Debug;
    requests[1].cmd = mmb::PipeCommand::Play;
    requests[2].cmd = mmb::PipeCommand::Pause;
    requests[2].paused = true;
    requests[3].cmd = mmb::PipeCommand::Seek;
    requests[3].time_ms = 4294967295u;
    requests[4].cmd = mmb::PipeCommand::Stop;
    requests[5].cmd = mmb::PipeCommand::Status;

    for (const mmb::PipeRequest& request : requests) {
        std::string error;
        const auto parsed = mmb::ParseRequest(mmb::SerializeRequest(request), &error);
        INFO(error);
        REQUIRE(parsed.has_value());
        CHECK(*parsed == request);
    }
}

TEST_CASE("malformed requests are rejected", "[ipc]") {
    const auto rejected = [](const std::string& text) {
        std::string error;
        const bool ok = mmb::ParseRequest(text, &error).has_value();
        return !ok && !error.empty();
    };
    CHECK(rejected("not json"));
    CHECK(rejected("[]"));
    CHECK(rejected(R"({})"));
    CHECK(rejected(R"({"cmd":"rewind"})"));
    CHECK(rejected(R"({"cmd":7})"));
    CHECK(rejected(R"({"cmd":"pause"})"));
    CHECK(rejected(R"({"cmd":"pause","paused":1})"));
    CHECK(rejected(R"({"cmd":"seek"})"));
    CHECK(rejected(R"({"cmd":"seek","time_ms":-1})"));
    CHECK(rejected(R"({"cmd":"seek","time_ms":4294967296})"));
    CHECK(rejected(R"({"cmd":"seek","time_ms":1.5})"));
    CHECK(rejected(R"({"cmd":"open","clsid":"{11111111-2222-3333-4444-555555555555}"})"));
    CHECK(rejected(R"({"cmd":"open","path":"","clsid":"{11111111-2222-3333-4444-555555555555}"})"));
    CHECK(rejected(R"({"cmd":"open","path":"a.dsf"})"));
    CHECK(rejected(R"({"cmd":"open","path":"a.dsf","clsid":"3"})"));
    CHECK(rejected(
        R"({"cmd":"open","path":"a.dsf","clsid":"{11111111-2222-3333-4444-555555555555}","profile":{"silence_ms":2000}})"));
    CHECK(rejected(
        R"({"cmd":"open","path":"a.dsf","clsid":"{11111111-2222-3333-4444-555555555555}","log_level":"Loud"})"));
}

TEST_CASE("responses round-trip and match the documented example", "[ipc]") {
    mmb::PipeResponse response;
    response.ok = true;
    response.mode = "DSD64 Native (LSB1)";
    response.position_ms = 42510;
    response.duration_ms = 241000;
    response.playing = true;
    response.eof = false;

    const std::string text = mmb::SerializeResponse(response);
    const std::string expected =
        R"json({"ok":true,"mode":"DSD64 Native (LSB1)","position_ms":42510,"duration_ms":241000,"playing":true,"eof":false,"error":""})json";
    CHECK(text == expected);

    std::string error;
    const auto parsed = mmb::ParseResponse(text, &error);
    REQUIRE(parsed.has_value());
    CHECK(*parsed == response);

    const auto failure = mmb::ParseResponse(R"({"ok":false,"error":"driver offline"})", &error);
    REQUIRE(failure.has_value());
    CHECK_FALSE(failure->ok);
    CHECK(failure->error == "driver offline");
    CHECK(failure->position_ms == 0);

    CHECK_FALSE(mmb::ParseResponse(R"({"mode":"x"})", &error).has_value());
    CHECK_FALSE(mmb::ParseResponse(R"({"ok":true,"position_ms":-5})", &error).has_value());
    CHECK_FALSE(mmb::ParseResponse(R"({"ok":true,"playing":"yes"})", &error).has_value());
    CHECK_FALSE(mmb::ParseResponse("", &error).has_value());
}

// ---------------------------------------------------------------------------
// ASIO registry
// ---------------------------------------------------------------------------

TEST_CASE("drivers registered in both views are merged with x64 preferred", "[registry]") {
    const std::vector<mmb::RawAsioEntry> raw = {
        // Registered for both bitnesses, with different descriptions and letter case.
        {"Dual DAC", kClsidBLower, "Dual DAC (32-bit name)", false},
        {"Dual DAC", kClsidB, "Dual DAC", true},
        // 32-bit only.
        {"Legacy DAC", kClsidA, "Legacy DAC", false},
        // 64-bit only, no Description value: falls back to the subkey name.
        {"Modern DAC", "{22222222-2222-2222-2222-222222222222}", "", true},
        // Unusable entries.
        {"Broken", "not-a-clsid", "Broken", true},
        {"Empty", "", "Empty", false},
    };

    const std::vector<mmb::AsioDriverEntry> drivers = mmb::DeduplicateAsioDrivers(raw);
    REQUIRE(drivers.size() == 3);

    // Sorted by description.
    CHECK(drivers[0].description == "Dual DAC");
    CHECK(drivers[0].clsid == kClsidB);
    CHECK(drivers[0].has_x64);
    CHECK(drivers[0].has_x86);
    CHECK(drivers[0].PreferredBitness() == 64);

    CHECK(drivers[1].description == "Legacy DAC");
    CHECK(drivers[1].clsid == kClsidA);
    CHECK_FALSE(drivers[1].has_x64);
    CHECK(drivers[1].has_x86);
    CHECK(drivers[1].PreferredBitness() == 32);

    CHECK(drivers[2].description == "Modern DAC");
    CHECK(drivers[2].has_x64);
    CHECK_FALSE(drivers[2].has_x86);
    CHECK(drivers[2].PreferredBitness() == 64);
}

TEST_CASE("the x64 description wins regardless of the order entries are read", "[registry]") {
    const mmb::RawAsioEntry x64{"Key", kClsidA, "Sixty-four", true};
    const mmb::RawAsioEntry x86{"Key", kClsidA, "Thirty-two", false};

    const auto x64_first = mmb::DeduplicateAsioDrivers({x64, x86});
    const auto x86_first = mmb::DeduplicateAsioDrivers({x86, x64});
    REQUIRE(x64_first.size() == 1);
    REQUIRE(x86_first.size() == 1);
    CHECK(x64_first[0] == x86_first[0]);
    CHECK(x64_first[0].description == "Sixty-four");

    CHECK(mmb::DeduplicateAsioDrivers({}).empty());
}

TEST_CASE("the live registry enumerates without error", "[registry]") {
    // Whatever is installed on this machine, every entry must be well formed.
    const std::vector<mmb::AsioDriverEntry> drivers = mmb::EnumerateAsioDrivers();
    for (const mmb::AsioDriverEntry& driver : drivers) {
        CHECK(mmb::IsValidClsid(driver.clsid));
        CHECK(driver.clsid == mmb::NormalizeClsid(driver.clsid));
        CHECK_FALSE(driver.description.empty());
        CHECK((driver.has_x64 || driver.has_x86));
    }
    // Each view on its own never reports the other bitness.
    for (const mmb::RawAsioEntry& entry : mmb::ReadAsioRegistryView(true)) {
        CHECK(entry.is_64bit);
    }
    for (const mmb::RawAsioEntry& entry : mmb::ReadAsioRegistryView(false)) {
        CHECK_FALSE(entry.is_64bit);
    }
}

// ---------------------------------------------------------------------------
// ASIO definitions
// ---------------------------------------------------------------------------

TEST_CASE("ASIO constants match the Steinberg 2.3 values", "[asio]") {
    CHECK(ASE_OK == 0);
    CHECK(ASE_SUCCESS == 0x3f4847a0);
    CHECK(kASIOFormatInvalid == -1);
    CHECK(kASIOPCMFormat == 0);
    CHECK(kASIODSDFormat == 1);
    CHECK(ASIOSTDSDInt8LSB1 == 32);
    CHECK(ASIOSTDSDInt8MSB1 == 33);
    CHECK(ASIOSTDSDInt8NER8 == 40);
    CHECK(ASIOSTInt32LSB == 18);
    CHECK(ASIOSTInt24LSB == 17);
    CHECK(sizeof(ASIOIoFormat) == 512);

    ASIOIoFormat format{};
    format.FormatType = kASIODSDFormat;
    CHECK(format.FormatType == 1);

    CHECK(std::is_abstract_v<IASIO>);
    CHECK(std::is_base_of_v<IUnknown, IASIO>);

#if defined(_M_IX86)
    // 32-bit drivers implement IASIO with __thiscall methods, not __stdcall.
    static_assert(std::is_same_v<decltype(&IASIO::start), ASIOError (__thiscall IASIO::*)()>);
    static_assert(std::is_same_v<decltype(&IASIO::future), ASIOError (__thiscall IASIO::*)(long, void*)>);
    static_assert(!std::is_same_v<decltype(&IASIO::start), ASIOError (__stdcall IASIO::*)()>);
#endif
}

TEST_CASE("text conversion round-trips non-ASCII paths", "[text]") {
    const std::wstring wide = L"S:\\\u97F3\u697D\\01 - \u00C9tude.dsf";
    const std::string utf8 = mmb::Utf8FromWide(wide);
    CHECK(utf8 == "S:\\\xE9\x9F\xB3\xE6\xA5\xBD\\01 - \xC3\x89tude.dsf");
    CHECK(mmb::WideFromUtf8(utf8) == wide);
    CHECK(mmb::WideFromUtf8("").empty());
    CHECK(mmb::Utf8FromWide(L"").empty());
    CHECK(mmb::EqualsIgnoreCaseAscii("Track.DSF", "track.dsf"));
    CHECK_FALSE(mmb::EqualsIgnoreCaseAscii("track.dsf", "track.dff"));
}
