/*
 * MIT License - SHARP Brain CE 6.0 BSP (BRAINMX28)
 *
 * Clean-room OAL IOCTL handlers (no RTC persistent register writes).
 */

#pragma warning(push)
#pragma warning(disable: 4115 4201 4204 4214)
#include <windows.h>
#include <nkglobal.h>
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

BOOL BrainIoCtlReadRingLog(UINT32 code, VOID *pIn, UINT32 inSize,
                           VOID *pOut, UINT32 outSize, UINT32 *pOutSize)
{
    UINT8 *base;
    volatile BRAIN_RINGLOG_HEADER *hdr;
    volatile UINT8 *ring;
    UINT32 cap, wpos, total, avail, copyLen, startPos, i;
    UINT8 *dst;

    UNREFERENCED_PARAMETER(code);
    UNREFERENCED_PARAMETER(pIn);
    UNREFERENCED_PARAMETER(inSize);

    if (pOutSize != NULL)
    {
        *pOutSize = 0;
    }
    if (pOut == NULL || outSize < 2U)
    {
        NKSetLastError(ERROR_INSUFFICIENT_BUFFER);
        return FALSE;
    }

    base = (UINT8 *)OALPAtoVA(PWSH1_RINGLOG_PA, FALSE);
    if (base == NULL)
    {
        NKSetLastError(ERROR_GEN_FAILURE);
        return FALSE;
    }

    hdr  = (volatile BRAIN_RINGLOG_HEADER *)base;
    ring = (volatile UINT8 *)(base + sizeof(BRAIN_RINGLOG_HEADER));
    if (hdr->magic != BRAIN_RINGLOG_MAGIC)
    {
        NKSetLastError(ERROR_NOT_READY);
        return FALSE;
    }

    cap = hdr->capacity;
    if (cap == 0U || cap > (PWSH1_RINGLOG_SIZE - sizeof(BRAIN_RINGLOG_HEADER)))
    {
        NKSetLastError(ERROR_INVALID_DATA);
        return FALSE;
    }

    {
        BOOL prevIrq = FALSE;
        if (g_pNKGlobal != NULL && g_pNKGlobal->pfnINT_ENABLE != NULL)
        {
            prevIrq = g_pNKGlobal->pfnINT_ENABLE(FALSE);
        }
        wpos  = hdr->writePos;
        total = hdr->totalBytes;
        if (g_pNKGlobal != NULL && g_pNKGlobal->pfnINT_ENABLE != NULL)
        {
            g_pNKGlobal->pfnINT_ENABLE(prevIrq);
        }
    }
    if (wpos >= cap)
    {
        wpos = 0U;
    }

    avail   = (total < cap) ? total : cap;
    copyLen = (avail < (outSize - 1U)) ? avail : (outSize - 1U);
    startPos = (wpos + cap - copyLen) % cap;

    dst = (UINT8 *)pOut;
    for (i = 0U; i < copyLen; i++)
    {
        UINT8 ch = ring[(startPos + i) % cap];
        dst[i] = (ch == 0U) ? (UINT8)' ' : ch;
    }
    dst[copyLen] = '\0';

    if (pOutSize != NULL)
    {
        *pOutSize = copyLen + 1U;
    }
    return TRUE;
}

const OAL_IOCTL_HANDLER g_oalIoCtlTable[] = {
#include "ioctl_tab.h"
};
