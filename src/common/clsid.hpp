#pragma once

#include "common/text.hpp"

#include <string>
#include <string_view>

namespace mmb {

// A COM class id in registry form: {xxxxxxxx-xxxx-xxxx-xxxx-xxxxxxxxxxxx},
// 38 characters, hexadecimal digits in either case.
constexpr bool IsValidClsid(std::string_view text) noexcept {
    if (text.size() != 38 || text.front() != '{' || text.back() != '}') {
        return false;
    }
    for (std::size_t index = 1; index < 37; ++index) {
        const char ch = text[index];
        const bool dash_position = index == 9 || index == 14 || index == 19 || index == 24;
        if (dash_position) {
            if (ch != '-') {
                return false;
            }
            continue;
        }
        const bool hex = (ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f') || (ch >= 'A' && ch <= 'F');
        if (!hex) {
            return false;
        }
    }
    return true;
}

// Configuration and driver lists are keyed by the upper-case form so the same
// driver never appears under two spellings.
inline std::string NormalizeClsid(std::string_view text) {
    std::string normalized(text);
    for (char& ch : normalized) {
        ch = ToUpperAscii(ch);
    }
    return normalized;
}

}  // namespace mmb
