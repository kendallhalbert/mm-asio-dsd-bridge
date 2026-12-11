# mm-asio-dsd-bridge

A 32-bit MediaMonkey output plug-in that plays `.dsf` over ASIO without scaling the DSD bits. FLAC, WAV, MP3, and every other format stay on WASAPI.

Version 1.0.1. [Download mm-asio-dsd-bridge.msi](https://github.com/kendallhalbert/mm-asio-dsd-bridge/releases/latest/download/mm-asio-dsd-bridge.msi) for 64-bit Windows with 32-bit MediaMonkey 5 or 2024. The [1.0.1 release](https://github.com/kendallhalbert/mm-asio-dsd-bridge/releases/tag/v1.0.1) is the setup package.

## What you get

MediaMonkey’s own DSD plug-in still scans the library and reads tags. This output plug-in discards the PCM that plug-in produces for a `.dsf` file and plays the DSD bits from the file, clocked by the DAC. Native ASIO DSD is used when the driver offers it. Otherwise the same bits go out as DoP. PCM tracks never open the ASIO driver.

The toolbar addon tells the plug-in which track is about to play, so a PCM track and a DSD track can follow each other on the same DAC. The ASIO driver is loaded in a separate process, not inside MediaMonkey.

![ASIO DSD Bridge selected in MediaMonkey’s output plug-ins](docs/images/output-plugin.png)

![MediaMonkey installing the ASIO DSD Bridge addon](docs/images/addon-install.png)

![Driver, DSD transport, and PCM device](docs/images/config.png)

## Install

Download [mm-asio-dsd-bridge.msi](https://github.com/kendallhalbert/mm-asio-dsd-bridge/releases/latest/download/mm-asio-dsd-bridge.msi) and run it. Setup looks for MediaMonkey 5 or 2024, stops the MediaMonkey service while it copies files, and starts that service again when it finishes. The last page opens MediaMonkey so the addon can be installed.

1. In Options → Player → Audio Output, choose **ASIO DSD Bridge (Direct DSF / WASAPI PCM)**.
2. Open Configure. Choose the ASIO driver, leave DSD transport on Auto unless the DAC needs DoP, and choose the WASAPI device used for PCM.
3. Play a `.dsf` file. The DAC should show DSD. Play a FLAC or WAV file and the same output returns to PCM.

Program files are in `C:\Program Files\mm-asio-dsd-bridge`. The output plug-in is in MediaMonkey’s `Plugins` folder. Per-DAC settings are in `C:\ProgramData\mm-asio-dsd-bridge\asio-bridge.json`. Uninstall leaves that file in place.

## Build

The source build targets Windows with MSVC, CMake 3.24 or newer, Ninja, and vcpkg in manifest mode. Set `VCPKG_ROOT` if Visual Studio’s bundled vcpkg is not the one you want. The output plug-in is 32-bit because MediaMonkey 2024 is 32-bit. The ASIO host is built for both 64-bit and 32-bit drivers.

```text
cmake --preset x86-release
cmake --build --preset x86-release
ctest --preset x86-release --output-on-failure
cmake --preset x64-release
cmake --build --preset x64-release
ctest --preset x64-release --output-on-failure
```

`x86-debug` and `x64-debug` are the matching debug presets. The plug-in is `out\build\x86-release\out_asio_bridge.dll`. The hosts are `asio-bridge-host64.exe` and `asio-bridge-host32.exe`.

Building the setup package also requires the .NET SDK. From the x64 preset:

```text
cmake --build --preset x64-release --target mm_installer
```

The 1.0.1 package is `out\build\x64-release\installer\upgrade\mm-asio-dsd-bridge.msi`.

## Repository layout

| Path | Contents |
| :--- | :--- |
| `src/plugin` | 32-bit Winamp output plug-in |
| `src/host` | Out-of-process ASIO host |
| `addon` | MediaMonkey toolbar addon |
| `installer` | WiX setup and the custom action |
| `docs` | DSF, DoP, and MediaMonkey behavior notes |
| `tests` | Catch2 tests |

## License

mm-asio-dsd-bridge is released under the [MIT License](LICENSE).

Copyright (c) 2026 Ken Halbert.

## Disclaimers

mm-asio-dsd-bridge is an independent project.

MediaMonkey is a trademark of Ventis Media Inc. ASIO is a trademark of Steinberg Media Technologies GmbH. Windows is a trademark of Microsoft Corporation.

The software passes the DSD bits from a `.dsf` file through without volume scaling. A DAC's native-DSD indication depends on that DAC and its driver. You are responsible for your equipment and your listening level. MediaMonkey's `f_dsd.dll` is left in place.
