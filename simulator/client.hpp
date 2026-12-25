// SPDX-License-Identifier: LGPL-2.1-or-later
#pragma once

#include <string>
#include <windows.h>

namespace simulator
{
struct client_result {
    bool ok;
    std::wstring text;
};

// Keep the console client independent of the simulator's in-memory mapping.
// Pass arguments directly to the executable next to us, never through a shell.
inline client_result run_client(std::wstring command)
{
    wchar_t path[32768];
    DWORD size = GetModuleFileNameW(nullptr, path, std::size(path));
    if (!size || size == std::size(path))
        return {false, L"Cannot locate the application folder."};
    std::wstring executable(path, size);
    executable.resize(executable.find_last_of(L'\\') + 1);
    executable += L"modbus-read.exe";

    SECURITY_ATTRIBUTES security{sizeof(security), nullptr, TRUE};
    HANDLE output, writer;
    if (!CreatePipe(&output, &writer, &security, 0))
        return {false, L"Cannot capture client output."};
    SetHandleInformation(output, HANDLE_FLAG_INHERIT, 0);
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    startup.dwFlags = STARTF_USESTDHANDLES;
    startup.hStdOutput = startup.hStdError = writer;
    PROCESS_INFORMATION process{};
    BOOL launched = CreateProcessW(executable.c_str(),
                                   command.data(),
                                   nullptr,
                                   nullptr,
                                   TRUE,
                                   CREATE_NO_WINDOW,
                                   nullptr,
                                   nullptr,
                                   &startup,
                                   &process);
    CloseHandle(writer);
    if (!launched) {
        CloseHandle(output);
        return {false, L"Place modbus-read.exe next to modbus-simulator.exe."};
    }
    CloseHandle(process.hThread);
    const bool finished = WaitForSingleObject(process.hProcess, 6000) == WAIT_OBJECT_0;
    DWORD exit_code = 1;
    if (finished)
        GetExitCodeProcess(process.hProcess, &exit_code);
    else
        TerminateProcess(process.hProcess, 1);
    CloseHandle(process.hProcess);

    // modbus-read prints exactly one short line.
    char bytes[512];
    DWORD length = 0;
    if (finished)
        ReadFile(output, bytes, sizeof(bytes), &length, nullptr);
    CloseHandle(output);
    if (!length)
        return {false,
                finished ? L"The client exited with no output." : L"Client timed out."};
    std::wstring result(bytes, bytes + length);
    result.erase(result.find_last_not_of(L"\r\n") + 1);
    return {exit_code == 0, std::move(result)};
}
} // namespace simulator
