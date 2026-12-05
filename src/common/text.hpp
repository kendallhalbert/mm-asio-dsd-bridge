#pragma once

#include <string>
#include <string_view>

namespace mmb {

// UTF-8 <-> UTF-16 conversion. Invalid input is converted with replacement
// characters rather than rejected, so a log line or a path never vanishes.
std::wstring WideFromUtf8(std::string_view text);
std::string Utf8FromWide(std::wstring_view text);

constexpr char ToLowerAscii(char ch) noexcept {
    return (ch >= 'A' && ch <= 'Z') ? static_cast<char>(ch - 'A' + 'a') : ch;
}

constexpr char ToUpperAscii(char ch) noexcept {
    return (ch >= 'a' && ch <= 'z') ? static_cast<char>(ch - 'a' + 'A') : ch;
}

constexpr bool EqualsIgnoreCaseAscii(std::string_view left, std::string_view right) noexcept {
    if (left.size() != right.size()) {
        return false;
    }
    for (std::size_t index = 0; index < left.size(); ++index) {
        if (ToLowerAscii(left[index]) != ToLowerAscii(right[index])) {
            return false;
        }
    }
    return true;
}

}  // namespace mmb
