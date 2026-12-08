#pragma once

// The output plugin. One instance lives for the DLL's lifetime. Every Winamp
// entry point is safe to call from the thread MediaMonkey uses for it.
// GetOutputTime and GetWrittenTime do not take the plugin mutex and do not
// touch the pipe or WASAPI.

#include "common/config.hpp"

#include <windows.h>

#include <string>

namespace mmb::plugin {

class Bridge {
public:
    void Init();
    void Quit();

    int Open(int samplerate, int numchannels, int bitspersamp, int bufferlenms, int prebufferms);
    void Close();
    int Write(const char* buf, int len);
    int CanWrite();
    int IsPlaying();
    int Pause(int pause);
    void SetVolume(int volume);
    void SetPan(int pan);
    void Flush(int time_ms);

    int GetOutputTime() const;
    int GetWrittenTime() const;

    void ShowConfig(HWND parent);

    // The configuration dialog. Each call takes the plugin mutex itself.
    bool AddonConnected();
    BridgeConfig ConfigCopy();
    // Saves, applies the log level, and restarts the host when the active
    // driver changes during a .dsf track.
    bool SaveSettings(const BridgeConfig& next, std::string* error);
    // Runs asio-bridge-host --probe and returns its stdout (or an error line).
    // Does not hold the plugin mutex across the wait.
    std::string ProbeDriver(const std::string& clsid);
    void LaunchControlPanel(const std::string& clsid);
    void OpenLogsFolder();

    struct State;

private:
    State& state();
    const State& state() const;
};

// The single plugin instance.
Bridge& Plugin();

}  // namespace mmb::plugin
