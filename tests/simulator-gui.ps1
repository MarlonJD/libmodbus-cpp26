# SPDX-License-Identifier: LGPL-2.1-or-later
# Exercise the shipped GUI and the real client. Requires an unused local TCP port 1502.
param([Parameter(Mandatory)][string]$BinDir)
$ErrorActionPreference = 'Stop'
$BinDir = (Resolve-Path $BinDir).Path

Add-Type -TypeDefinition @'
using System;
using System.Runtime.InteropServices;
using System.Text;

public static class SimulatorGui {
    [DllImport("user32.dll")] static extern IntPtr GetDlgItem(IntPtr window, int id);
    [DllImport("user32.dll", CharSet = CharSet.Unicode)]
    static extern IntPtr SendMessage(IntPtr h, int msg, IntPtr w, IntPtr l);
    [DllImport("user32.dll", CharSet = CharSet.Unicode)]
    static extern IntPtr SendMessage(IntPtr h, int msg, IntPtr w, string l);
    [DllImport("user32.dll", CharSet = CharSet.Unicode)]
    static extern IntPtr SendMessage(IntPtr h, int msg, IntPtr w, StringBuilder l);

    public static string Text(IntPtr window, int id) {
        var text = new StringBuilder(512);
        SendMessage(GetDlgItem(window,id), 13, (IntPtr)512, text);
        return text.ToString();
    }
    public static void Edit(IntPtr window, int id, string text) {
        SendMessage(GetDlgItem(window,id), 12, IntPtr.Zero, text);
    }
    public static void Click(IntPtr window, int id) {
        SendMessage(GetDlgItem(window,id), 245, IntPtr.Zero, IntPtr.Zero);
    }
    public static int FirstRow(IntPtr window) {
        return (int)SendMessage(GetDlgItem(window,124), 0x18e, IntPtr.Zero, IntPtr.Zero);
    }
}
'@

function Wait-Control([int]$Id, [string]$Expected) {
    $limit = [DateTime]::UtcNow.AddSeconds(9)
    do {
        if ($app.HasExited) { throw "Window closed early ($($app.ExitCode))" }
        $actual = [SimulatorGui]::Text($window, $Id)
        if ($actual -eq $Expected) { return }
        Start-Sleep -Milliseconds 80
    } while ([DateTime]::UtcNow -lt $limit)
    throw "Expected '$Expected' for control $Id. Found '$actual'."
}

function Test-Read([string]$Expected) {
    [SimulatorGui]::Click($window, 143)
    Wait-Control 143 'Run client'
    Wait-Control 144 $Expected
    Write-Output $Expected
}

$app = Start-Process (Join-Path $BinDir 'modbus-simulator.exe') -WorkingDirectory $BinDir -PassThru
try {
    if (!$app.WaitForInputIdle(10000)) { throw 'Window not ready' }
    $app.Refresh()
    $window = $app.MainWindowHandle
    if ($window -eq [IntPtr]::Zero) { throw 'No main window' }
    Wait-Control 100 'Stop server'
    if ([SimulatorGui]::FirstRow($window) -ne 0) { throw 'First register hidden' }
    Test-Read 'Holding register 0 = 42'
    [SimulatorGui]::Edit($window, 126, '768')
    [SimulatorGui]::Click($window, 127)
    Test-Read 'Holding register 0 = 768'
    $cli = & (Join-Path $BinDir 'modbus-read.exe') tcp 127.0.0.1 1502 1 0
    if ($LASTEXITCODE -ne 0 -or $cli -ne 'Holding register 0 = 768') { throw "Unexpected read $cli" }

    # Independent FC06 request writes 0x1234. The GUI must reflect the client write.
    $client = [Net.Sockets.TcpClient]::new('127.0.0.1', 1502)
    try {
        $client.ReceiveTimeout = 2000
        $stream = $client.GetStream()
        [byte[]]$frame = 0,1,0,0,0,6,1,6,0,0,18,52
        $stream.Write($frame, 0, $frame.Length)
        foreach ($byte in $frame) {
            if ($stream.ReadByte() -ne $byte) { throw 'FC06 echo mismatch' }
        }
        Wait-Control 126 '4660'
        Test-Read 'Holding register 0 = 4660'
    } finally {
        $client.Dispose()
    }

    [SimulatorGui]::Edit($window, 125, '4095')
    [SimulatorGui]::Edit($window, 126, '65535')
    [SimulatorGui]::Click($window, 127)
    Test-Read 'Holding register 4095 = 65535'
    [SimulatorGui]::Click($window, 107)
    Test-Read 'Slave device or server is busy'
    [SimulatorGui]::Click($window, 108)
    Test-Read 'timed out'
    [SimulatorGui]::Click($window, 106)
    [SimulatorGui]::Click($window, 129)
    Test-Read 'Holding register 0 = 42'
    [SimulatorGui]::Click($window, 121)
    Wait-Control 126 '235'
    [SimulatorGui]::Click($window, 122)
    Wait-Control 126 '1'
    [SimulatorGui]::Edit($window, 126, '2')
    [SimulatorGui]::Click($window, 127)
    Wait-Control 144 'Use an offset from 0 to 4095 and a value of 0 or 1.'
    [SimulatorGui]::Click($window, 123)
    Wait-Control 126 '1'
    [SimulatorGui]::Click($window, 128)
    Wait-Control 126 '0'
    [SimulatorGui]::Click($window, 129)
    [SimulatorGui]::Click($window, 120)
    [SimulatorGui]::Click($window, 100)
    Wait-Control 100 'Start server'
    [SimulatorGui]::Edit($window, 105, '17')
    [SimulatorGui]::Click($window, 100)
    Wait-Control 100 'Stop server'
    Test-Read 'Holding register 0 = 42'
} finally {
    if (!$app.HasExited) {
        $null = $app.CloseMainWindow()
        if (!$app.WaitForExit(8000)) {
            $app.Kill()
            throw 'Window failed to close'
        }
    }
}
if ($app.ExitCode -ne 0) { throw "GUI exited with $($app.ExitCode)" }
