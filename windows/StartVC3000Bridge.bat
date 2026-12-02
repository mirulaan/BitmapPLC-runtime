@echo off
REM HIK VC3000 <-> Modbus TCP Bridge Launcher (Native MSYS2 Executable)

setlocal EnableDelayedExpansion

set "SCRIPT_DIR=%~dp0"
set "SCRIPT_DIR=%SCRIPT_DIR:~0,-1%"
set "BRIDGE_DIR=%SCRIPT_DIR%\vc3000-bridge"
set "BRIDGE_EXE=%BRIDGE_DIR%\vc3000-modbus-bridge.exe"

if not exist "%BRIDGE_EXE%" (
    echo ERROR: vc3000-modbus-bridge.exe not found at %BRIDGE_EXE%
    pause
    exit /b 1
)

REM Ensure MSYS2 runtime (msys-2.0.dll) and VC3000 DLLs are on PATH
set "PATH=%SCRIPT_DIR%\msys64\usr\bin;%BRIDGE_DIR%\resources\bin\win32\x64\vc3000;%PATH%"

echo Starting HIK VC3000 Modbus TCP Bridge (127.0.0.1:5020)...
"%BRIDGE_EXE%" %*

if %ERRORLEVEL% neq 0 (
    echo.
    echo ERROR: VC3000 Modbus TCP Bridge exited with error code %ERRORLEVEL%
    pause
)

endlocal
