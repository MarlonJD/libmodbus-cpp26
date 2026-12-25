# SPDX-License-Identifier: LGPL-2.1-or-later
# Build both portable archives on Windows 11 ARM64 with x64 emulation.
$ErrorActionPreference = 'Stop'
Push-Location (Split-Path $PSScriptRoot -Parent)
try {
    $out = New-Item -ItemType Directory -Force -Path 'out\simulator'
    $checksums = foreach ($arch in 'arm64', 'x64') {
        $preset = "windows-$arch"
        & .\build.cmd $preset | Out-Host
        if ($LASTEXITCODE -ne 0) { throw "Build or CTest failed for $preset" }
        $file = "modbus-simulator-$preset.zip"
        $archive = Join-Path $out.FullName $file
        $files = @(
            "build\$preset\modbus-simulator.exe", "build\$preset\modbus-read.exe",
            "build\$preset\modbus.dll", 'simulator\README.md', 'COPYING.LESSER',
            'LICENSE-LLVM.TXT', 'NOTICE.md', 'AUTHORS'
        )
        Compress-Archive -LiteralPath $files -DestinationPath $archive -Force
        $unpacked = Join-Path $out.FullName $preset
        Expand-Archive -LiteralPath $archive -DestinationPath $unpacked -Force
        powershell.exe -NoProfile -ExecutionPolicy Bypass -File .\tests\simulator-gui.ps1 -BinDir $unpacked | Out-Host
        if ($LASTEXITCODE -ne 0) { throw "GUI test failed for $preset" }
        (Get-FileHash $archive -Algorithm SHA256).Hash.ToLowerInvariant() + "  $file"
    }
    # Use LF so shasum can read the manifest on non-Windows hosts as well.
    $manifest = Join-Path $out.FullName 'SHA256SUMS.txt'
    [IO.File]::WriteAllText($manifest, ($checksums -join "`n") + "`n", [Text.Encoding]::ASCII)
} finally {
    Pop-Location
}
