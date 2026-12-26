/*
 * MIT License - SHARP Brain CE 6.0 BSP (BRAINMX28)
 *
 * Clean-room OAL IOCTL handlers (no RTC persistent register writes).
 */

#pragma warning(push)
#pragma warning(disable: 4115 4201 4204 4214)
#include <windows.h>
#include <oal.h>
#pragma warning(pop)

#include "bsp.h"
#include "pwsh1_board.h"

extern VOID ResetChip(VOID);

LPCWSTR g_oalIoCtlPlatformType    = IOCTL_PLATFORM_TYPE;
LPCWSTR g_oalIoCtlPlatformOEM     = IOCTL_PLATFORM_OEM;
LPCWSTR g_oalIoCtlProcessorVendor = IOCTL_PROCESSOR_VENDOR;
LPCWSTR g_oalIoCtlProcessorName   = IOCTL_PROCESSOR_NAME;
LPCWSTR g_oalIoCtlProcessorCore   = IOCTL_PROCESSOR_CORE;
UINT32  g_oalIoCtlInstructionSet  = IOCTL_PROCESSOR_INSTRUCTION_SET;
UINT32  g_oalIoCtlClockSpeed      = IOCTL_PROCESSOR_CLOCK_SPEED;

BOOL OALIoCtlHalReboot(UINT32 code, VOID *pInpBuffer, UINT32 inpSize,
                       VOID *pOutBuffer, UINT32 outSize, UINT32 *pOutSize)
{
    UNREFERENCED_PARAMETER(code);
    UNREFERENCED_PARAMETER(pInpBuffer);
    UNREFERENCED_PARAMETER(inpSize);
    UNREFERENCED_PARAMETER(pOutBuffer);
    UNREFERENCED_PARAMETER(outSize);
    UNREFERENCED_PARAMETER(pOutSize);

    OALMSG(1, (L"[OAL] Reboot requested...\r\n"));
    ResetChip();
    for (;;)
    {
    }
}

BOOL OALIoCtlHalPostInit(UINT32 code, VOID *pInpBuffer, UINT32 inpSize,
                         VOID *pOutBuffer, UINT32 outSize, UINT32 *pOutSize)
{
    UNREFERENCED_PARAMETER(code);
    UNREFERENCED_PARAMETER(pInpBuffer);
    UNREFERENCED_PARAMETER(inpSize);
    UNREFERENCED_PARAMETER(pOutBuffer);
    UNREFERENCED_PARAMETER(outSize);
    UNREFERENCED_PARAMETER(pOutSize);
    return TRUE;
}

BOOL OALIoCtlHalPresuspend(UINT32 code, VOID *pInpBuffer, UINT32 inpSize,
                           VOID *pOutBuffer, UINT32 outSize, UINT32 *pOutSize)
{
    UNREFERENCED_PARAMETER(code);
    UNREFERENCED_PARAMETER(pInpBuffer);
    UNREFERENCED_PARAMETER(inpSize);
    UNREFERENCED_PARAMETER(pOutBuffer);
    UNREFERENCED_PARAMETER(outSize);
    UNREFERENCED_PARAMETER(pOutSize);
    return TRUE;
}

BOOL BrainIoCtlGetBootState(UINT32 code, VOID *pIn, UINT32 inSize,
                            VOID *pOut, UINT32 outSize, UINT32 *pOutSize)
{
    volatile BRAIN_BOOT_STATE *st;
    UNREFERENCED_PARAMETER(code);
    UNREFERENCED_PARAMETER(pIn);
    UNREFERENCED_PARAMETER(inSize);

    if (pOutSize != NULL)
    {
        *pOutSize = 0;
    }
    if (pOut == NULL || outSize < sizeof(BRAIN_BOOT_STATE))
    {
        NKSetLastError(ERROR_INSUFFICIENT_BUFFER);
        return FALSE;
    }

    st = (volatile BRAIN_BOOT_STATE *)OALPAtoVA(PWSH1_BOOT_STATE_PA, FALSE);
    if (st == NULL)
    {
        NKSetLastError(ERROR_GEN_FAILURE);
        return FALSE;
    }

    memcpy(pOut, (const VOID *)st, sizeof(BRAIN_BOOT_STATE));
    if (pOutSize != NULL)
    {
        *pOutSize = sizeof(BRAIN_BOOT_STATE);
    }
    return TRUE;
}

BOOL BrainIoCtlLcdHandoff(UINT32 code, VOID *pIn, UINT32 inSize,
                          VOID *pOut, UINT32 outSize, UINT32 *pOutSize)
{
    UNREFERENCED_PARAMETER(code);
    UNREFERENCED_PARAMETER(pIn);
    UNREFERENCED_PARAMETER(inSize);
    UNREFERENCED_PARAMETER(pOut);
    UNREFERENCED_PARAMETER(outSize);
    if (pOutSize != NULL)
    {
        *pOutSize = 0;
    }
    BrainEarlyLcdDisable();
    return TRUE;
}

const OAL_IOCTL_HANDLER g_oalIoCtlTable[] = {
#include "ioctl_tab.h"
};
