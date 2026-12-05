#include "common/ipc_protocol.hpp"

#include "common/clsid.hpp"
#include "common/json_util.hpp"

#include <windows.h>

#include <limits>
#include <utility>

namespace mmb {
namespace {

using detail::Find;
using detail::Json;
using detail::SetError;

constexpr PipeCommand kCommands[] = {
    PipeCommand::Open, PipeCommand::Play, PipeCommand::Pause, PipeCommand::Seek, PipeCommand::Stop, PipeCommand::Status,
};

std::string Win32Message(const char* action, DWORD code) {
    std::string text(action);
    text.append(" failed (Win32 error ");
    text.append(std::to_string(code));
    text.append(")");
    return text;
}

bool WriteAll(HANDLE pipe, const char* data, std::size_t size, std::string* error) {
    std::size_t offset = 0;
    while (offset < size) {
        DWORD written = 0;
        if (::WriteFile(pipe, data + offset, static_cast<DWORD>(size - offset), &written, nullptr) == FALSE) {
            SetError(error, Win32Message("writing to the pipe", ::GetLastError()));
            return false;
        }
        if (written == 0) {
            SetError(error, "the pipe accepted no data");
            return false;
        }
        offset += written;
    }
    return true;
}

bool ReadAll(HANDLE pipe, char* data, std::size_t size, std::string* error) {
    std::size_t offset = 0;
    while (offset < size) {
        DWORD got = 0;
        if (::ReadFile(pipe, data + offset, static_cast<DWORD>(size - offset), &got, nullptr) == FALSE) {
            const DWORD code = ::GetLastError();
            // A message-mode pipe reports ERROR_MORE_DATA when the caller's
            // buffer is smaller than the message; the bytes read are valid.
            if (code != ERROR_MORE_DATA) {
                SetError(error, code == ERROR_BROKEN_PIPE ? std::string("the pipe was closed")
                                                          : Win32Message("reading from the pipe", code));
                return false;
            }
        }
        if (got == 0) {
            SetError(error, "the pipe was closed");
            return false;
        }
        offset += got;
    }
    return true;
}

bool ReadString(const Json& object, const char* key, std::string& out) {
    const Json* value = Find(object, key);
    if (value == nullptr || !value->is_string()) {
        return false;
    }
    out = value->get_ref<const std::string&>();
    return true;
}

bool ReadBool(const Json& object, const char* key, bool& out) {
    const Json* value = Find(object, key);
    if (value == nullptr || !value->is_boolean()) {
        return false;
    }
    out = value->get<bool>();
    return true;
}

bool ReadU64(const Json& object, const char* key, std::uint64_t& out) {
    const Json* value = Find(object, key);
    std::int64_t number = 0;
    if (value == nullptr || !detail::ReadIntInRange(*value, 0, std::numeric_limits<std::int64_t>::max(), number)) {
        return false;
    }
    out = static_cast<std::uint64_t>(number);
    return true;
}

}  // namespace

std::wstring PipeNameForProcess(unsigned long process_id) {
    return L"\\\\.\\pipe\\mm_asio_dsd_bridge_" + std::to_wstring(process_id);
}

bool WritePipeMessage(void* pipe, std::string_view payload, std::string* error) {
    if (payload.empty() || payload.size() > kMaxPipeMessageBytes) {
        SetError(error, "the message is empty or larger than 1 MB");
        return false;
    }
    const auto length = static_cast<std::uint32_t>(payload.size());
    const char header[4] = {
        static_cast<char>(length & 0xFF),
        static_cast<char>((length >> 8) & 0xFF),
        static_cast<char>((length >> 16) & 0xFF),
        static_cast<char>((length >> 24) & 0xFF),
    };
    // One buffer, one WriteFile: the frame is never interleaved with another writer's.
    std::string frame;
    frame.reserve(sizeof(header) + payload.size());
    frame.append(header, sizeof(header));
    frame.append(payload);
    return WriteAll(static_cast<HANDLE>(pipe), frame.data(), frame.size(), error);
}

bool ReadPipeMessage(void* pipe, std::string& payload, std::string* error) {
    payload.clear();
    unsigned char header[4] = {};
    if (!ReadAll(static_cast<HANDLE>(pipe), reinterpret_cast<char*>(header), sizeof(header), error)) {
        return false;
    }
    const std::uint32_t length = static_cast<std::uint32_t>(header[0]) | (static_cast<std::uint32_t>(header[1]) << 8) |
                                 (static_cast<std::uint32_t>(header[2]) << 16) |
                                 (static_cast<std::uint32_t>(header[3]) << 24);
    if (length == 0 || length > kMaxPipeMessageBytes) {
        SetError(error, "the message length prefix is zero or larger than 1 MB");
        return false;
    }
    payload.resize(length);
    if (!ReadAll(static_cast<HANDLE>(pipe), payload.data(), payload.size(), error)) {
        payload.clear();
        return false;
    }
    return true;
}

std::string_view ToString(PipeCommand command) noexcept {
    switch (command) {
    case PipeCommand::Open:
        return "open";
    case PipeCommand::Play:
        return "play";
    case PipeCommand::Pause:
        return "pause";
    case PipeCommand::Seek:
        return "seek";
    case PipeCommand::Stop:
        return "stop";
    case PipeCommand::Status:
        return "status";
    }
    return "status";
}

std::optional<PipeCommand> ParsePipeCommand(std::string_view text) noexcept {
    for (const PipeCommand command : kCommands) {
        if (text == ToString(command)) {
            return command;
        }
    }
    return std::nullopt;
}

std::string SerializeRequest(const PipeRequest& request) {
    Json json = Json::object();
    json["cmd"] = ToString(request.cmd);
    switch (request.cmd) {
    case PipeCommand::Open:
        json["path"] = request.path;
        json["clsid"] = NormalizeClsid(request.clsid);
        json["profile"] = detail::ProfileToJson(request.profile);
        json["log_level"] = ToString(request.log_level);
        break;
    case PipeCommand::Pause:
        json["paused"] = request.paused;
        break;
    case PipeCommand::Seek:
        json["time_ms"] = request.time_ms;
        break;
    case PipeCommand::Play:
    case PipeCommand::Stop:
    case PipeCommand::Status:
        break;
    }
    return detail::Dump(json);
}

std::string SerializeResponse(const PipeResponse& response) {
    Json json = Json::object();
    json["ok"] = response.ok;
    json["mode"] = response.mode;
    json["position_ms"] = response.position_ms;
    json["duration_ms"] = response.duration_ms;
    json["playing"] = response.playing;
    json["eof"] = response.eof;
    json["error"] = response.error;
    return detail::Dump(json);
}

std::optional<PipeRequest> ParseRequest(std::string_view json_text, std::string* error) {
    const Json document = Json::parse(json_text, nullptr, false);
    if (document.is_discarded() || !document.is_object()) {
        SetError(error, "a request must be a JSON object");
        return std::nullopt;
    }

    std::string command_text;
    if (!ReadString(document, "cmd", command_text)) {
        SetError(error, "cmd: missing or not a string");
        return std::nullopt;
    }
    const std::optional<PipeCommand> command = ParsePipeCommand(command_text);
    if (!command) {
        SetError(error, "cmd: unknown command '" + command_text + "'");
        return std::nullopt;
    }

    PipeRequest request;
    request.cmd = *command;

    switch (request.cmd) {
    case PipeCommand::Open: {
        if (!ReadString(document, "path", request.path) || request.path.empty()) {
            SetError(error, "open.path: missing, empty or not a string");
            return std::nullopt;
        }
        std::string clsid;
        if (!ReadString(document, "clsid", clsid) || !IsValidClsid(clsid)) {
            SetError(error, "open.clsid: missing or not a CLSID");
            return std::nullopt;
        }
        request.clsid = NormalizeClsid(clsid);
        if (const Json* profile = Find(document, "profile")) {
            std::string profile_error;
            if (!detail::ProfileFromJson(*profile, request.profile, &profile_error)) {
                SetError(error, "open.profile." + profile_error);
                return std::nullopt;
            }
        }
        if (const Json* level = Find(document, "log_level")) {
            const auto parsed = level->is_string() ? ParseLogLevel(level->get_ref<const std::string&>()) : std::nullopt;
            if (!parsed) {
                SetError(error, "open.log_level: must be Error, Warn, Info, Debug or Trace");
                return std::nullopt;
            }
            request.log_level = *parsed;
        }
        break;
    }
    case PipeCommand::Pause:
        if (!ReadBool(document, "paused", request.paused)) {
            SetError(error, "pause.paused: missing or not a boolean");
            return std::nullopt;
        }
        break;
    case PipeCommand::Seek: {
        std::uint64_t time_ms = 0;
        if (!ReadU64(document, "time_ms", time_ms) || time_ms > std::numeric_limits<std::uint32_t>::max()) {
            SetError(error, "seek.time_ms: missing or not an integer from 0 to 4294967295");
            return std::nullopt;
        }
        request.time_ms = static_cast<std::uint32_t>(time_ms);
        break;
    }
    case PipeCommand::Play:
    case PipeCommand::Stop:
    case PipeCommand::Status:
        break;
    }
    return request;
}

std::optional<PipeResponse> ParseResponse(std::string_view json_text, std::string* error) {
    const Json document = Json::parse(json_text, nullptr, false);
    if (document.is_discarded() || !document.is_object()) {
        SetError(error, "a response must be a JSON object");
        return std::nullopt;
    }

    PipeResponse response;
    if (!ReadBool(document, "ok", response.ok)) {
        SetError(error, "ok: missing or not a boolean");
        return std::nullopt;
    }

    // Everything else is optional so a bare {"ok":false,"error":"..."} is a valid reply.
    struct StringField {
        const char* key;
        std::string* target;
    };
    for (const StringField field : {StringField{"mode", &response.mode}, StringField{"error", &response.error}}) {
        if (const Json* value = Find(document, field.key)) {
            if (!value->is_string()) {
                SetError(error, std::string(field.key) + ": must be a string");
                return std::nullopt;
            }
            *field.target = value->get_ref<const std::string&>();
        }
    }

    struct NumberField {
        const char* key;
        std::uint64_t* target;
    };
    for (const NumberField field :
         {NumberField{"position_ms", &response.position_ms}, NumberField{"duration_ms", &response.duration_ms}}) {
        if (Find(document, field.key) != nullptr && !ReadU64(document, field.key, *field.target)) {
            SetError(error, std::string(field.key) + ": must be a non-negative integer");
            return std::nullopt;
        }
    }

    struct BoolField {
        const char* key;
        bool* target;
    };
    for (const BoolField field : {BoolField{"playing", &response.playing}, BoolField{"eof", &response.eof}}) {
        if (Find(document, field.key) != nullptr && !ReadBool(document, field.key, *field.target)) {
            SetError(error, std::string(field.key) + ": must be a boolean");
            return std::nullopt;
        }
    }
    return response;
}

}  // namespace mmb
