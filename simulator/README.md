# Modbus Simulator for Windows

Use this portable server to test a Modbus client without a PLC. The simulator and the console client are separate processes. Both use the Windows C++26 port of libmodbus 3.2.0.

## First read

1. Extract the ZIP for your processor. Keep `modbus-simulator.exe`, `modbus-read.exe` and `modbus.dll` together.
2. Open `modbus-simulator.exe`. It starts a TCP server on `127.0.0.1:1502` for unit 1. If that port is occupied, choose a free port and click **Start server**.
3. Click **Run client**. The output should read `Holding register 0 = 42`. The traffic log shows an FC03 request.
4. Type `768` in **Value** and click **Set value**. Click **Run client** again to read the new value.

You can run the same client from PowerShell in the extracted folder.

```powershell
.\modbus-read.exe tcp 127.0.0.1 1502 1 0
```

**Copy command** copies the current connection and holding register offset. The example client only reads holding registers. On other tabs it reads holding register 0. Use your own client or the library API to exercise the other function codes.

## Data map

Each table has 4,096 entries. Use a zero-based offset in client calls. For example, holding register 40001 corresponds to offset 0. Select a row or type the offset. Values are unsigned decimal integers. The simulator can edit all four tables, including the two that are read-only for clients.

| Table | First reference | Client functions (decimal) | Values |
| --- | --- | --- | --- |
| Holding registers | 40001 | 03, 06, 16, 22, 23 | 0–65535 |
| Input registers | 30001 | 04 | 0–65535 |
| Coils | 00001 | 01, 05, 15 | 0 or 1 |
| Discrete inputs | 10001 | 02 | 0 or 1 |

**Animate** increments holding register 0 once per second, wrapping to 0 after 65535. It also toggles discrete input 0. **Reset values** turns animation off and restores all four demo tables. The data map survives server restarts in the same window. Closing the application discards changes.

## Connection and error tests

- Click **Stop server** before changing the protocol, bind address, port or unit. TCP accepts up to 16 concurrent clients on one shared map. A different TCP unit returns exception 0x0B. An unmapped address such as 4096 returns 0x02.
- Keep the default loopback address for local testing. Binding another interface exposes writable simulation data to clients that can reach it. Use only an isolated test network.
- **Busy** returns exception 0x06. **No reply** discards requests so the bundled client times out after two seconds. Neither mode applies incoming writes. Choose **Normal** to resume.
- The newest traffic appears first. **Clear** resets the counters and the 200-entry history.
- For RTU, select one end of a physical or virtual serial pair and set its baud rate and unit. The framing is 8N1. Run the client on the other end at the same speed. **Run client** is disabled for RTU because the server owns its COM port.

For a pair connecting COM3 and COM4, start the server on COM3 at 9600 baud with unit 1. Then run the following command.

```powershell
.\modbus-read.exe rtu COM4 9600 1 0
```

## Source and license

[Source repository](https://github.com/MarlonJD/libmodbus-cpp26) · [Simulator 1.0.0 source](https://github.com/MarlonJD/libmodbus-cpp26/tree/simulator-v1.0.0)

Distributed under LGPL-2.1-or-later. See COPYING.LESSER, NOTICE.md, AUTHORS and LICENSE-LLVM.TXT.
