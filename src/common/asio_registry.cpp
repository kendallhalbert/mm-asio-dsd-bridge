#include "common/asio_registry.hpp"

#include "common/clsid.hpp"
#include "common/text.hpp"

#include <windows.h>

#include <algorithm>
#include <cwchar>
#include <iterator>
#include <map>
#include <utility>

namespace mmb {
namespace {

std::wstring ReadStringValue(HKEY key, const wchar_t* name) {
    DWORD bytes = 0;
    if (::RegGetValueW(key, nullptr, name, RRF_RT_REG_SZ, nullptr, nullptr, &bytes) != ERROR_SUCCESS || bytes == 0) {
        return {};
    }
    std::wstring value(bytes / sizeof(wchar_t) + 1, L'\0');
    DWORD capacity = static_cast<DWORD>(value.size() * sizeof(wchar_t));
    if (::RegGetValueW(key, nullptr, name, RRF_RT_REG_SZ, nullptr, value.data(), &capacity) != ERROR_SUCCESS) {
        return {};
    }
    value.resize(wcsnlen(value.c_str(), value.size()));
    return value;
}

std::string Trim(std::string text) {
    const auto first = text.find_first_not_of(" \t");
    if (first == std::string::npos) {
        return {};
    }
    const auto last = text.find_last_not_of(" \t");
    return text.substr(first, last - first + 1);
}

}  // namespace

std::vector<RawAsioEntry> ReadAsioRegistryView(bool want_64bit) {
    std::vector<RawAsioEntry> entries;
    const REGSAM view = want_64bit ? KEY_WOW64_64KEY : KEY_WOW64_32KEY;

    HKEY root = nullptr;
    if (::RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\ASIO", 0, KEY_READ | view, &root) != ERROR_SUCCESS) {
        return entries;
    }

    for (DWORD index = 0;; ++index) {
        wchar_t name[256] = {};
        DWORD name_length = static_cast<DWORD>(std::size(name));
        const LSTATUS status = ::RegEnumKeyExW(root, index, name, &name_length, nullptr, nullptr, nullptr, nullptr);
        if (status == ERROR_NO_MORE_ITEMS) {
            break;
        }
        if (status != ERROR_SUCCESS) {
            continue;
        }

        HKEY driver = nullptr;
        if (::RegOpenKeyExW(root, name, 0, KEY_READ | view, &driver) != ERROR_SUCCESS) {
            continue;
        }
        RawAsioEntry entry;
        entry.subkey = Utf8FromWide(std::wstring_view(name, name_length));
        entry.clsid = Utf8FromWide(ReadStringValue(driver, L"CLSID"));
        entry.description = Utf8FromWide(ReadStringValue(driver, L"Description"));
        entry.is_64bit = want_64bit;
        ::RegCloseKey(driver);
        entries.push_back(std::move(entry));
    }

    ::RegCloseKey(root);
    return entries;
}

std::vector<AsioDriverEntry> DeduplicateAsioDrivers(const std::vector<RawAsioEntry>& raw) {
    struct Merged {
        AsioDriverEntry entry;
        bool description_from_x64 = false;
    };
    std::map<std::string, Merged> by_clsid;

    for (const RawAsioEntry& item : raw) {
        const std::string clsid = NormalizeClsid(Trim(item.clsid));
        if (!IsValidClsid(clsid)) {
            continue;
        }
        std::string description = Trim(item.description);
        if (description.empty()) {
            description = Trim(item.subkey);
        }

        Merged& merged = by_clsid[clsid];
        merged.entry.clsid = clsid;
        if (item.is_64bit) {
            merged.entry.has_x64 = true;
        } else {
            merged.entry.has_x86 = true;
        }
        const bool take_description =
            merged.entry.description.empty() || (item.is_64bit && !merged.description_from_x64);
        if (take_description && !description.empty()) {
            merged.entry.description = std::move(description);
            merged.description_from_x64 = item.is_64bit;
        }
    }

    std::vector<AsioDriverEntry> drivers;
    drivers.reserve(by_clsid.size());
    for (auto& [clsid, merged] : by_clsid) {
        drivers.push_back(std::move(merged.entry));
    }
    std::sort(drivers.begin(), drivers.end(), [](const AsioDriverEntry& left, const AsioDriverEntry& right) {
        if (left.description != right.description) {
            return left.description < right.description;
        }
        return left.clsid < right.clsid;
    });
    return drivers;
}

std::vector<AsioDriverEntry> EnumerateAsioDrivers() {
    std::vector<RawAsioEntry> raw = ReadAsioRegistryView(true);
    std::vector<RawAsioEntry> x86 = ReadAsioRegistryView(false);
    raw.insert(raw.end(), std::make_move_iterator(x86.begin()), std::make_move_iterator(x86.end()));
    return DeduplicateAsioDrivers(raw);
}

}  // namespace mmb
