# Plan: Integrating HIK VC3000 I/O & TCP Function Blocks into `openplc-runtime`

## 1. Current Gap Analysis

In the Editor (`BitmapPLC`), both **HIK VC3000 I/O** and **TCP Function Blocks** (`TCP_SERVER_FB`, `TCP_CLIENT_FB`, `TCP_SEND_FB`, `TCP_RECV_FB`) currently run only inside the Editor's in-process WASM Simulator:

- **HIK VC3000 I/O**: Implemented in Node.js (`koffi` FFI to `MvIOInterfaceBox.dll`) inside the Editor's main process and synced to the WASM simulator via debugger polling. Standalone `openplc-runtime` has no VC3000 hardware driver.
- **TCP Function Blocks**: `plc_tcp.h` currently only calls `host_tcp_*` WASM host imports under `#if defined(__wasm__) || defined(__wasm32__)` and stubs out to `false` on native targets (`#else`).

To run the ST camera trigger program (and any VC3000 + TCP project) natively inside standalone `openplc-runtime`, we need two components in `BitmapPLC-runtime` plus a small packaging update in `BitmapPLC`.

---

## 2. Part A — Native HIK VC3000 I/O Plugin (`core/src/drivers/plugins/native/vc3000/`)

OpenPLC Runtime v4 already supports native C/C++ plugins via `core/src/drivers/plugin_types.h` (similar to `s7comm` and `ethercat`).

### 2.1 Files to Add
- `core/src/drivers/plugins/native/vc3000/vc3000_plugin.c` (or `.cpp`)
- `core/src/drivers/plugins/native/vc3000/vc3000_sdk.h` (runtime `LoadLibraryA` / `GetProcAddress` wrapper for `MvIOInterfaceBox.dll`, `MvSerial.dll`, `WinIo64.dll`)
- `core/src/drivers/plugins/native/vc3000/vc3000_config.json`
- `core/src/drivers/plugins/native/vc3000/CMakeLists.txt` (Windows x64 target building `libvc3000_plugin.dll` / `.so`)

### 2.2 Configuration (`vc3000_config.json`)
```json
{
  "comPort": "AUTO",
  "enableGpio": false,
  "diPolarity": "PNP",
  "doPolarity": "PNP",
  "pollIntervalMs": 50,
  "dllDir": "./drivers/vc3000",
  "lightChannels": [
    { "channel": 1, "brightness": 0, "state": "OFF", "edge": "RISING", "durationMs": 1000 },
    { "channel": 2, "brightness": 0, "state": "OFF", "edge": "RISING", "durationMs": 1000 },
    { "channel": 3, "brightness": 0, "state": "OFF", "edge": "RISING", "durationMs": 1000 },
    { "channel": 4, "brightness": 0, "state": "OFF", "edge": "RISING", "durationMs": 1000 }
  ]
}
```
- When `"comPort": "AUTO"`, scan `COM1..COM16` using `MV_IO_Open` + `MV_IO_GetFirmwareVersion` and auto-connect to the first port with valid firmware.

### 2.3 Plugin Lifecycle & I/O Mapping
Using `plugin_runtime_args_t` (`core/src/drivers/plugin_types.h`):
- **Inputs (Hardware -> PLC via Journal API)**:
  - `DI1–DI8` (`MV_IO_GetInputLevel`) -> `journal_write_bool(0 /* BOOL_INPUT */, 0, i, val)` (`%IX0.0–%IX0.7`)
  - `GPI1–GPI8` (`MV_IO_GetMainInputLevel`, if `enableGpio`) -> `journal_write_bool(0, 1, i, val)` (`%IX1.0–%IX1.7`)
  - Apply `diPolarity`: invert raw level when `diPolarity == "NPN"`.
- **Outputs (PLC -> Hardware, diff-checked against cached state under `buffer_mutex`)**:
  - `%QX0.0–%QX1.7` (`bool_output[0..1]`) -> `DO1–DO16`
    - When `active`: call `MV_IO_SetOutput` with `MV_IO_PATTERN_PWM` (`nPulseWidth = 999`, `nPulsePeriod = 1000`, `nDurationTime = 10000000`, `nValidLevel = (doPolarity == "NPN" ? 0 : 1)`), falling back to `MV_IO_PATTERN_SINGLE` if needed, then `MV_IO_SetOutputEnable(MV_IO_ENABLE_START)`.
    - When `!active`: call `MV_IO_SetOutputEnable(MV_IO_ENABLE_END)`.
  - `%QX2.0–%QX2.7` (`bool_output[2]`) -> `GPO1–GPO8` (`MV_IO_SetMainOutputLevel`)
  - `%QW10–%QW13` (`int_output[10..13]`) -> Light CH1–CH4 (`MV_IO_SetLightParam`, clamped `0..100`)
- **Teardown (`plugin_cleanup`)**:
  - Disable all active outputs (`MV_IO_ENABLE_END`), close serial handle (`MV_IO_Close` / `MV_IO_DestroyHandle`), and `MV_IO_WinIO_DeInit` if GPIO was enabled.

### 2.4 Registration
- Add `vc3000` entry to `plugins_default.conf` (or Windows-specific plugin list, disabled by default on Linux/Docker).
- Update `windows/provision-msys2.sh` / `windows/setup.iss` to bundle `MvIOInterfaceBox.dll`, `MvSerial.dll`, `WinIo64.dll`, `WinIo64.sys`, `WinIo32.sys`, and `paraCfg.xml`.

---

## 3. Part B — Native TCP Function Blocks (`plc_tcp.h` / `plc_tcp.cpp`)

`TCP_SERVER_FB`, `TCP_CLIENT_FB`, `TCP_SEND_FB`, and `TCP_RECV_FB` are compiled directly into the PLC program (`c_blocks_code.cpp` -> `libplc.so` / `plc.dll`). Implementing `plc_tcp` in native C++ avoids plugin IPC overhead and works on **both Windows (Winsock2) and Linux (POSIX sockets)**.

### 3.1 Native Socket Backend (`plc_tcp_native.h` / `plc_tcp.cpp`)
- **Platform abstraction**:
  - Windows (`_WIN32`): `<winsock2.h>`, `<ws2tcpip.h>`, `WSAStartup` once, `ioctlsocket(FIONBIO)` for non-blocking sockets, link `-lws2_32`.
  - Linux (`__linux__`): `<sys/socket.h>`, `<arpa/inet.h>`, `<fcntl.h>` (`O_NONBLOCK`), `MSG_DONTWAIT` / `MSG_NOSIGNAL`.
- **Connection Table**:
  - Fixed-size pool (e.g., `MAX_TCP_CONNS = 16`) mapping `conn_id` (`1..16`) to socket fd, state (`DISCONNECTED`, `CONNECTING`, `CONNECTED`), server listener fd, and non-blocking connect retry/timeout.
- **Function Semantics (matching Editor `TcpManager`)**:
  - `plc_tcp_server_step(en, port, &active, &client_count, &error)`:
    - Non-blocking `socket` + `SO_REUSEADDR` + `bind` + `listen`; `accept()` any pending clients into the pool and prune closed clients.
  - `plc_tcp_client_step(en, host, host_len, port, &connected, &conn_id, &error)`:
    - Non-blocking `connect()` when `en == true`; check socket writability (`select` with `0` timeout) to detect connection completion; close on `!en` or peer disconnect (`recv(..., MSG_PEEK) == 0`).
  - `plc_tcp_send_step(en, conn_id, data, data_len, end_char, end_len, &done, &error)`:
    - Rising-edge triggered (`en` false -> true): append line ending (`'CRLF'` -> `\r\n`, `'CR'` -> `\r`, `'LF'` -> `\n`, otherwise raw `end_char`), `send()` to `conn_id`, set `done = true` for 1 scan.
  - `plc_tcp_recv_step(en, conn_id, &new_data, out_buf, out_cap, &out_len, &error)`:
    - When `en == true`: non-blocking `recv()`. If `n > 0`, copy up to `out_cap` bytes, set `new_data = true`, `out_len = n`. If `n == 0` (peer closed), mark disconnected. If `EWOULDBLOCK`, `new_data = false`, `out_len = 0`.

### 3.2 Build Integration in `BitmapPLC-runtime`
- Place `plc_tcp.h` (with `#if defined(__wasm__)` preserved for Editor simulator and `#else` calling the native implementation) and `plc_tcp_native.cpp` in `core/src/lib/` (or `core/generated/lib/`).
- Update `scripts/compile.sh` (and Windows compile script) to:
  - Include `-I core/src/lib` when compiling `c_blocks_code.cpp`.
  - Compile/link `plc_tcp_native.cpp` (and `-lws2_32` on Windows).

---

## 4. Part C — Editor Integration (`BitmapPLC`)

1. **Upload ZIP Bundling**:
   - Ensure `plc_tcp.h` is included in `lib/` (or `resources/sources/arduino/plc_tcp.h` is copied into the OpenPLC Runtime v4 build bundle) when a project uses `Communication` library blocks.
2. **Board / Target Profile (`hals.json`)**:
   - Keep `HIK VC3000` for local Windows WASM Simulator runs, and allow projects targeting `OpenPLC Runtime v4` (Windows) to use the same `%IX0.*`, `%QX0.*`, `%QW10..13` addresses mapped to the `vc3000` runtime plugin.

---

## 5. Implementation & Verification Phases

1. **Phase 1 — Native `plc_tcp` (`BitmapPLC-runtime`)**:
   - Implement Winsock2/POSIX `plc_tcp_native.cpp` + update `plc_tcp.h` and `scripts/compile.sh`.
   - Test with a simple echo server/client ST program (`TCP_CLIENT_FB`, `TCP_SEND_FB` with `'CRLF'`, `TCP_RECV_FB`) on Windows and Linux.
2. **Phase 2 — Native `vc3000` Plugin (`BitmapPLC-runtime`)**:
   - Implement `core/src/drivers/plugins/native/vc3000/` with `LoadLibraryA` DLL loading, auto-COM detection, PNP/NPN polarity, and journal writes.
   - Verify on Windows x64 hardware with `DI0–DI2`, `DO0–DO3`, and `vc3000_config.json`.
3. **Phase 3 — End-to-End Camera Trigger Test**:
   - Upload the `main_code` ST program (`docs/VC3000-CAMERA-TRIGGER-ST.md`) to standalone `openplc-runtime` on Windows x64.
   - Verify `Sen.Present` -> `PB.Start` -> `"camTrigCRLF"` -> `"Result-OK"` / `"Result-NG"` -> `PB.Retest` cycle works end-to-end without the Editor open.
