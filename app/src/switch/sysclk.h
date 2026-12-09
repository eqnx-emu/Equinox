/*
 * --------------------------------------------------------------------------
 * "THE BEER-WARE LICENSE" (Revision 42):
 * <p-sam@d3vs.net>, <natinusala@gmail.com>, <m4x@m4xw.net>
 * wrote this file. As long as you retain this notice you can do whatever you
 * want with this stuff. If you meet any of us some day, and you think this
 * stuff is worth it, you can buy us a beer in return.  - The sys-clk authors
 * --------------------------------------------------------------------------
 */

/* Equinox: the part of the sys-clk client that Equinox uses, from
   retronx-team/sys-clk common/include/sysclk and common/src/client/ipc.c
   (IPC API version 4, sys-clk 2.0.1 and later). */

#pragma once

#include <stdint.h>
#include <switch.h>

#define SYSCLK_IPC_API_VERSION 4
#define SYSCLK_IPC_SERVICE_NAME "sys:clk"

enum SysClkIpcCmd {
    SysClkIpcCmd_GetApiVersion = 0,
    SysClkIpcCmd_GetCurrentContext = 2,
    SysClkIpcCmd_GetProfileCount = 4,
    SysClkIpcCmd_SetOverride = 8,
};

typedef enum {
    SysClkProfile_Handheld = 0,
    SysClkProfile_HandheldCharging,
    SysClkProfile_HandheldChargingUSB,
    SysClkProfile_HandheldChargingOfficial,
    SysClkProfile_Docked,
    SysClkProfile_EnumMax
} SysClkProfile;

typedef enum {
    SysClkModule_CPU = 0,
    SysClkModule_GPU,
    SysClkModule_MEM,
    SysClkModule_EnumMax
} SysClkModule;

typedef enum {
    SysClkThermalSensor_SOC = 0,
    SysClkThermalSensor_PCB,
    SysClkThermalSensor_Skin,
    SysClkThermalSensor_EnumMax
} SysClkThermalSensor;

typedef enum {
    SysClkPowerSensor_Now = 0,
    SysClkPowerSensor_Avg,
    SysClkPowerSensor_EnumMax
} SysClkPowerSensor;

typedef enum {
    SysClkRamLoad_All = 0,
    SysClkRamLoad_Cpu,
    SysClkRamLoad_EnumMax
} SysClkRamLoad;

typedef struct {
    uint8_t enabled;
    uint64_t applicationId;
    SysClkProfile profile;
    uint32_t freqs[SysClkModule_EnumMax];
    uint32_t realFreqs[SysClkModule_EnumMax];
    uint32_t overrideFreqs[SysClkModule_EnumMax];
    uint32_t temps[SysClkThermalSensor_EnumMax];
    int32_t power[SysClkPowerSensor_EnumMax];
    uint32_t ramLoad[SysClkRamLoad_EnumMax];
} SysClkContext;

typedef struct {
    SysClkModule module;
    uint32_t hz;
} SysClkIpc_SetOverride_Args;

/* Registering the name fails when sys-clk holds it. Asking sm for a service
   nobody registered would wait for it instead. */
static inline bool sysclkIpcRunning(void) {
    Handle handle;
    bool running = R_FAILED(smRegisterService(&handle, smEncodeName(SYSCLK_IPC_SERVICE_NAME), false, 1));
    if (!running) {
        svcCloseHandle(handle);
        smUnregisterService(smEncodeName(SYSCLK_IPC_SERVICE_NAME));
    }
    return running;
}

static inline Result sysclkIpcGetAPIVersion(Service* srv, u32* out_ver) {
    return serviceDispatchOut(srv, SysClkIpcCmd_GetApiVersion, *out_ver);
}

static inline Result sysclkIpcGetCurrentContext(Service* srv, SysClkContext* out_context) {
    return serviceDispatchOut(srv, SysClkIpcCmd_GetCurrentContext, *out_context);
}

static inline Result sysclkIpcGetProfileCount(Service* srv, u64 tid, u8* out_count) {
    return serviceDispatchInOut(srv, SysClkIpcCmd_GetProfileCount, tid, *out_count);
}

static inline Result sysclkIpcSetOverride(Service* srv, SysClkModule module, u32 hz) {
    SysClkIpc_SetOverride_Args args = {module, hz};
    return serviceDispatchIn(srv, SysClkIpcCmd_SetOverride, args);
}
