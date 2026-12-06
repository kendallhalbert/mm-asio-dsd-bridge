@{
    # Field kit contents (docs/asio_dop_spec.md section 9). make_field_kit.ps1
    # fails when a listed file is missing; it never skips one.
    #
    # Source paths are relative to the repository root, except that
    # {x86-release} and {x64-release} stand for the build directory of that
    # preset. Destination paths are relative to the root of the zip and use
    # forward slashes.
    #
    # Later sprints extend these lists (plug-in, addon, field scripts).

    ZipName  = 'mm-asio-dsd-bridge-field-kit.zip'

    # Addon packages: an .mmip is a zip with the addon files at its root.
    Packages = @(
        @{
            Destination = 'probe/mmProbe.mmip'
            SourceDir   = 'tools/mm_probe/mmProbe'
            Files       = @('info.json', 'init.js')
        }
    )

    # Files copied as they are. Machine is checked against the PE header:
    # everything MediaMonkey loads must be x86, and each host must match its name.
    Files    = @(
        @{ Source = '{x86-release}/out_mm_probe.dll'; Destination = 'probe/out_mm_probe.dll'; Machine = 'x86' }
        @{ Source = 'tools/mm_probe/merge_probe_logs.ps1'; Destination = 'probe/merge_probe_logs.ps1' }
        @{ Source = 'tools/mm_probe/README.md'; Destination = 'probe/README.md' }
        @{ Source = '{x64-release}/asio-bridge-host64.exe'; Destination = 'host/asio-bridge-host64.exe'; Machine = 'x64' }
        @{ Source = '{x86-release}/asio-bridge-host32.exe'; Destination = 'host/asio-bridge-host32.exe'; Machine = 'x86' }
        @{ Source = 'tools/field_kit/host_README.md'; Destination = 'host/README.md' }
    )
}
