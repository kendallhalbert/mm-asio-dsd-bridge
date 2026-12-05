#pragma once

// Winamp output plugin ABI (OUT.H), as loaded by 32-bit MediaMonkey.
// A plugin DLL exports `Out_Module* winampGetOutModule(void)` undecorated.

#include <windows.h>

#include <cstddef>
#include <cstdint>

inline constexpr int OUT_VER = 0x10;

struct Out_Module {
    int version;        // OUT_VER
    char* description;  // shown in MediaMonkey's output plug-in list
    intptr_t id;        // module id; third-party plugins use a value >= 65536

    HWND hMainWindow;        // filled in by the player
    HINSTANCE hDllInstance;  // filled in by the player

    void(__cdecl* Config)(HWND hwndParent);
    void(__cdecl* About)(HWND hwndParent);

    void(__cdecl* Init)();  // called when loaded
    void(__cdecl* Quit)();  // called when unloaded

    // Returns the maximum latency in ms, or a negative value on failure.
    int(__cdecl* Open)(int samplerate, int numchannels, int bitspersamp, int bufferlenms, int prebufferms);
    void(__cdecl* Close)();

    // Returns 0 when `len` bytes were accepted, 1 when they cannot be written yet.
    int(__cdecl* Write)(char* buf, int len);
    // Bytes that can be written right now.
    int(__cdecl* CanWrite)();
    // Non-zero while written data is still waiting to be played.
    int(__cdecl* IsPlaying)();
    // Returns the previous pause state.
    int(__cdecl* Pause)(int pause);

    void(__cdecl* SetVolume)(int volume);  // 0..255
    void(__cdecl* SetPan)(int pan);        // -128..128

    // Drops buffered audio and restarts output at time t (ms). Used for seeking.
    void(__cdecl* Flush)(int t);

    int(__cdecl* GetOutputTime)();   // played time in ms
    int(__cdecl* GetWrittenTime)();  // written time in ms
};

using WinampGetOutModuleFn = Out_Module*(__cdecl*)();

#if defined(_M_IX86)
static_assert(sizeof(Out_Module) == 80, "Out_Module must match the 32-bit Winamp layout");
static_assert(offsetof(Out_Module, Config) == 20);
static_assert(offsetof(Out_Module, Open) == 36);
static_assert(offsetof(Out_Module, GetWrittenTime) == 76);
#endif
