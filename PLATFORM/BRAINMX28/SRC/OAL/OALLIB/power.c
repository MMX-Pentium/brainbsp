/*
 * MIT License - SHARP Brain CE 6.0 BSP (BRAINMX28)
 *
 * Safe MIT OEMPowerOff() stub and chip reset helper.
 * NEVER links oal_power_mx28_fsl_v2_pdk1_9.lib (which writes DDR2 mode & PMU rails).
 */

#pragma warning(push)
#pragma warning(disable: 4115 4201 4204 4214)
#include <windows.h>
#include <oal.h>
#pragma warning(pop)

#include "bsp.h"
#include "pwsh1_board.h"

extern PVOID pv_HWregCLKCTRL;

VOID OEMPowerOff(VOID)
{
    /* Suspend/resume is intentionally deferred beyond initial bringup. */
    OALMSG(1, (L"[PWR] OEMPowerOff() stub invoked (ignored in bringup)\r\n"));
}

VOID ResetChip(VOID)
{
    /* Quiesce LCDIF before reset so LCD_D00..D05 do not disturb BootROM strap pins */
    BrainEarlyLcdDisable();

    if (pv_HWregCLKCTRL == NULL)
    {
        pv_HWregCLKCTRL = (PVOID)OALPAtoVA(CSP_BASE_REG_PA_CLKCTRL, FALSE);
    }
    if (pv_HWregCLKCTRL != NULL)
    {
        HW_CLKCTRL_RESET_SET(BM_CLKCTRL_RESET_CHIP);
    }
}

BOOL OALIoCtlHalEnableWake(UINT32 code, VOID *pIn, UINT32 inSize,
                           VOID *pOut, UINT32 outSize, UINT32 *pOutSize)
{
    UNREFERENCED_PARAMETER(code);
    UNREFERENCED_PARAMETER(pIn);
    UNREFERENCED_PARAMETER(inSize);
    UNREFERENCED_PARAMETER(pOut);
    UNREFERENCED_PARAMETER(outSize);
    if (pOutSize != NULL) *pOutSize = 0;
    return FALSE;
}

BOOL OALIoCtlHalDisableWake(UINT32 code, VOID *pIn, UINT32 inSize,
                            VOID *pOut, UINT32 outSize, UINT32 *pOutSize)
{
    UNREFERENCED_PARAMETER(code);
    UNREFERENCED_PARAMETER(pIn);
    UNREFERENCED_PARAMETER(inSize);
    UNREFERENCED_PARAMETER(pOut);
    UNREFERENCED_PARAMETER(outSize);
    if (pOutSize != NULL) *pOutSize = 0;
    return FALSE;
}

BOOL OALIoCtlHalGetWakeSource(UINT32 code, VOID *pIn, UINT32 inSize,
                              VOID *pOut, UINT32 outSize, UINT32 *pOutSize)
{
    UNREFERENCED_PARAMETER(code);
    UNREFERENCED_PARAMETER(pIn);
    UNREFERENCED_PARAMETER(inSize);
    if (pOutSize != NULL) *pOutSize = 0;
    if (pOut == NULL || outSize < sizeof(DWORD))
    {
        return FALSE;
    }
    *(DWORD *)pOut = SYSWAKE_UNKNOWN;
    if (pOutSize != NULL) *pOutSize = sizeof(DWORD);
    return TRUE;
}
