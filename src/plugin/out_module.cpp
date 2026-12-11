#include "plugin/bridge.hpp"

#include "common/winamp_out.hpp"

namespace {

char g_description[] = "ASIO DSD Bridge (Direct DSF / WASAPI PCM)";

void __cdecl Config(HWND parent) {
    mmb::plugin::Plugin().ShowConfig(parent);
}

void __cdecl About(HWND parent) {
    ::MessageBoxW(
        parent,
        L"ASIO DSD Bridge\n"
        L"Direct DSF over ASIO, WASAPI for everything else.\n\n"
        L"Copyright (c) 2026 Ken Halbert. Released under the MIT License.\n\n"
        L"This is an independent project. MediaMonkey is a trademark of Ventis Media Inc. "
        L"ASIO is a trademark of Steinberg Media Technologies GmbH.\n\n"
        L"The software is provided as is, without warranty. It passes DSD bits through without "
        L"volume scaling. A DAC's native-DSD indication depends on that DAC and its driver.",
        L"ASIO DSD Bridge", MB_OK | MB_ICONINFORMATION);
}

void __cdecl Init() {
    mmb::plugin::Plugin().Init();
}

void __cdecl Quit() {
    mmb::plugin::Plugin().Quit();
}

int __cdecl Open(int samplerate, int numchannels, int bitspersamp, int bufferlenms, int prebufferms) {
    return mmb::plugin::Plugin().Open(samplerate, numchannels, bitspersamp, bufferlenms, prebufferms);
}

void __cdecl Close() {
    mmb::plugin::Plugin().Close();
}

int __cdecl Write(char* buf, int len) {
    return mmb::plugin::Plugin().Write(buf, len);
}

int __cdecl CanWrite() {
    return mmb::plugin::Plugin().CanWrite();
}

int __cdecl IsPlaying() {
    return mmb::plugin::Plugin().IsPlaying();
}

int __cdecl Pause(int pause) {
    return mmb::plugin::Plugin().Pause(pause);
}

void __cdecl SetVolume(int volume) {
    mmb::plugin::Plugin().SetVolume(volume);
}

void __cdecl SetPan(int pan) {
    mmb::plugin::Plugin().SetPan(pan);
}

void __cdecl Flush(int time_ms) {
    mmb::plugin::Plugin().Flush(time_ms);
}

int __cdecl GetOutputTime() {
    return mmb::plugin::Plugin().GetOutputTime();
}

int __cdecl GetWrittenTime() {
    return mmb::plugin::Plugin().GetWrittenTime();
}

Out_Module g_module = {
    OUT_VER,
    g_description,
    65536,
    nullptr,
    nullptr,
    Config,
    About,
    Init,
    Quit,
    Open,
    Close,
    Write,
    CanWrite,
    IsPlaying,
    Pause,
    SetVolume,
    SetPan,
    Flush,
    GetOutputTime,
    GetWrittenTime,
};

}  // namespace

extern "C" Out_Module* __cdecl winampGetOutModule() {
    return &g_module;
}
