#pragma once

// PCM render-device selection (docs/asio_dop_spec.md section 5.2).
// ChooseDevice is pure. EnumerateRenderDevices talks to WASAPI and is only
// called from the plugin, never from a test that must stay silent.

#include "common/text.hpp"

#include <string>
#include <string_view>
#include <vector>

namespace mmb::plugin {

struct WasapiEndpoint {
    std::string id;
    std::string name;
    bool is_default = false;
};

struct DeviceChoice {
    // Empty means "open the Windows default render endpoint".
    std::string id;
    // True when a stored id was not among the active endpoints, so this
    // track uses the default and the stored id is left untouched.
    bool fell_back = false;
};

// `stored_id` empty: the default, with fell_back false.
// `stored_id` present in `devices`: that device.
// `stored_id` absent: the default, with fell_back true.
// The caller's stored id is never modified.
inline DeviceChoice ChooseDevice(std::string_view stored_id, const std::vector<WasapiEndpoint>& devices) {
    if (!stored_id.empty()) {
        for (const WasapiEndpoint& device : devices) {
            if (mmb::EqualsIgnoreCaseAscii(device.id, stored_id)) {
                return DeviceChoice{std::string(stored_id), false};
            }
        }
        return DeviceChoice{"", true};
    }
    return DeviceChoice{};
}

// Active render endpoints. `error` is set and the list is empty when the
// enumerator cannot be created. A machine with no playback device returns an
// empty list and no error.
std::vector<WasapiEndpoint> EnumerateRenderDevices(std::string* error);

}  // namespace mmb::plugin
