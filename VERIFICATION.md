# Windows verification · 2026-12-26

Built on Windows 11 Pro ARM64 (10.0.26200) under VMware Fusion with CMake 4.5.2, Ninja 1.13.2 and LLVM-MinGW UCRT 20260616 (Clang 22.1.8). Release builds used `-std=c++26`. All four library translation units are C++.

| Prefix under `out/` | Library | Windows execution | CTest | Separate CMake consumer |
| --- | --- | --- | --- | --- |
| `windows-arm64` | `bin/modbus.dll` | ARM64 | 9/9 | Passed |
| `windows-x64` | `bin/modbus.dll` | x64 emulation | 9/9 | Passed |
| `static-arm64` | `lib/modbus.a` | ARM64 | 9/9 | Passed |
| `static-x64` | `lib/modbus.a` | x64 emulation | 9/9 | Passed |

These are nine cases run in four configurations. They cover data conversions, RTU configuration and CRC, IPv4, IPv6, timeout and error handling, proxying, maximum transfers, pipelined requests and recovery after a partial reply.

The separate project loaded the installed target with `find_package(modbus CONFIG REQUIRED)`, built the README server and reader, and exchanged data over loopback. The reader returned `42 0` and the installed CLI returned `Holding register 0 = 42` in each configuration. Both DLLs export all 68 upstream function names, the three version symbols and the Windows listener close function. Socket parameters changed size as described in README.md.

An additional local run of the upstream 3.2.0 client and server tests passed over TCP and TCP-PI against the ARM64 DLL. The test harness used Winsock socket types, a Windows timer and measured 5 ms send intervals in place of POSIX sleep calls. The external-IP timeout probe was omitted. Earlier runs showed scheduling variation around the 7 ms byte timeout. This test provides functional evidence only. It makes no real-time latency guarantee.

No COM port was present in the guest. Physical RS-232/RS-485 transfers, RTS behavior on a device, communication with a PLC and native x64 hardware were not tested.

## Modbus Simulator 1.0.0

The simulator adds a tenth CTest case. The full suite passed on the same Windows 11 ARM64 guest in all four configurations (ARM64 and emulated x64, each with shared and static libraries). The ARM64 library-only build also passed with the simulator, examples and tests disabled.

The server test covers simultaneous TCP clients, all four tables, writes, out-of-range access, an unavailable unit, simulated exceptions and silence, a stalled partial request, restart, the log limit and a missing COM port.

Both portable ZIPs were extracted and tested with `tests/simulator-gui.ps1`. The script drove the native application window and launched the bundled console client. It observed the initial value 42 and a manual change to 768. A separate TCP connection then wrote 0x1234 with FC06. Both the editor and a fresh client read showed 4660. The last offset returned 65535. The tests also exercised input validation, changing data, the busy exception, a two-second timeout, restoring demo values and restarting with unit 17.

These results cover local TCP and GUI behavior. Serial communication with a paired or physical COM port and execution on native x64 hardware remain untested.
