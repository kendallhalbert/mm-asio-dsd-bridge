#pragma once

#include "common/config.hpp"
#include "common/log_level.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace mmb {

// Control channel between out_asio_bridge.dll and asio-bridge-host,
// docs/asio_dop_spec.md section 6.1. Audio never travels over this pipe.

// \\.\pipe\mm_asio_dsd_bridge_<pid>, where pid is the MediaMonkey process id.
std::wstring PipeNameForProcess(unsigned long process_id);

// Largest JSON payload either side accepts.
inline constexpr std::uint32_t kMaxPipeMessageBytes = 1024u * 1024u;

// Framing: a little-endian uint32 byte count followed by that many bytes of
// UTF-8 JSON. `pipe` is a Win32 HANDLE opened for synchronous I/O.
//
// Both return false on an I/O error, on a closed pipe, and when the payload
// is empty or larger than kMaxPipeMessageBytes.
bool WritePipeMessage(void* pipe, std::string_view payload, std::string* error);
bool ReadPipeMessage(void* pipe, std::string& payload, std::string* error);

enum class PipeCommand { Open, Play, Pause, Seek, Stop, Status };

std::string_view ToString(PipeCommand command) noexcept;
std::optional<PipeCommand> ParsePipeCommand(std::string_view text) noexcept;

// DLL -> host. Only the fields that belong to `cmd` are serialized.
struct PipeRequest {
    PipeCommand cmd = PipeCommand::Status;

    // open
    std::string path;   // UTF-8 path of the .dsf file
    std::string clsid;  // ASIO driver CLSID
    DriverProfile profile;
    LogLevel log_level = kDefaultLogLevel;

    // pause
    bool paused = false;

    // seek
    std::uint32_t time_ms = 0;

    bool operator==(const PipeRequest&) const = default;
};

// Host -> DLL, sent in reply to every request.
struct PipeResponse {
    bool ok = false;
    std::string mode;  // e.g. "DSD64 Native (LSB1)", "DSD128 DoP"
    std::uint64_t position_ms = 0;
    std::uint64_t duration_ms = 0;
    bool playing = false;
    bool eof = false;
    std::string error;

    bool operator==(const PipeResponse&) const = default;
};

std::string SerializeRequest(const PipeRequest& request);
std::string SerializeResponse(const PipeResponse& response);

// Reject unknown commands, missing required fields, wrong types and
// out-of-range values. On failure `error` names the problem.
std::optional<PipeRequest> ParseRequest(std::string_view json_text, std::string* error);
std::optional<PipeResponse> ParseResponse(std::string_view json_text, std::string* error);

}  // namespace mmb
