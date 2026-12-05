#pragma once

#include <string>
#include <vector>

namespace mmb {

// One subkey of HKLM\SOFTWARE\ASIO as read from a single registry view.
struct RawAsioEntry {
    std::string subkey;       // registry subkey name
    std::string clsid;        // CLSID value as written by the driver's installer
    std::string description;  // Description value; may be empty
    bool is_64bit = false;    // true: 64-bit view, false: WOW6432Node view
};

// A driver after both views have been merged on its CLSID.
struct AsioDriverEntry {
    std::string clsid;        // upper-case CLSID
    std::string description;  // display name
    bool has_x64 = false;
    bool has_x86 = false;

    // 64 when a 64-bit driver exists (asio-bridge-host64.exe), otherwise 32
    // (asio-bridge-host32.exe is needed only for drivers registered solely in
    // the 32-bit view).
    int PreferredBitness() const noexcept { return has_x64 ? 64 : 32; }

    bool operator==(const AsioDriverEntry&) const = default;
};

// Reads one registry view regardless of the caller's own bitness:
//   want_64bit == true  -> HKLM\SOFTWARE\ASIO              (KEY_WOW64_64KEY)
//   want_64bit == false -> HKLM\SOFTWARE\WOW6432Node\ASIO  (KEY_WOW64_32KEY)
// A missing key yields an empty list.
std::vector<RawAsioEntry> ReadAsioRegistryView(bool want_64bit);

// Merges raw entries on CLSID (case-insensitive). Entries without a valid
// CLSID are dropped. The description comes from the 64-bit entry when both
// exist, and falls back to the subkey name when the value is empty. The
// result is sorted by description, then CLSID.
std::vector<AsioDriverEntry> DeduplicateAsioDrivers(const std::vector<RawAsioEntry>& raw);

// Both views, merged.
std::vector<AsioDriverEntry> EnumerateAsioDrivers();

}  // namespace mmb
