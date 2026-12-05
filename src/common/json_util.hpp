#pragma once

// Internal to src/common: keeps nlohmann/json out of the public headers.

#include "common/config.hpp"

#include <nlohmann/json.hpp>

#include <cstdint>
#include <limits>
#include <string>
#include <utility>

namespace mmb::detail {

// Insertion-ordered so files and messages keep the documented field order.
using Json = nlohmann::ordered_json;

inline const Json* Find(const Json& object, const char* key) {
    const auto it = object.find(key);
    return it == object.end() ? nullptr : &(*it);
}

// Accepts any JSON integer that fits in [min, max]. Rejects floats, so 50.5
// is never silently truncated.
inline bool ReadIntInRange(const Json& value, std::int64_t min, std::int64_t max, std::int64_t& out) {
    std::int64_t number = 0;
    if (value.is_number_unsigned()) {
        const auto raw = value.get<std::uint64_t>();
        if (raw > static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max())) {
            return false;
        }
        number = static_cast<std::int64_t>(raw);
    } else if (value.is_number_integer()) {
        number = value.get<std::int64_t>();
    } else {
        return false;
    }
    if (number < min || number > max) {
        return false;
    }
    out = number;
    return true;
}

// Compact UTF-8 text. Invalid UTF-8 in a string is replaced, never thrown.
inline std::string Dump(const Json& json, int indent = -1) {
    return json.dump(indent, ' ', false, Json::error_handler_t::replace);
}

Json ProfileToJson(const DriverProfile& profile);
bool ProfileFromJson(const Json& value, DriverProfile& profile, std::string* error);

inline void SetError(std::string* error, std::string text) {
    if (error != nullptr) {
        *error = std::move(text);
    }
}

}  // namespace mmb::detail
