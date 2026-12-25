# Origin and changes

This is an independent Windows C++26 port of [stephane/libmodbus v3.2.0](https://github.com/stephane/libmodbus/tree/a9b025d12289855490b10d77461c99e001abfc0f), revision `a9b025d12289855490b10d77461c99e001abfc0f`. The source archive used for the port had SHA-256 `447a7473509a729ad27eb2c3cc12b5a350c41fd72efd2842791f6cd00c74af7f`.

The original protocol, headers and data routines are copyright Stéphane Raimbault and contributors. See AUTHORS and the copyright notices in the source. This port is distributed under the GNU Lesser General Public License version 2.1 or later. The license text is in COPYING.LESSER.

Changes made on 2026-12-25 and 2026-12-26 include porting all four translation units to C++26, replacing the platform backends with Winsock and Win32 serial I/O, changing socket types to pointer width, adapting frame parsing and timeout recovery, and adding a C++ interface, CMake presets, tests and an example. The version functions identify the upstream base.

The binary package also includes the LLVM license in LICENSE-LLVM.TXT for the linked LLVM runtime components.

The Windows Modbus Simulator, added on 2026-12-26, is a separate application in this project. It uses the port for Modbus TCP and RTU. The simulator source is distributed under the same LGPL-2.1-or-later terms.
