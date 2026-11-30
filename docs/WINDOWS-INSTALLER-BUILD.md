# Building the Windows Installer (`.exe`) Locally

This guide documents the exact steps to build `OpenPLC_Runtime_<version>_Setup.exe` locally on Windows x64, including the native HIK VC3000 I/O plugin and native TCP support.

## 1. Prerequisites

Install MSYS2 and Inno Setup 6 via `winget`:

```powershell
winget install --id MSYS2.MSYS2 -e --accept-package-agreements --accept-source-agreements --silent
winget install --id JRSoftware.InnoSetup -e --accept-package-agreements --accept-source-agreements --silent
```

Install the required MSYS2 build packages:

```powershell
C:\msys64\usr\bin\bash.exe -lc "pacman -Sy --noconfirm && pacman -S --noconfirm --needed base-devel gcc make cmake pkg-config python python-pip python-setuptools git sqlite3"
```

## 2. Build OpenPLC Runtime Natively in MSYS2

Run `./install.sh --native` inside MSYS2 from the repository root (if MSYS2 updates core `bash`/`pacman` packages on the first run and exits, re-run the same command once):

```powershell
C:\msys64\usr\bin\bash.exe -lc "cd /d/Acer-File/Training/VibeCode/BitmapPLC-runtime && ./install.sh --native"
```

Verify the compiled artifacts:
- `build/plc_main.exe`
- `build/etherdog.exe`
- `build/plugins/libvc3000_plugin.so`, `libs7comm_plugin.so`, `libethercat_plugin.so`
- `venvs/runtime/bin/python3`
- `drivers/vc3000/` (`MvIOInterfaceBox.dll`, `MvSerial.dll`, `WinIo64.dll`, `WinIo64.sys`, `WinIo32.sys`, `paraCfg.xml`)

## 3. Assemble Payload & Compile `.exe`

1. Copy `C:\msys64` (excluding `var\cache\pacman\pkg`, `var\log`, `tmp`) into `windows\payload\msys64`.
2. Copy the repository (excluding `.git`, `.github`, `.mypy_cache`, `.ruff_cache`, `.vscode`, `tests`, `__pycache__`, `windows`, `third_party`, `sbom`) into `windows\payload\openplc-runtime`.
3. Remove intermediate native-plugin CMake build directories (`windows\payload\openplc-runtime\core\src\drivers\plugins\native\*\build`) so deep `CMakeFiles` object paths do not exceed Windows' 260-character `MAX_PATH` limit during Inno Setup compression.
4. Compile `windows\setup.iss` with Inno Setup (`ISCC.exe`). Note: if Windows Defender / AV causes a file-locking error (`error 32`) when `islzma64.exe` hands off to `ISCC.exe`, compile with `LZMAUseSeparateProcess=no` (and optionally `Compression=lzma2/fast` for faster local builds):

```powershell
$version = (Get-Content VERSION -Raw).Trim().TrimStart('v')
if (-not $version) { $version = "4.0" }

New-Item -ItemType Directory -Force -Path "windows\payload\msys64","windows\payload\openplc-runtime","windows\output" | Out-Null
robocopy "C:\msys64" "windows\payload\msys64" /E /NFL /NDL /NJH /NJS /NC /NS /XD "C:\msys64\var\cache\pacman\pkg" "C:\msys64\var\log" "C:\msys64\tmp" | Out-Null

$excludeDirs = @('.git', '.github', '.mypy_cache', '.ruff_cache', '.vscode', 'tests', '__pycache__', 'windows', 'third_party', 'sbom')
Get-ChildItem -Path "." -Exclude $excludeDirs | ForEach-Object {
  if ($_.PSIsContainer) {
    robocopy $_.FullName "windows\payload\openplc-runtime\$($_.Name)" /E /NFL /NDL /NJH /NJS /NC /NS /XD __pycache__ .pytest_cache | Out-Null
  } else {
    Copy-Item -Path $_.FullName -Destination "windows\payload\openplc-runtime\" -Force
  }
}

Get-ChildItem "windows\payload\openplc-runtime\core\src\drivers\plugins\native\*\build" -Directory -ErrorAction SilentlyContinue | Remove-Item -Recurse -Force
Remove-Item "windows\output\*" -Force -ErrorAction SilentlyContinue

(Get-Content windows\setup.iss -Raw) `
  -replace 'Compression=lzma2/ultra64','Compression=lzma2/fast' `
  -replace 'LZMAUseSeparateProcess=yes','LZMAUseSeparateProcess=no' |
  Set-Content windows\_local_setup.iss -Encoding UTF8

$iscc = "$env:LOCALAPPDATA\Programs\Inno Setup 6\ISCC.exe"
& $iscc /DMyAppVersion="$version" /O"windows\output" /F"OpenPLC_Runtime_$($version)_Setup" "windows\_local_setup.iss"
Remove-Item windows\_local_setup.iss -Force -ErrorAction SilentlyContinue
```

## 4. Output & Usage

- Output installer: `windows\output\OpenPLC_Runtime_<version>_Setup.exe` (e.g., `OpenPLC_Runtime_4.4.0_Setup.exe`, ~603 MB).
- Installs per-user to `%LOCALAPPDATA%\OpenPLC Runtime\`.
- To enable HIK VC3000 hardware I/O, set the `vc3000` enabled flag to `1` in `plugins.conf` and configure `core/src/drivers/plugins/native/vc3000/vc3000_config.json`.
