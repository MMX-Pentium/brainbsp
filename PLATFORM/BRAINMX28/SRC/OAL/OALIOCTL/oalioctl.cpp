/*
 * MIT License - SHARP Brain CE 6.0 BSP (BRAINMX28)
 *
 * User-mode OAL IOCTL filter (oalioctl.dll).
 * Exposes only safe read-only platform IOCTLs, reboot, and read-only boot telemetry.
 */

#pragma warning(push)
#pragma warning(disable: 4115 4201 4204 4214)
#include <windows.h>
#include <oalioctl.h>
#include <oal.h>
#pragma warning(pop)

#include "ioctl_cfg.h"

static PFN_Ioctl s_pfnExtOalIoctl = NULL;

EXTERN_C BOOL IOControl(
    DWORD dwIoControlCode,
    PBYTE pInBuf,
    DWORD nInBufSize,
    PBYTE pOutBuf,
    DWORD nOutBufSize,
    PDWORD pBytesReturned)
{
    if (s_pfnExtOalIoctl == NULL)
    {
        SetLastError(ERROR_NOT_READY);
        return FALSE;
    }

    switch (dwIoControlCode)
    {
    case IOCTL_HAL_GET_CACHE_INFO:
    case IOCTL_HAL_GET_DEVICE_INFO:
    case IOCTL_HAL_GET_DEVICEID:
    case IOCTL_HAL_GET_UUID:
    case IOCTL_PROCESSOR_INFORMATION:
    case IOCTL_HAL_REBOOT:
    case IOCTL_BRAIN_GET_BOOT_STATE:
    case IOCTL_BRAIN_READ_RINGLOG:
        return (*s_pfnExtOalIoctl)(dwIoControlCode, pInBuf, nInBufSize,
                                    pOutBuf, nOutBufSize, pBytesReturned);
    default:
        SetLastError(ERROR_NOT_SUPPORTED);
        return FALSE;
    }
}

BOOL WINAPI DllMain(HANDLE hDll, DWORD dwReason, LPVOID lpReserved)
{
    if (dwReason == DLL_PROCESS_ATTACH)
    {
        DisableThreadLibraryCalls((HINSTANCE)hDll);
        s_pfnExtOalIoctl = (PFN_Ioctl)lpReserved;
    }
    return TRUE;
}
