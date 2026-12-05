#include "common/paths.hpp"

#include <windows.h>

#include <shlobj.h>

namespace mmb {
namespace {

std::filesystem::path KnownFolder(const KNOWNFOLDERID& id) {
    PWSTR raw = nullptr;
    std::filesystem::path folder;
    if (SUCCEEDED(::SHGetKnownFolderPath(id, KF_FLAG_DEFAULT, nullptr, &raw)) && raw != nullptr) {
        folder = raw;
    }
    ::CoTaskMemFree(raw);
    return folder;
}

std::filesystem::path AppFolderUnder(const KNOWNFOLDERID& id) {
    std::filesystem::path folder = KnownFolder(id);
    if (folder.empty()) {
        return {};
    }
    return folder / kAppDirName;
}

}  // namespace

std::filesystem::path GetLocalDataDirectory() {
    return AppFolderUnder(FOLDERID_LocalAppData);
}

std::filesystem::path GetLogsDirectory() {
    std::filesystem::path folder = GetLocalDataDirectory();
    if (folder.empty()) {
        return {};
    }
    return folder / L"logs";
}

std::filesystem::path GetSessionFilePath() {
    std::filesystem::path folder = GetLocalDataDirectory();
    if (folder.empty()) {
        return {};
    }
    return folder / kSessionFileName;
}

std::filesystem::path GetConfigDirectory() {
    return AppFolderUnder(FOLDERID_ProgramData);
}

std::filesystem::path GetConfigPath() {
    std::filesystem::path folder = GetConfigDirectory();
    if (folder.empty()) {
        return {};
    }
    return folder / kConfigFileName;
}

}  // namespace mmb
