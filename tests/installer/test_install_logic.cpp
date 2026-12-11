#include "install_logic.hpp"

#include "test_support.hpp"

#include <catch2/catch_test_macros.hpp>

#include <fstream>
#include <vector>

namespace {

void WriteBytes(const std::filesystem::path& path, const std::vector<unsigned char>& bytes) {
    std::ofstream stream(path, std::ios::binary);
    stream.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
}

std::vector<unsigned char> MinimalPe(std::uint16_t machine) {
    std::vector<unsigned char> bytes(0x50, 0);
    bytes[0] = 'M';
    bytes[1] = 'Z';
    bytes[0x3C] = 0x40;
    bytes[0x40] = 'P';
    bytes[0x41] = 'E';
    bytes[0x44] = static_cast<unsigned char>(machine & 0xFF);
    bytes[0x45] = static_cast<unsigned char>((machine >> 8) & 0xFF);
    return bytes;
}

void WritePlayer(const std::filesystem::path& root, std::uint16_t machine, bool engine) {
    std::filesystem::create_directories(root / L"Plugins");
    WriteBytes(root / L"MediaMonkey.exe", MinimalPe(machine));
    if (engine) {
        WriteBytes(root / L"MediaMonkeyEngine.exe", MinimalPe(machine));
    }
}

mmb::AsioDriverEntry Driver(const char* clsid, const char* name) {
    mmb::AsioDriverEntry entry;
    entry.clsid = clsid;
    entry.description = name;
    entry.has_x64 = true;
    return entry;
}

}  // namespace

TEST_CASE("install layout puts the plugin in Plugins and the hosts in Program Files") {
    const mmb::install::InstallLayout layout = mmb::install::LayoutFor(
        L"C:\\Program Files (x86)\\MediaMonkey 5", L"C:\\Program Files\\mm-asio-dsd-bridge\\");
    CHECK(layout.plugin == L"C:\\Program Files (x86)\\MediaMonkey 5\\Plugins\\out_asio_bridge.dll");
    CHECK(layout.host64 == L"C:\\Program Files\\mm-asio-dsd-bridge\\asio-bridge-host64.exe");
    CHECK(layout.host32 == L"C:\\Program Files\\mm-asio-dsd-bridge\\asio-bridge-host32.exe");
    CHECK(layout.mmip == L"C:\\Program Files\\mm-asio-dsd-bridge\\mmAsioDsdBridge.mmip");
    CHECK(layout.addon_directory == L"C:\\Program Files (x86)\\MediaMonkey 5\\Scripts\\mmAsioDsdBridge");
    CHECK(layout.toolbar_icon ==
          L"C:\\Program Files (x86)\\MediaMonkey 5\\Scripts\\mmAsioDsdBridge\\skin\\icon\\asioDsdBridge.svg");
}

TEST_CASE("user addon folders follow the MediaMonkey data folder") {
    const std::vector<std::filesystem::path> regular = mmb::install::UserAddonDirectories(
        L"C:\\Program Files (x86)\\MediaMonkey 5", L"C:\\Users\\Ken\\AppData\\Roaming\\", false);
    REQUIRE(regular.size() == 1);
    CHECK(regular[0] == L"C:\\Users\\Ken\\AppData\\Roaming\\MediaMonkey5\\Scripts\\mmAsioDsdBridge");

    const std::vector<std::filesystem::path> both = mmb::install::UserAddonDirectories(
        L"D:\\MM", L"C:\\Users\\Ken\\AppData\\Roaming", true);
    REQUIRE(both.size() == 2);
    CHECK(both[0] == L"C:\\Users\\Ken\\AppData\\Roaming\\MediaMonkey5\\Scripts\\mmAsioDsdBridge");
    CHECK(both[1] == L"D:\\MM\\Portable\\Scripts\\mmAsioDsdBridge");

    const std::vector<std::filesystem::path> portable_only =
        mmb::install::UserAddonDirectories(L"D:\\MM\\", {}, true);
    REQUIRE(portable_only.size() == 1);
    CHECK(portable_only[0] == L"D:\\MM\\Portable\\Scripts\\mmAsioDsdBridge");

    CHECK(mmb::install::UserAddonDirectories(L"D:\\MM", {}, false).empty());
}

TEST_CASE("PE machine check accepts a 32-bit player and rejects a 64-bit one") {
    mmb_test::TempDir dir;
    WriteBytes(dir.path() / L"player.exe", MinimalPe(mmb::install::kPeMachineI386));
    const mmb::install::PeHeader i386 = mmb::install::ReadPeMachine(dir.path() / L"player.exe");
    CHECK(i386.is_pe);
    CHECK(i386.machine == mmb::install::kPeMachineI386);

    WriteBytes(dir.path() / L"player64.exe", MinimalPe(mmb::install::kPeMachineAmd64));
    const mmb::install::PeHeader amd64 = mmb::install::ReadPeMachine(dir.path() / L"player64.exe");
    CHECK(amd64.is_pe);
    CHECK(amd64.machine == mmb::install::kPeMachineAmd64);

    WriteBytes(dir.path() / L"notes.txt", {'h', 'i'});
    CHECK_FALSE(mmb::install::ReadPeMachine(dir.path() / L"notes.txt").is_pe);
    CHECK_FALSE(mmb::install::ReadPeMachine(dir.path() / L"missing.exe").is_pe);
}

TEST_CASE("DetectMediaMonkey keeps a 32-bit install and rejects a 64-bit one") {
    mmb_test::TempDir root;
    const std::filesystem::path good = root.path() / L"good";
    const std::filesystem::path bad = root.path() / L"bad";
    WritePlayer(good, mmb::install::kPeMachineI386, true);
    WritePlayer(bad, mmb::install::kPeMachineAmd64, true);

    const mmb::install::DetectResult found = mmb::install::DetectMediaMonkey({bad, good});
    CHECK(found.found);
    CHECK(found.directory == good);

    const mmb::install::DetectResult rejected = mmb::install::DetectMediaMonkey({bad});
    CHECK_FALSE(rejected.found);
    CHECK(rejected.error == mmb::install::kNot32BitMessage);

    const mmb::install::DetectResult missing = mmb::install::DetectMediaMonkey({root.path() / L"nowhere"});
    CHECK_FALSE(missing.found);
}

TEST_CASE("ValidateMediaMonkeyDir requires a 32-bit player and a writable Plugins and Scripts") {
    mmb_test::TempDir root;
    const std::filesystem::path player = root.path() / L"MediaMonkey";
    WritePlayer(player, mmb::install::kPeMachineI386, false);
    const mmb::install::ValidateResult ok = mmb::install::ValidateMediaMonkeyDir(player);
    CHECK(ok.ok);
    CHECK(std::filesystem::is_directory(player / L"Scripts"));

    WriteBytes(player / L"MediaMonkeyEngine.exe", MinimalPe(mmb::install::kPeMachineAmd64));
    const mmb::install::ValidateResult rejected = mmb::install::ValidateMediaMonkeyDir(player);
    CHECK_FALSE(rejected.ok);
    CHECK(rejected.error == mmb::install::kNot32BitMessage);

    const mmb::install::ValidateResult absent = mmb::install::ValidateMediaMonkeyDir(root.path() / L"missing");
    CHECK_FALSE(absent.ok);
}

TEST_CASE("driver default prefers the remembered CLSID, then one driver, then one online driver") {
    const mmb::AsioDriverEntry ifi = Driver("{426061F8-AE6F-457B-9CEB-DF937A008053}", "iFi");
    const mmb::AsioDriverEntry fiio = Driver("{232685C6-6548-49D8-846D-4141A3EF7560}", "FiiO");
    CHECK(mmb::install::ChooseDefaultDriver({ifi, fiio}, ifi.clsid, {}) == ifi.clsid);
    CHECK(mmb::install::ChooseDefaultDriver({ifi}, "", {}) == ifi.clsid);
    CHECK(mmb::install::ChooseDefaultDriver({ifi, fiio}, "", {{ifi.clsid, true}, {fiio.clsid, false}}) == ifi.clsid);
    CHECK(mmb::install::ChooseDefaultDriver({ifi, fiio}, "", {{ifi.clsid, true}, {fiio.clsid, true}}).empty());
}

TEST_CASE("probe selects Auto when native DSD is usable and ForceDoP otherwise") {
    const char* native = R"({
        "ok": true, "online": true,
        "native_dsd": {"supported": true, "sample_type": "DSDInt8MSB1"},
        "rates": {"DSD64": {"native": true, "dop": true}}
    })";
    const mmb::install::ProbeSuggestion accepted = mmb::install::InterpretProbeOutput(native, false);
    CHECK(accepted.apply);
    CHECK(accepted.dsd_mode == mmb::DsdMode::Auto);
    CHECK(accepted.bit_order == mmb::BitOrder::Auto);
    CHECK(accepted.status.find("DSDInt8MSB1") != std::string::npos);

    const char* dop_only = R"({
        "ok": true, "online": true,
        "native_dsd": {"supported": false, "sample_type": ""},
        "rates": {"DSD64": {"native": false, "dop": true}}
    })";
    const mmb::install::ProbeSuggestion forced = mmb::install::InterpretProbeOutput(dop_only, false);
    CHECK(forced.apply);
    CHECK(forced.dsd_mode == mmb::DsdMode::ForceDoP);
    CHECK(forced.bit_order == mmb::BitOrder::Auto);

    const mmb::install::ProbeSuggestion offline = mmb::install::InterpretProbeOutput("not json", true);
    CHECK_FALSE(offline.apply);
    CHECK(offline.status == mmb::install::kProbeOfflineStatus);
}

TEST_CASE("fresh install writes the selected profile and an upgrade keeps the saved one") {
    mmb::install::InstallChoiceText text;
    text.clsid = "{426061f8-ae6f-457b-9ceb-df937a008053}";
    text.dsd_mode = "Auto";
    text.bit_order = "Auto";
    text.silence_ms = "100";
    text.wasapi_mode = "Shared";
    text.settle_ms = "50";
    text.log_level = "Info";
    std::string error;
    const std::optional<mmb::install::InstallChoices> choices = mmb::install::ParseInstallChoices(text, &error);
    REQUIRE(choices);

    const std::optional<mmb::BridgeConfig> fresh = mmb::install::MergeInstalledConfig(nullptr, *choices, &error);
    REQUIRE(fresh);
    CHECK(fresh->log_level == mmb::LogLevel::Info);
    CHECK(fresh->wasapi_device_id.empty());
    CHECK(fresh->active_driver_clsid == "{426061F8-AE6F-457B-9CEB-DF937A008053}");
    CHECK(fresh->drivers.at(fresh->active_driver_clsid).dsd_mode == mmb::DsdMode::Auto);
    CHECK(fresh->drivers.at(fresh->active_driver_clsid).bit_order == mmb::BitOrder::Auto);

    mmb::BridgeConfig existing = *fresh;
    existing.log_level = mmb::LogLevel::Debug;
    existing.wasapi_mode = mmb::WasapiMode::Exclusive;
    existing.wasapi_device_id = "{0.0.0.00000000}.{70e1487b-2208-4d8b-ba2c-8d301c962621}";
    existing.drivers["{232685C6-6548-49D8-846D-4141A3EF7560}"] = mmb::DriverProfile{};
    existing.drivers[existing.active_driver_clsid].silence_ms = 250;

    mmb::install::InstallChoices upgrade = *choices;
    upgrade.silence_ms = 100;
    upgrade.log_level = mmb::LogLevel::Info;
    upgrade.wasapi_mode = mmb::WasapiMode::Shared;
    const std::optional<mmb::BridgeConfig> kept = mmb::install::MergeInstalledConfig(&existing, upgrade, &error);
    REQUIRE(kept);
    CHECK(kept->log_level == mmb::LogLevel::Debug);
    CHECK(kept->wasapi_mode == mmb::WasapiMode::Exclusive);
    CHECK(kept->wasapi_device_id == existing.wasapi_device_id);
    CHECK(kept->drivers.at(existing.active_driver_clsid).silence_ms == 250);
    CHECK(kept->drivers.count("{232685C6-6548-49D8-846D-4141A3EF7560}") == 1);

    upgrade.apply_profile = true;
    upgrade.apply_globals = true;
    const std::optional<mmb::BridgeConfig> edited = mmb::install::MergeInstalledConfig(&existing, upgrade, &error);
    REQUIRE(edited);
    CHECK(edited->log_level == mmb::LogLevel::Debug);
    CHECK(edited->wasapi_device_id == existing.wasapi_device_id);
    CHECK(edited->wasapi_mode == mmb::WasapiMode::Shared);
    CHECK(edited->drivers.at(existing.active_driver_clsid).silence_ms == 100);
    CHECK(edited->drivers.count("{232685C6-6548-49D8-846D-4141A3EF7560}") == 1);
}

TEST_CASE("uninstall cleanup runs only for a full remove that is not an upgrade") {
    CHECK(mmb::install::ShouldCleanupOnUninstall(true, false));
    CHECK_FALSE(mmb::install::ShouldCleanupOnUninstall(true, true));
    CHECK_FALSE(mmb::install::ShouldCleanupOnUninstall(false, false));
}

TEST_CASE("shared config cleanup deletes only the named files and refuses a reparse point") {
    mmb_test::TempDir dir;
    const std::filesystem::path root = dir.path();
    WriteBytes(root / L"asio-bridge.json", {'{', '}'});
    WriteBytes(root / L"asio-bridge.json.tmp", {'t'});
    WriteBytes(root / L"keep.txt", {'k'});

    const mmb::install::CleanupReport skipped =
        mmb::install::CleanupSharedConfigDir(root, [](const std::filesystem::path&) { return true; });
    CHECK(skipped.skipped_reparse);
    CHECK(std::filesystem::exists(root / L"asio-bridge.json"));
    CHECK(std::filesystem::exists(root / L"keep.txt"));

    const mmb::install::CleanupReport removed = mmb::install::CleanupSharedConfigDir(root);
    CHECK_FALSE(removed.skipped_reparse);
    CHECK_FALSE(std::filesystem::exists(root / L"asio-bridge.json"));
    CHECK_FALSE(std::filesystem::exists(root / L"asio-bridge.json.tmp"));
    CHECK(std::filesystem::exists(root / L"keep.txt"));
    CHECK(removed.left_non_empty);
    CHECK(std::filesystem::is_directory(root));
}

TEST_CASE("user runtime cleanup removes the session file and logs") {
    mmb_test::TempDir dir;
    const std::filesystem::path root = dir.path();
    std::filesystem::create_directories(root / L"logs");
    WriteBytes(root / L"session.json", {'s'});
    WriteBytes(root / L"logs" / L"plugin.log", {'p'});
    WriteBytes(root / L"logs" / L"plugin.log.1", {'1'});

    const mmb::install::CleanupReport removed = mmb::install::CleanupUserRuntimeDir(root);
    CHECK(removed.removed_directory);
    CHECK_FALSE(std::filesystem::exists(root));
}

TEST_CASE("shutdown closes MediaMonkey, then the engine, then the hosts") {
    CHECK(mmb::install::ShutdownRankFor(L"MediaMonkey.exe") == mmb::install::ShutdownRank::MediaMonkey);
    CHECK(mmb::install::ShutdownRankFor(L"MEDIAMONKEYENGINE.EXE") == mmb::install::ShutdownRank::Engine);
    CHECK(mmb::install::ShutdownRankFor(L"asio-bridge-host64.exe") == mmb::install::ShutdownRank::Host);
    CHECK(mmb::install::ShutdownRankFor(L"asio-bridge-host32.exe") == mmb::install::ShutdownRank::Host);
    CHECK(mmb::install::ShutdownRankFor(L"msiexec.exe") == mmb::install::ShutdownRank::Ignore);
    CHECK(mmb::install::ShutdownRankForDescription(L"MediaMonkey 2024") == mmb::install::ShutdownRank::MediaMonkey);
    CHECK(mmb::install::ShutdownRankForDescription(L"MediaMonkey 2024 (32 bit)") == mmb::install::ShutdownRank::MediaMonkey);
    CHECK(mmb::install::ShutdownRankForDescription(L"MediaMonkey Engine") == mmb::install::ShutdownRank::Engine);
    CHECK(mmb::install::ShutdownRankForDescription(L"Not a player") == mmb::install::ShutdownRank::Ignore);
    CHECK(mmb::install::IsMediaMonkeyPlayerImage(L"MediaMonkeyEngine.exe"));
    CHECK(mmb::install::IsMediaMonkeyPlayerImage(L"MEDIAMONKEY.EXE"));
    CHECK_FALSE(mmb::install::IsMediaMonkeyPlayerImage(L"asio-bridge-host64.exe"));
    CHECK_FALSE(mmb::install::IsMediaMonkeyPlayerImage(L"notepad.exe"));
    CHECK(mmb::install::IsProcessUnderMediaMonkey(
        L"C:\\Program Files (x86)\\MediaMonkey 5\\player.exe", L"C:\\Program Files (x86)\\MediaMonkey 5"));
    CHECK_FALSE(mmb::install::IsProcessUnderMediaMonkey(
        L"C:\\Program Files (x86)\\MediaMonkey 50\\player.exe", L"C:\\Program Files (x86)\\MediaMonkey 5"));
    CHECK_FALSE(mmb::install::IsProcessUnderMediaMonkey(L"C:\\Windows\\notepad.exe", L"C:\\Program Files (x86)\\MediaMonkey 5"));
    CHECK(static_cast<int>(mmb::install::ShutdownRank::MediaMonkey) < static_cast<int>(mmb::install::ShutdownRank::Engine));
    CHECK(static_cast<int>(mmb::install::ShutdownRank::Engine) < static_cast<int>(mmb::install::ShutdownRank::Host));
}

TEST_CASE("MediaMonkey service is stopped and started only when it was running") {
    using mmb::install::PlanServiceChange;
    using mmb::install::ServiceAction;
    using mmb::install::ServiceStartMode;
    using mmb::install::ServiceState;
    CHECK(std::wstring(mmb::install::kMediaMonkeyServiceName) == L"MediaMonkey5Service");
    CHECK(mmb::install::ServiceStopBudgetMs(0) == mmb::install::kServiceStopFloorMs);
    CHECK(mmb::install::ServiceStopBudgetMs(30000) == mmb::install::kServiceStopFloorMs);
    CHECK(mmb::install::ServiceStopBudgetMs(240000) == 240000u);
    CHECK(mmb::install::ServiceStopBudgetMs(600000) == mmb::install::kServiceStopCapMs);

    const ServiceAction leave;
    CHECK(PlanServiceChange(ServiceState::Absent, ServiceStartMode::Enabled) == leave);
    CHECK(PlanServiceChange(ServiceState::Stopped, ServiceStartMode::Enabled) == leave);
    CHECK(PlanServiceChange(ServiceState::Stopped, ServiceStartMode::Disabled) == leave);

    const ServiceAction wait_only{.stop = false, .wait_until_stopped = true, .start_when_finished = false};
    CHECK(PlanServiceChange(ServiceState::StopPending, ServiceStartMode::Enabled) == wait_only);
    CHECK(PlanServiceChange(ServiceState::StopPending, ServiceStartMode::Disabled) == wait_only);

    const ServiceAction restart{.stop = true, .wait_until_stopped = true, .start_when_finished = true};
    const ServiceAction stop_disabled{.stop = true, .wait_until_stopped = true, .start_when_finished = false};
    for (const ServiceState state : {ServiceState::Running, ServiceState::StartPending, ServiceState::ContinuePending,
                                     ServiceState::PausePending, ServiceState::Paused, ServiceState::Unknown}) {
        CHECK(PlanServiceChange(state, ServiceStartMode::Enabled) == restart);
        CHECK(PlanServiceChange(state, ServiceStartMode::Disabled) == stop_disabled);
    }
}
