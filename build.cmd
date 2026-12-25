@echo off
setlocal
cd /d "%~dp0"
if exist ".tools\bin\cmake.exe" set "PATH=%CD%\.tools\bin;%PATH%"
set "preset=%~1"
if not defined preset set "preset=windows-x64"
cmake --preset "%preset%" || exit /b 1
cmake --build --preset "%preset%" || exit /b 1
ctest --preset "%preset%" --no-tests=error || exit /b 1
