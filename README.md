# libmodbus for Windows · C++26

A Windows port of [libmodbus 3.2.0](https://github.com/stephane/libmodbus/tree/v3.2.0). The protocol, data conversions, Winsock transport and serial transport compile as C++26. The project builds without downloading dependencies.

Use `<modbus/modbus.hpp>` for the move-only C++ interface and `<modbus/modbus.h>` for the low-level functions. Both use the same library.

## Try the Windows simulator

[Download x64](https://github.com/MarlonJD/libmodbus-cpp26/releases/download/simulator-v1.0.0/modbus-simulator-windows-x64.zip) · [Download ARM64](https://github.com/MarlonJD/libmodbus-cpp26/releases/download/simulator-v1.0.0/modbus-simulator-windows-arm64.zip) · [Release and checksums](https://github.com/MarlonJD/libmodbus-cpp26/releases/tag/simulator-v1.0.0)

Extract the ZIP, open `modbus-simulator.exe` and click **Run client**. The bundled `modbus-read.exe` connects over TCP to `127.0.0.1:1502`, unit 1, and reads `Holding register 0 = 42`. Change **Value**, click **Set value** and run the client again. Use **Busy** or **No reply** to test errors and timeouts.

![Windows simulator reading a holding register after another client wrote 0x1234](simulator/preview.png)

See the [simulator guide](simulator/README.md) for the four data tables, automatic updates, addressing, TCP and serial RTU setup.

## Windows library binaries

[Download the Windows x64 and ARM64 package](https://github.com/MarlonJD/libmodbus-cpp26/raw/refs/heads/main/dist/libmodbus-cpp26-windows-3.2.0.zip) ([SHA-256](SHA256SUMS.txt)). The ZIP contains the source, headers, shared and static libraries, example programs and CMake packages. Its own checksum file covers the extracted files.

Use `out/windows-x64` or `out/windows-arm64` for the DLL build and `out/static-x64` or `out/static-arm64` for the static build. See [Windows test results](VERIFICATION.md) for the tested configurations and hardware limitations.

## Build on Windows

Put CMake 3.25 or newer, Ninja and the UCRT distribution of [LLVM-MinGW](https://github.com/mstorsjo/llvm-mingw/releases) on PATH. The tested Windows tools were CMake 4.5.2, Ninja 1.13.2 and LLVM-MinGW 20260616 with Clang 22.1.8. Use an LLVM-MinGW distribution that includes the target-specific Clang drivers and libc++ with C++26 `std::span::at`.

Run from the source directory.

```powershell
cmake --preset windows-x64
cmake --build --preset windows-x64
ctest --preset windows-x64
cmake --install build/windows-x64 --prefix out/windows-x64
```

Use `windows-arm64` throughout for ARM64. Each preset selects Ninja, the LLVM-MinGW toolchain, Release mode and a separate build directory. The compiler uses `-std=c++26`. Only run the tests where the target executable can run.

For a single command, run `.\build.cmd windows-x64` or `.\build.cmd windows-arm64`. It configures, builds and tests. It uses a project-local `.tools\bin` when present. Tool binaries are excluded from the source archive.

Top-level builds include `modbus-simulator.exe` and its command-line client. Set `-DMODBUS_BUILD_SIMULATOR=OFF` to omit the GUI. Both application targets default to off when the library is a subdirectory.

To exercise the GUI and the real client after building, leave TCP port 1502 free and run the following command.

```powershell
.\tests\simulator-gui.ps1 -BinDir .\build\windows-x64
```

On Windows 11 ARM64 with x64 emulation, `.\simulator\package.ps1` builds and tests both shared presets, creates portable ZIPs in `out\simulator`, tests the extracted applications and writes their SHA-256 checksums.

For a static library, use a separate build directory.

```powershell
cmake --preset windows-x64 -B build/static-x64 -DBUILD_SHARED_LIBS=OFF
cmake --build build/static-x64
ctest --test-dir build/static-x64 --output-on-failure
cmake --install build/static-x64 --prefix out/static-x64
```

## Use the installed library

Each shared build has an independent installation prefix. It contains `bin/modbus.dll`, `lib/libmodbus.dll.a`, `include/modbus`, the CMake package and the example program. The DLL uses the Windows UCRT. Its LLVM C++ runtime is linked statically.

In a separate CMake project, set `CMAKE_PREFIX_PATH` to the installed prefix for your target. Use the matching LLVM-MinGW compiler.

```cmake
cmake_minimum_required(VERSION 3.25)
project(reader LANGUAGES CXX)
find_package(modbus CONFIG REQUIRED)
add_executable(reader main.cpp)
target_link_libraries(reader PRIVATE modbus::modbus)
target_link_options(reader PRIVATE -static)
add_custom_command(TARGET reader POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "$<TARGET_FILE:modbus::modbus>" "$<TARGET_FILE_DIR:reader>")
```

The reader links the LLVM runtime statically to keep the executable independent of the host architecture’s libc++ and libunwind DLLs. The imported target still links the Modbus DLL via its import library. For an installed static build, point CMake at the static prefix and omit the DLL copy command.

For a source build inside another project use `add_subdirectory(libmodbus-cpp26)` and link `modbus::modbus`. The imported target sets the DLL import definition for shared builds. If linking a DLL manually, define `MODBUS_DLL` and link its import library.

## Read two holding registers

```cpp
#include <modbus/modbus.hpp>
#include <array>
#include <cstdio>

int main()
{
    try {
        auto device = modbus::context::tcp("127.0.0.1", 1502);
        device.set_unit(1);
        device.set_response_timeout(std::chrono::seconds(2));
        device.connect();
        std::array<uint16_t, 2> words{};
        device.read_holding_registers(0, words);
        std::printf("%u %u\n", unsigned(words[0]), unsigned(words[1]));
    } catch (const modbus::error &e) {
        std::fprintf(stderr, "%d %s\n", e.code(), e.what());
        return 1;
    }
}
```

Addresses are zero-based protocol addresses. For a device whose first holding register is labeled 40001, start at 0. The span length determines the number of registers or coils to transfer. A coil occupies one byte in the caller's buffer.

Use `modbus::context::tcp_pi("::1", "1502")` for IPv6 or a host name. For serial RTU use `modbus::context::rtu("COM12", 19200, 1, 'E', 8, 1)`. This factory takes the unit ID after the baud rate. The library adds the Windows device prefix for COM ports including COM10 and above. Configure framing, direction and timing to match the device and adapter. The RS485 mode asks the driver to toggle RTS. Explicit manual RTS settings take precedence. Windows scheduling and USB drivers can affect short delays.

The included command-line reader performs one holding-register read. It requires a listening server or a connected device. Its RTU settings are 8N1.

```powershell
.\build\windows-x64\modbus-read.exe tcp 127.0.0.1 1502 1 0
.\build\windows-x64\modbus-read.exe rtu COM12 19200 1 0
```

## Serve one request

```cpp
#include <modbus/modbus.hpp>

int main()
{
    auto server = modbus::context::tcp("127.0.0.1", 1502);
    modbus::mapping tables({.holding_registers = 16});
    tables.holding_registers().at(0) = 42;
    auto listener = server.listen();
    server.accept(listener);
    server.reply_once(tables);
}
```

Keep the server context alive until the listener is destroyed. The C++ interface manages the active connection, listener and register tables. Use one context per active session and serialize operations on that context. The API is synchronous. Errors throw `modbus::error` with a numeric code and a message. The low-level functions expose errors through `errno`.

## Low-level integration

- Use `native_handle()` to call the additional low-level functions, including raw requests, exceptions, offset mappings and `modbus_proxy`. The returned pointer is borrowed.
- Use `modbus_socket_t` and `MODBUS_INVALID_SOCKET` for sockets. The listen, accept, set and get socket functions use pointer-sized handles. Recompile code that previously used `int`. The port does not promise binary compatibility with upstream DLLs.
- A low-level listener belongs to its caller. Close it with `modbus_tcp_close_socket`. When managing multiple sockets manually, retain and close any socket you replace using `modbus_set_socket` or accept. `modbus_free` closes the currently attached connection.
- A zero byte timeout applies the response deadline to the whole message. A nonzero byte timeout applies after the first byte. Link recovery is opt-in. It may retry sends indefinitely, so consider whether repeating a write is appropriate for the connected device.

## Tests and scope

CTest covers word order, bit packing, RTU frame checksums and configuration, IPv4 and IPv6 loopback, error responses, maximum transfers, two queued requests, delayed-frame recovery and a TCP proxy. The tests use ephemeral loopback ports. The RTU test uses a missing port to check error handling. It does not verify a physical serial line or adapter.

See [NOTICE.md](NOTICE.md) for provenance and [COPYING.LESSER](COPYING.LESSER) for the license.
