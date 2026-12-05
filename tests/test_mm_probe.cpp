// Loads out_mm_probe.dll the way MediaMonkey does and drives it through a
// playback session. x86 only: the probe is a 32-bit Winamp output plugin.

#include "common/winamp_out.hpp"

#include "test_support.hpp"

#include <catch2/catch_test_macros.hpp>

#include <windows.h>

#include <algorithm>
#include <filesystem>
#include <string>
#include <vector>

using mmb_test::Lines;
using mmb_test::ReadFile;
using mmb_test::TempDir;

namespace {

// 44.1 kHz, 16-bit stereo.
constexpr int kBytesPerSecond = 44100 * 2 * 2;
constexpr int kBytesPer100Ms = kBytesPerSecond / 10;

// Loads the probe with its log redirected into a temporary directory, so the
// test never writes into the real %LOCALAPPDATA% profile.
class LoadedProbe {
public:
    LoadedProbe() {
        REQUIRE(::SetEnvironmentVariableW(L"MM_PROBE_LOG_DIR", temp_.path().c_str()) != FALSE);
        const std::filesystem::path dll = std::filesystem::path(MMB_PROBE_DLL_PATH).make_preferred();
        library_ = ::LoadLibraryW(dll.c_str());
        REQUIRE(library_ != nullptr);
        // The undecorated name is the one MediaMonkey looks up.
        const auto entry = reinterpret_cast<WinampGetOutModuleFn>(::GetProcAddress(library_, "winampGetOutModule"));
        REQUIRE(entry != nullptr);
        module_ = entry();
        REQUIRE(module_ != nullptr);
    }
    ~LoadedProbe() {
        if (library_ != nullptr) {
            ::FreeLibrary(library_);
        }
        ::SetEnvironmentVariableW(L"MM_PROBE_LOG_DIR", nullptr);
    }
    LoadedProbe(const LoadedProbe&) = delete;
    LoadedProbe& operator=(const LoadedProbe&) = delete;

    Out_Module* operator->() const { return module_; }
    std::vector<std::string> LogLines() const { return Lines(ReadFile(temp_.path() / L"probe_out.log")); }

private:
    TempDir temp_;
    HMODULE library_ = nullptr;
    Out_Module* module_ = nullptr;
};

int WriteBytes(const LoadedProbe& probe, int bytes) {
    std::vector<char> silence(static_cast<std::size_t>(bytes), 0);
    return probe->Write(silence.data(), bytes);
}

std::size_t IndexOf(const std::vector<std::string>& lines, const std::string& needle, std::size_t from = 0) {
    for (std::size_t index = from; index < lines.size(); ++index) {
        if (lines[index].find(needle) != std::string::npos) {
            return index;
        }
    }
    return lines.size();
}

std::size_t CountOf(const std::vector<std::string>& lines, const std::string& needle) {
    return static_cast<std::size_t>(std::count_if(lines.begin(), lines.end(), [&needle](const std::string& line) {
        return line.find(needle) != std::string::npos;
    }));
}

}  // namespace

TEST_CASE("the probe exports a version 0x10 Out_Module with every callback set", "[probe]") {
    const LoadedProbe probe;
    CHECK(probe->version == OUT_VER);
    CHECK(probe->version == 0x10);
    CHECK(std::string(probe->description) == "MM Probe (silent, logs calls)");
    CHECK(probe->id >= 65536);
    CHECK(probe->Config != nullptr);
    CHECK(probe->About != nullptr);
    CHECK(probe->Init != nullptr);
    CHECK(probe->Quit != nullptr);
    CHECK(probe->Open != nullptr);
    CHECK(probe->Close != nullptr);
    CHECK(probe->Write != nullptr);
    CHECK(probe->CanWrite != nullptr);
    CHECK(probe->IsPlaying != nullptr);
    CHECK(probe->Pause != nullptr);
    CHECK(probe->SetVolume != nullptr);
    CHECK(probe->SetPan != nullptr);
    CHECK(probe->Flush != nullptr);
    CHECK(probe->GetOutputTime != nullptr);
    CHECK(probe->GetWrittenTime != nullptr);
}

TEST_CASE("the probe consumes audio at real-time rate and logs the session", "[probe]") {
    const LoadedProbe probe;
    probe->Init();

    // Before Open nothing is accepted.
    CHECK(probe->CanWrite() == 0);
    CHECK(WriteBytes(probe, 4096) == 1);
    CHECK(probe->Open(0, 2, 16, 0, 0) < 0);

    const int latency = probe->Open(44100, 2, 16, 2000, 0);
    REQUIRE(latency == 2000);
    const int capacity = probe->CanWrite();
    CHECK(capacity == 2 * kBytesPerSecond);
    CHECK(probe->IsPlaying() == 0);
    CHECK(probe->GetOutputTime() == 0);
    CHECK(probe->GetWrittenTime() == 0);

    // 100 ms of audio is played out and then the output runs dry.
    REQUIRE(WriteBytes(probe, kBytesPer100Ms) == 0);
    CHECK(probe->GetWrittenTime() == 100);
    CHECK(probe->IsPlaying() == 1);
    ::Sleep(300);
    CHECK(probe->GetOutputTime() == 100);
    CHECK(probe->IsPlaying() == 0);

    // Fill the buffer. Playback advances with the clock, not with the writes.
    REQUIRE(WriteBytes(probe, 15 * kBytesPer100Ms) == 0);
    CHECK(probe->GetWrittenTime() == 1600);
    ::Sleep(200);
    const int after_sleep = probe->GetOutputTime();
    CHECK(after_sleep >= 250);
    CHECK(after_sleep < 1600);
    CHECK(probe->IsPlaying() == 1);
    CHECK(probe->CanWrite() < capacity);

    // More than the free space is refused and changes nothing.
    CHECK(WriteBytes(probe, capacity) == 1);
    CHECK(probe->GetWrittenTime() == 1600);

    // Pause freezes the position and reports the previous state.
    CHECK(probe->Pause(1) == 0);
    const int paused_at = probe->GetOutputTime();
    ::Sleep(150);
    CHECK(probe->GetOutputTime() == paused_at);
    CHECK(probe->IsPlaying() == 1);
    CHECK(probe->Pause(0) == 1);
    ::Sleep(50);
    CHECK(probe->GetOutputTime() > paused_at);

    // Volume and pan are logged when they change, not on every call.
    probe->SetVolume(200);
    probe->SetVolume(200);
    probe->SetVolume(255);
    probe->SetPan(0);
    probe->SetPan(0);

    // A seek drops what is buffered and restarts both clocks at the target.
    probe->Flush(5000);
    CHECK(probe->GetOutputTime() == 5000);
    CHECK(probe->GetWrittenTime() == 5000);
    CHECK(probe->IsPlaying() == 0);
    CHECK(probe->CanWrite() == capacity);
    REQUIRE(WriteBytes(probe, kBytesPer100Ms) == 0);
    CHECK(probe->GetWrittenTime() == 5100);

    probe->Close();
    CHECK(probe->CanWrite() == 0);
    probe->Quit();

    const std::vector<std::string> lines = probe.LogLines();
    REQUIRE_FALSE(lines.empty());
    const std::size_t none = lines.size();

    const std::size_t init = IndexOf(lines, "[probe] Init host=\"");
    const std::size_t bad_open = IndexOf(lines, "Open samplerate=0 numchannels=2 bitspersamp=16 bufferlenms=0 prebufferms=0 -> -1");
    const std::size_t open =
        IndexOf(lines, "[probe] Open samplerate=44100 numchannels=2 bitspersamp=16 bufferlenms=2000 prebufferms=0 -> 2000");
    const std::size_t first_write = IndexOf(lines, "Write (first after Open/Flush) len=17640 -> 0");
    const std::size_t pause = IndexOf(lines, "[probe] Pause pause=1 -> 0");
    const std::size_t resume = IndexOf(lines, "[probe] Pause pause=0 -> 1");
    const std::size_t flush = IndexOf(lines, "[probe] Flush t=5000 ");
    const std::size_t close = IndexOf(lines, "[probe] Close was_open=1 ");
    const std::size_t quit = IndexOf(lines, "[probe] Quit");

    for (const std::size_t index : {init, bad_open, open, first_write, pause, resume, flush, close, quit}) {
        CHECK(index != none);
    }
    // The log reads in call order.
    CHECK(init < bad_open);
    CHECK(bad_open < open);
    CHECK(open < first_write);
    CHECK(first_write < pause);
    CHECK(pause < resume);
    CHECK(resume < flush);
    CHECK(flush < close);
    CHECK(close < quit);

    // The first Write after the Flush is logged again.
    CHECK(IndexOf(lines, "Write (first after Open/Flush)", flush) != none);
    CHECK(CountOf(lines, "Write (first after Open/Flush)") == 2);

    // IsPlaying is logged when its answer changes.
    CHECK(IndexOf(lines, "IsPlaying -> 1") != none);
    CHECK(IndexOf(lines, "IsPlaying -> 0") != none);

    CHECK(CountOf(lines, "[probe] SetVolume volume=200") == 1);
    CHECK(CountOf(lines, "[probe] SetVolume volume=255") == 1);
    CHECK(CountOf(lines, "[probe] SetPan pan=0") == 1);

    // High-frequency calls are summarized, never one line each.
    const std::size_t summary = IndexOf(lines, "[probe] calls: Write n=");
    REQUIRE(summary != none);
    CHECK(lines[summary].find("CanWrite n=") != std::string::npos);
    CHECK(lines[summary].find("GetOutputTime n=") != std::string::npos);
    CHECK(CountOf(lines, "[probe] CanWrite") == 0);
    CHECK(CountOf(lines, "[probe] GetOutputTime") == 0);
    CHECK(CountOf(lines, "[probe] GetWrittenTime") == 0);
    CHECK(CountOf(lines, "[probe] Write ") == 2);

    // 1,700 ms were written in total across both segments.
    CHECK(lines[close].find("session_written_bytes=" + std::to_string(17 * kBytesPer100Ms)) != std::string::npos);
}

TEST_CASE("a second Open without Close is recorded as such", "[probe]") {
    const LoadedProbe probe;
    probe->Init();
    REQUIRE(probe->Open(44100, 2, 16, 0, 0) == 500);
    REQUIRE(probe->Open(88200, 2, 24, 0, 0) == 500);
    probe->Close();
    probe->Close();
    probe->Quit();

    const std::vector<std::string> lines = probe.LogLines();
    CHECK(CountOf(lines, "[output was already open]") == 1);
    CHECK(IndexOf(lines, "Open samplerate=88200 numchannels=2 bitspersamp=24 bufferlenms=0 prebufferms=0 -> 500 [output was already open]") !=
          lines.size());
    CHECK(CountOf(lines, "Close was_open=1") == 1);
    CHECK(CountOf(lines, "Close was_open=0") == 1);
}
