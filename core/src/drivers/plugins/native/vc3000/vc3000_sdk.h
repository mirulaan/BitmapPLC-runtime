// SPDX-License-Identifier: GPL-3.0-only
/**
 * @file vc3000_sdk.h
 * @brief Runtime dynamic loader for HIK VC3000 I/O SDK (MvIOInterfaceBox.dll).
 */

#ifndef VC3000_SDK_H
#define VC3000_SDK_H

#include <stdint.h>
#include <stdbool.h>

#if defined(_WIN32) || defined(__CYGWIN__) || defined(__MSYS__)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#define VC3000_CALL __stdcall
#else
#define VC3000_CALL
#endif

#ifdef __cplusplus
extern "C" {
#endif

#define MV_OK                   0x00000000

#define MV_IO_PATTERN_PWM       0x05
#define MV_IO_PATTERN_SINGLE    0x06

#define MV_IO_EDGE_UNKNOWN      0x00
#define MV_IO_EDGE_RISING       0x01
#define MV_IO_EDGE_FALLING      0x02

#define MV_IO_ENABLE_START      0x00
#define MV_IO_ENABLE_END        0x01

#define MV_IO_ENABLE_PNP        0x01
#define MV_IO_ENABLE_NPN        0x02

#define MV_IO_LIGHTSTATE_ON      0x0001
#define MV_IO_LIGHTSTATE_OFF     0x0002
#define MV_IO_LIGHTSTATE_TRIGGER 0x0003

#define MV_GIO_LOW              0x00
#define MV_GIO_HIGH             0x01

typedef struct {
    char strComName[64];
    uint32_t nReserved[8];
} MV_IO_SERIAL;

typedef struct {
    uint32_t nMainVersion;
    uint32_t nSubVersion;
    uint32_t nModifyVersion;
    uint32_t nYear;
    uint32_t nMonth;
    uint32_t nDay;
    uint32_t nReserved[8];
} MV_IO_VERSION;

typedef struct {
    uint32_t nPort;
    uint32_t nEnable;
    uint32_t nEdge;
    uint32_t nDelayTime;
    uint32_t nGlitch;
    uint32_t nReserved[8];
} MV_IO_SET_INPUT;

typedef struct {
    uint32_t nPort;
    uint32_t nType;
    uint32_t nPulseWidth;
    uint32_t nPulsePeriod;
    uint32_t nDurationTime;
    uint32_t nValidLevel;
    uint32_t nReserved[8];
} MV_IO_SET_OUTPUT;

typedef struct {
    uint16_t nPortNumber;
    uint8_t nType;
    uint32_t nReserved[4];
} MV_IO_OUTPUT_ENABLE;

typedef struct {
    uint8_t nPortNumber;
    uint8_t nLevel0;
    uint8_t nLevel1;
    uint8_t nLevel2;
    uint8_t nLevel3;
    uint8_t nLevel4;
    uint8_t nLevel5;
    uint8_t nLevel6;
    uint8_t nLevel7;
    uint32_t nReserved[8];
} MV_IO_INPUT_LEVEL;

typedef struct {
    uint8_t nPortNumber;
    uint16_t nLightValue;
    uint16_t nLightState;
    uint16_t nLightEdge;
    uint32_t nDurationTime;
    uint32_t nReserved[3];
} MV_IO_LIGHT_PARAM;

typedef int (VC3000_CALL *PFN_MV_IO_CreateHandle)(void **handle);
typedef int (VC3000_CALL *PFN_MV_IO_DestroyHandle)(void *handle);
typedef int (VC3000_CALL *PFN_MV_IO_GetSDKVersion)(MV_IO_VERSION *version);
typedef int (VC3000_CALL *PFN_MV_IO_Open)(void *handle, MV_IO_SERIAL *serial);
typedef int (VC3000_CALL *PFN_MV_IO_Close)(void *handle);
typedef int (VC3000_CALL *PFN_MV_IO_GetFirmwareVersion)(void *handle, MV_IO_VERSION *version);
typedef int (VC3000_CALL *PFN_MV_IO_SetInput)(void *handle, MV_IO_SET_INPUT *input);
typedef int (VC3000_CALL *PFN_MV_IO_SetOutput)(void *handle, MV_IO_SET_OUTPUT *output);
typedef int (VC3000_CALL *PFN_MV_IO_SetOutputEnable)(void *handle, MV_IO_OUTPUT_ENABLE *enable);
typedef int (VC3000_CALL *PFN_MV_IO_ExcutePNPEnable)(void *handle, uint32_t pnpType);
typedef int (VC3000_CALL *PFN_MV_IO_GetPNPEnable)(void *handle, uint32_t *pnpType);
typedef int (VC3000_CALL *PFN_MV_IO_GetInputLevel)(void *handle, MV_IO_INPUT_LEVEL *level);
typedef int (VC3000_CALL *PFN_MV_IO_SetLightParam)(void *handle, MV_IO_LIGHT_PARAM *light);
typedef int (VC3000_CALL *PFN_MV_IO_GetLightParam)(void *handle, MV_IO_LIGHT_PARAM *light);
typedef int (VC3000_CALL *PFN_MV_IO_WinIO_Init)(void);
typedef int (VC3000_CALL *PFN_MV_IO_WinIO_DeInit)(void);
typedef int (VC3000_CALL *PFN_MV_IO_MainIOInit)(void);
typedef int (VC3000_CALL *PFN_MV_IO_GetMainInputLevel)(uint8_t *status);
typedef int (VC3000_CALL *PFN_MV_IO_SetMainOutputLevel)(uint32_t port, uint32_t level);
typedef int (VC3000_CALL *PFN_MV_IO_SetMainGPO_NPN)(uint32_t enable);

typedef struct {
#if defined(_WIN32) || defined(__CYGWIN__) || defined(__MSYS__)
    HMODULE dll;
#else
    void *dll;
#endif
    PFN_MV_IO_CreateHandle       MV_IO_CreateHandle;
    PFN_MV_IO_DestroyHandle      MV_IO_DestroyHandle;
    PFN_MV_IO_GetSDKVersion      MV_IO_GetSDKVersion;
    PFN_MV_IO_Open               MV_IO_Open;
    PFN_MV_IO_Close              MV_IO_Close;
    PFN_MV_IO_GetFirmwareVersion MV_IO_GetFirmwareVersion;
    PFN_MV_IO_SetInput           MV_IO_SetInput;
    PFN_MV_IO_SetOutput          MV_IO_SetOutput;
    PFN_MV_IO_SetOutputEnable    MV_IO_SetOutputEnable;
    PFN_MV_IO_ExcutePNPEnable    MV_IO_ExcutePNPEnable;
    PFN_MV_IO_GetPNPEnable       MV_IO_GetPNPEnable;
    PFN_MV_IO_GetInputLevel      MV_IO_GetInputLevel;
    PFN_MV_IO_SetLightParam      MV_IO_SetLightParam;
    PFN_MV_IO_GetLightParam      MV_IO_GetLightParam;
    PFN_MV_IO_WinIO_Init         MV_IO_WinIO_Init;
    PFN_MV_IO_WinIO_DeInit       MV_IO_WinIO_DeInit;
    PFN_MV_IO_MainIOInit         MV_IO_MainIOInit;
    PFN_MV_IO_GetMainInputLevel  MV_IO_GetMainInputLevel;
    PFN_MV_IO_SetMainOutputLevel MV_IO_SetMainOutputLevel;
    PFN_MV_IO_SetMainGPO_NPN     MV_IO_SetMainGPO_NPN;
} vc3000_sdk_t;

static inline void vc3000_sdk_unload(vc3000_sdk_t *sdk)
{
    if (!sdk) return;
#if defined(_WIN32) || defined(__CYGWIN__) || defined(__MSYS__)
    if (sdk->dll) {
        FreeLibrary(sdk->dll);
    }
#endif
    sdk->dll = NULL;
}

static inline bool vc3000_sdk_load(vc3000_sdk_t *sdk, const char *dll_dir)
{
    if (!sdk) return false;
    memset(sdk, 0, sizeof(*sdk));

#if defined(_WIN32) || defined(__CYGWIN__) || defined(__MSYS__)
    char path_buf[512];
    HMODULE mod = NULL;

    if (dll_dir && dll_dir[0] != '\0') {
        SetDllDirectoryA(dll_dir);
        snprintf(path_buf, sizeof(path_buf), "%s\\MvIOInterfaceBox.dll", dll_dir);
        mod = LoadLibraryA(path_buf);
        if (!mod) {
            snprintf(path_buf, sizeof(path_buf), "%s/MvIOInterfaceBox.dll", dll_dir);
            mod = LoadLibraryA(path_buf);
        }
    }
    if (!mod) {
        mod = LoadLibraryA("MvIOInterfaceBox.dll");
    }
    if (!mod) {
        return false;
    }

    sdk->dll = mod;

#define VC3000_LOAD_SYM(name) \
    sdk->name = (PFN_##name)GetProcAddress(mod, #name); \
    if (!sdk->name) { vc3000_sdk_unload(sdk); return false; }

    VC3000_LOAD_SYM(MV_IO_CreateHandle)
    VC3000_LOAD_SYM(MV_IO_DestroyHandle)
    VC3000_LOAD_SYM(MV_IO_GetSDKVersion)
    VC3000_LOAD_SYM(MV_IO_Open)
    VC3000_LOAD_SYM(MV_IO_Close)
    VC3000_LOAD_SYM(MV_IO_GetFirmwareVersion)
    VC3000_LOAD_SYM(MV_IO_SetInput)
    VC3000_LOAD_SYM(MV_IO_SetOutput)
    VC3000_LOAD_SYM(MV_IO_SetOutputEnable)
    VC3000_LOAD_SYM(MV_IO_ExcutePNPEnable)
    VC3000_LOAD_SYM(MV_IO_GetPNPEnable)
    VC3000_LOAD_SYM(MV_IO_GetInputLevel)
    VC3000_LOAD_SYM(MV_IO_SetLightParam)
    VC3000_LOAD_SYM(MV_IO_GetLightParam)
    VC3000_LOAD_SYM(MV_IO_WinIO_Init)
    VC3000_LOAD_SYM(MV_IO_WinIO_DeInit)
    VC3000_LOAD_SYM(MV_IO_MainIOInit)
    VC3000_LOAD_SYM(MV_IO_GetMainInputLevel)
    VC3000_LOAD_SYM(MV_IO_SetMainOutputLevel)
    VC3000_LOAD_SYM(MV_IO_SetMainGPO_NPN)

#undef VC3000_LOAD_SYM
    return true;
#else
    (void)dll_dir;
    return false;
#endif
}

#ifdef __cplusplus
}
#endif

#endif /* VC3000_SDK_H */
