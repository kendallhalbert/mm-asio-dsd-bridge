# Development-machine results

Output of the Sprint 1 dev gate on the development computer, whose only ASIO
driver is ASIO4ALL v2 (`{232685C6-6548-49D8-846D-4141A3EF7560}`, registered in
both bitnesses). These are **not** field results: ASIO4ALL has no native DSD
mode, and there is no USB DAC on this machine.

| File | Command |
| :--- | :--- |
| `list-drivers-host64.json` | `asio-bridge-host64.exe --list-drivers` |
| `list-drivers-host32.json` | `asio-bridge-host32.exe --list-drivers` |
| `probe-asio4all-host64.json` | `asio-bridge-host64.exe --probe {232685C6-6548-49D8-846D-4141A3EF7560}` |
| `probe-asio4all-host32.json` | `asio-bridge-host32.exe --probe {232685C6-6548-49D8-846D-4141A3EF7560}` |

All four exited with code 0. The probes report `native_dsd.supported: false`
and DoP accepted at the DSD64 carrier rate (176.4 kHz) only. No stream was
started and no buffers were created.

Results from the test computer's iFi DAC are in `docs/field_results/sprint1_host_probe.md`.
