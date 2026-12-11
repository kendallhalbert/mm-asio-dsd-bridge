#include "plugin/config_dialog.hpp"

#include "plugin/bridge.hpp"
#include "plugin/resource.h"
#include "plugin/wasapi_devices.hpp"

#include "common/asio_registry.hpp"
#include "common/clsid.hpp"
#include "common/text.hpp"

#include <algorithm>
#include <map>
#include <string>
#include <vector>

namespace mmb::plugin {
namespace {

struct DialogState {
    Bridge* bridge = nullptr;
    std::vector<AsioDriverEntry> drivers;
    std::map<std::string, DriverProfile> profiles;
    std::vector<std::string> device_ids;
    int driver_index = -1;
};

int ModeIndex(DsdMode mode) {
    return mode == DsdMode::ForceDoP ? 1 : 0;
}

DsdMode ModeFrom(int index) {
    return index == 1 ? DsdMode::ForceDoP : DsdMode::Auto;
}

int OrderIndex(BitOrder order) {
    switch (order) {
    case BitOrder::LSB1:
        return 1;
    case BitOrder::MSB1:
        return 2;
    case BitOrder::Auto:
        return 0;
    }
    return 0;
}

BitOrder OrderFrom(int index) {
    if (index == 1) {
        return BitOrder::LSB1;
    }
    if (index == 2) {
        return BitOrder::MSB1;
    }
    return BitOrder::Auto;
}

void AddCombo(HWND combo, const wchar_t* text) {
    ::SendMessageW(combo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(text));
}

bool ReadNumber(HWND dialog, int id, int min_value, int max_value, int* value) {
    BOOL ok = FALSE;
    const UINT read = ::GetDlgItemInt(dialog, id, &ok, FALSE);
    if (ok == FALSE || read > static_cast<UINT>(max_value) || static_cast<int>(read) < min_value) {
        return false;
    }
    *value = static_cast<int>(read);
    return true;
}

bool ReadProfile(HWND dialog, DriverProfile* profile) {
    int silence = 0;
    if (!ReadNumber(dialog, IDC_SILENCE, 0, kMaxSilenceMs, &silence)) {
        ::MessageBoxW(dialog, L"Silence lead-in must be a whole number from 0 to 1000.", L"ASIO DSD Bridge", MB_OK | MB_ICONWARNING);
        return false;
    }
    profile->dsd_mode = ModeFrom(static_cast<int>(::SendDlgItemMessageW(dialog, IDC_DSD_MODE, CB_GETCURSEL, 0, 0)));
    profile->bit_order = OrderFrom(static_cast<int>(::SendDlgItemMessageW(dialog, IDC_BIT_ORDER, CB_GETCURSEL, 0, 0)));
    profile->silence_ms = silence;
    return true;
}

void ShowProfile(HWND dialog, const DriverProfile& profile) {
    ::SendDlgItemMessageW(dialog, IDC_DSD_MODE, CB_SETCURSEL, static_cast<WPARAM>(ModeIndex(profile.dsd_mode)), 0);
    ::SendDlgItemMessageW(dialog, IDC_BIT_ORDER, CB_SETCURSEL, static_cast<WPARAM>(OrderIndex(profile.bit_order)), 0);
    ::SetDlgItemInt(dialog, IDC_SILENCE, static_cast<UINT>(profile.silence_ms), FALSE);
}

bool StoreCurrentProfile(HWND dialog, DialogState& state) {
    if (state.driver_index < 0 || state.driver_index >= static_cast<int>(state.drivers.size())) {
        return true;
    }
    DriverProfile profile;
    if (!ReadProfile(dialog, &profile)) {
        return false;
    }
    state.profiles[state.drivers[static_cast<std::size_t>(state.driver_index)].clsid] = profile;
    return true;
}

void SelectDriver(HWND dialog, DialogState& state, int index) {
    state.driver_index = index;
    ::SendDlgItemMessageW(dialog, IDC_DRIVER, CB_SETCURSEL, static_cast<WPARAM>(index), 0);
    DriverProfile profile;
    if (index >= 0 && index < static_cast<int>(state.drivers.size())) {
        const std::string& clsid = state.drivers[static_cast<std::size_t>(index)].clsid;
        const auto found = state.profiles.find(clsid);
        if (found != state.profiles.end()) {
            profile = found->second;
        }
    }
    ShowProfile(dialog, profile);
}

void FillDrivers(HWND dialog, DialogState& state, const BridgeConfig& config) {
    state.drivers = mmb::EnumerateAsioDrivers();
    state.profiles = config.drivers;
    bool found = config.active_driver_clsid.empty();
    for (const AsioDriverEntry& driver : state.drivers) {
        if (mmb::EqualsIgnoreCaseAscii(driver.clsid, config.active_driver_clsid)) {
            found = true;
            break;
        }
    }
    if (!found && mmb::IsValidClsid(config.active_driver_clsid)) {
        AsioDriverEntry missing;
        missing.clsid = mmb::NormalizeClsid(config.active_driver_clsid);
        missing.description = "Unavailable driver";
        missing.has_x64 = true;
        state.drivers.push_back(std::move(missing));
    }

    HWND combo = ::GetDlgItem(dialog, IDC_DRIVER);
    ::SendMessageW(combo, CB_RESETCONTENT, 0, 0);
    int selected = 0;
    for (std::size_t index = 0; index < state.drivers.size(); ++index) {
        const AsioDriverEntry& driver = state.drivers[index];
        std::wstring text = mmb::WideFromUtf8(driver.description.empty() ? driver.clsid : driver.description);
        text += driver.PreferredBitness() == 32 ? L" (32-bit)" : L" (64-bit)";
        AddCombo(combo, text.c_str());
        if (mmb::EqualsIgnoreCaseAscii(driver.clsid, config.active_driver_clsid)) {
            selected = static_cast<int>(index);
        }
    }
    if (state.drivers.empty()) {
        state.driver_index = -1;
        ShowProfile(dialog, DriverProfile{});
        return;
    }
    SelectDriver(dialog, state, selected);
}

void FillDevices(HWND dialog, const BridgeConfig& config) {
    std::string error;
    const std::vector<WasapiEndpoint> devices = EnumerateRenderDevices(&error);
    HWND combo = ::GetDlgItem(dialog, IDC_PCM_DEVICE);
    ::SendMessageW(combo, CB_RESETCONTENT, 0, 0);
    AddCombo(combo, L"Windows default device");

    DialogState* state = reinterpret_cast<DialogState*>(::GetWindowLongPtrW(dialog, GWLP_USERDATA));
    state->device_ids.clear();
    state->device_ids.emplace_back();
    bool found = config.wasapi_device_id.empty();
    for (const WasapiEndpoint& device : devices) {
        std::wstring text = mmb::WideFromUtf8(device.name.empty() ? device.id : device.name);
        if (device.is_default) {
            text += L" (Windows default)";
        }
        AddCombo(combo, text.c_str());
        state->device_ids.push_back(device.id);
        if (mmb::EqualsIgnoreCaseAscii(device.id, config.wasapi_device_id)) {
            found = true;
        }
    }
    if (!found) {
        AddCombo(combo, L"Unavailable device (using Windows default)");
        state->device_ids.push_back(config.wasapi_device_id);
    }
    int selected = 0;
    for (std::size_t index = 0; index < state->device_ids.size(); ++index) {
        if (mmb::EqualsIgnoreCaseAscii(state->device_ids[index], config.wasapi_device_id)) {
            selected = static_cast<int>(index);
            break;
        }
    }
    ::SendMessageW(combo, CB_SETCURSEL, static_cast<WPARAM>(selected), 0);
}

std::string SelectedClsid(const DialogState& state) {
    if (state.driver_index < 0 || state.driver_index >= static_cast<int>(state.drivers.size())) {
        return {};
    }
    return state.drivers[static_cast<std::size_t>(state.driver_index)].clsid;
}

void OnInit(HWND dialog, DialogState& state) {
    HWND mode = ::GetDlgItem(dialog, IDC_DSD_MODE);
    AddCombo(mode, L"Auto (Native DSD -> DoP)");
    AddCombo(mode, L"Force DoP");
    HWND order = ::GetDlgItem(dialog, IDC_BIT_ORDER);
    AddCombo(order, L"Auto");
    AddCombo(order, L"LSB1");
    AddCombo(order, L"MSB1");
    HWND wasapi = ::GetDlgItem(dialog, IDC_WASAPI_MODE);
    AddCombo(wasapi, L"Shared");
    AddCombo(wasapi, L"Exclusive");
    HWND level = ::GetDlgItem(dialog, IDC_LOG_LEVEL);
    AddCombo(level, L"Error");
    AddCombo(level, L"Warn");
    AddCombo(level, L"Info");
    AddCombo(level, L"Debug (mirrored to DebugView)");
    AddCombo(level, L"Trace (mirrored to DebugView)");

    const BridgeConfig config = state.bridge->ConfigCopy();
    FillDrivers(dialog, state, config);
    FillDevices(dialog, config);
    ::SendDlgItemMessageW(dialog, IDC_WASAPI_MODE, CB_SETCURSEL, config.wasapi_mode == WasapiMode::Exclusive ? 1u : 0u, 0);
    ::SetDlgItemInt(dialog, IDC_SETTLE, static_cast<UINT>(std::clamp(config.settle_ms, 0, kMaxSettleMs)), FALSE);
    ::SendDlgItemMessageW(dialog, IDC_LOG_LEVEL, CB_SETCURSEL, static_cast<WPARAM>(config.log_level), 0);
    const wchar_t* addon = state.bridge->AddonConnected() ? L"Addon: connected" : L"Addon: not connected (.dsf routing disabled)";
    ::SetDlgItemTextW(dialog, IDC_ADDON, addon);
}

void OnOk(HWND dialog, DialogState& state) {
    if (!StoreCurrentProfile(dialog, state)) {
        return;
    }
    int settle = 0;
    if (!ReadNumber(dialog, IDC_SETTLE, 0, kMaxSettleMs, &settle)) {
        ::MessageBoxW(dialog, L"Settle delay must be a whole number from 0 to 500.", L"ASIO DSD Bridge", MB_OK | MB_ICONWARNING);
        return;
    }
    BridgeConfig config = state.bridge->ConfigCopy();
    config.active_driver_clsid = SelectedClsid(state);
    config.drivers = state.profiles;
    const int device = static_cast<int>(::SendDlgItemMessageW(dialog, IDC_PCM_DEVICE, CB_GETCURSEL, 0, 0));
    if (device >= 0 && device < static_cast<int>(state.device_ids.size())) {
        config.wasapi_device_id = state.device_ids[static_cast<std::size_t>(device)];
    }
    const int wasapi = static_cast<int>(::SendDlgItemMessageW(dialog, IDC_WASAPI_MODE, CB_GETCURSEL, 0, 0));
    config.wasapi_mode = wasapi == 1 ? WasapiMode::Exclusive : WasapiMode::Shared;
    config.settle_ms = settle;
    const int level = static_cast<int>(::SendDlgItemMessageW(dialog, IDC_LOG_LEVEL, CB_GETCURSEL, 0, 0));
    if (level >= static_cast<int>(LogLevel::Error) && level <= static_cast<int>(LogLevel::Trace)) {
        config.log_level = static_cast<LogLevel>(level);
    }
    std::string error;
    if (!state.bridge->SaveSettings(config, &error)) {
        ::MessageBoxW(dialog, mmb::WideFromUtf8(error.empty() ? "The settings could not be saved." : error).c_str(),
                      L"ASIO DSD Bridge", MB_OK | MB_ICONWARNING);
        return;
    }
    ::EndDialog(dialog, 1);
}

INT_PTR CALLBACK DialogProc(HWND dialog, UINT message, WPARAM wparam, LPARAM lparam) {
    auto* state = reinterpret_cast<DialogState*>(::GetWindowLongPtrW(dialog, GWLP_USERDATA));
    switch (message) {
    case WM_INITDIALOG: {
        auto* created = reinterpret_cast<DialogState*>(lparam);
        ::SetWindowLongPtrW(dialog, GWLP_USERDATA, lparam);
        OnInit(dialog, *created);
        return TRUE;
    }
    case WM_COMMAND: {
        const int id = LOWORD(wparam);
        const int code = HIWORD(wparam);
        if (state == nullptr) {
            return FALSE;
        }
        if (id == IDC_DRIVER && code == CBN_SELCHANGE) {
            const int next = static_cast<int>(::SendDlgItemMessageW(dialog, IDC_DRIVER, CB_GETCURSEL, 0, 0));
            const int previous = state->driver_index;
            if (!StoreCurrentProfile(dialog, *state)) {
                ::SendDlgItemMessageW(dialog, IDC_DRIVER, CB_SETCURSEL, static_cast<WPARAM>(previous), 0);
                return TRUE;
            }
            SelectDriver(dialog, *state, next);
            return TRUE;
        }
        if (id == IDC_PROBE) {
            const std::string clsid = SelectedClsid(*state);
            const std::string text = clsid.empty() ? "Select an ASIO driver first." : state->bridge->ProbeDriver(clsid);
            std::wstring wide = mmb::WideFromUtf8(text);
            if (wide.size() > 4000) {
                wide.resize(4000);
            }
            ::MessageBoxW(dialog, wide.c_str(), L"Probe Driver", MB_OK | MB_ICONINFORMATION);
            return TRUE;
        }
        if (id == IDC_PANEL) {
            state->bridge->LaunchControlPanel(SelectedClsid(*state));
            return TRUE;
        }
        if (id == IDC_LOGS) {
            state->bridge->OpenLogsFolder();
            return TRUE;
        }
        if (id == IDOK) {
            OnOk(dialog, *state);
            return TRUE;
        }
        if (id == IDCANCEL) {
            ::EndDialog(dialog, 0);
            return TRUE;
        }
        return FALSE;
    }
    default:
        return FALSE;
    }
}

}  // namespace

void ShowConfigDialog(HWND parent, Bridge& bridge) {
    HMODULE module = ::GetModuleHandleW(L"out_asio_bridge.dll");
    DialogState state;
    state.bridge = &bridge;
    ::DialogBoxParamW(module, MAKEINTRESOURCEW(IDD_CONFIG), parent, DialogProc, reinterpret_cast<LPARAM>(&state));
}

}  // namespace mmb::plugin
