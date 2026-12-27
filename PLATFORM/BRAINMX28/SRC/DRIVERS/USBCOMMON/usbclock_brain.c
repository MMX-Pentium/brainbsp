/*
 * MIT License - SHARP Brain CE 6.0 BSP (BRAINMX28)
 *
 * Clean-room i.MX28 USB0 clock control for PW-SH1.
 *
 * Hardware & Safety Invariants:
 *   - Strictly manages USB0 (UTMI0_CLK480M + DIGCTL_CTRL.USB0_CLKGATE) ONLY.
 *   - NEVER touches USB1 / UTMI1 / PLL1 / PMU / HW_POWER registers.
 *   - PLL0 is never powered down by UTMI0 clock gating (verified in soc_ddk_clk).
 */

#pragma warning(push)
#pragma warning(disable: 4100 4115 4127 4201 4204 4214)
#include <windows.h>
#include <ceddk.h>
#include "bsp.h"
#include "common_usbcommon.h"
#include "mx28_usbname.h"
#pragma warning(pop)

#define BRAIN_DIGCTL_CTRL_OFF           0x000U
#define BRAIN_DIGCTL_CTRL_SET_OFF       0x004U
#define BRAIN_DIGCTL_CTRL_CLR_OFF       0x008U
#define BRAIN_DIGCTL_USB0_CLKGATE_BIT   (1UL << 2)

extern WORD BSPGetUSBControllerType(void);

static volatile UINT8 *s_pvDigCtl = NULL;
static HANDLE s_hUsbClkMutex = NULL;
static BOOL   s_usb0ClkOn = FALSE;

static BOOL EnsureDigCtlMapped(void)
{
    if (s_pvDigCtl == NULL)
    {
        PHYSICAL_ADDRESS pa;
        pa.QuadPart = CSP_BASE_REG_PA_DIGCTL;
        s_pvDigCtl = (volatile UINT8 *)MmMapIoSpace(pa, 0x1000, FALSE);
        if (s_pvDigCtl == NULL)
        {
            RETAILMSG(1, (L"[USB] ERROR: MmMapIoSpace(DIGCTL) failed\r\n"));
            return FALSE;
        }
    }
    return TRUE;
}

void USBClockGatingLock(void)
{
    if (s_hUsbClkMutex == NULL)
    {
        s_hUsbClkMutex = CreateMutexW(NULL, FALSE, L"BRAINMX28_USB0_CLK_MUTEX");
    }
    if (s_hUsbClkMutex != NULL)
    {
        WaitForSingleObject(s_hUsbClkMutex, INFINITE);
    }
}

void USBClockGatingUnlock(void)
{
    if (s_hUsbClkMutex != NULL)
    {
        ReleaseMutex(s_hUsbClkMutex);
    }
}

BOOL BSPUSBClockCreateFileMapping(void)
{
    if (s_hUsbClkMutex == NULL)
    {
        s_hUsbClkMutex = CreateMutexW(NULL, FALSE, L"BRAINMX28_USB0_CLK_MUTEX");
    }
    return EnsureDigCtlMapped();
}

void BSPUSBClockDeleteFileMapping(void)
{
    HANDLE hMtx;

    USBClockGatingLock();
    s_usb0ClkOn = FALSE;
    if (s_pvDigCtl != NULL)
    {
        MmUnmapIoSpace((PVOID)s_pvDigCtl, 0x1000);
        s_pvDigCtl = NULL;
    }
    hMtx = s_hUsbClkMutex;
    s_hUsbClkMutex = NULL;
    if (hMtx != NULL)
    {
        ReleaseMutex(hMtx);
        CloseHandle(hMtx);
    }
}

BOOL BSPUSBClockSwitch(BOOL fOn)
{
    if (BSPGetUSBControllerType() != USB_SEL_OTG)
    {
        return FALSE;
    }

    USBClockGatingLock();
    if (!EnsureDigCtlMapped())
    {
        USBClockGatingUnlock();
        return FALSE;
    }

    /* Idempotent boolean clock control (PDK1_9 calls enable multiple times) */
    if (fOn)
    {
        DDKClockSetGatingMode(DDK_CLOCK_GATE_UTMI0_CLK480M_CLK, FALSE);
        *(volatile UINT32 *)(s_pvDigCtl + BRAIN_DIGCTL_CTRL_CLR_OFF) =
            BRAIN_DIGCTL_USB0_CLKGATE_BIT;
        s_usb0ClkOn = TRUE;
    }
    else if (s_usb0ClkOn)
    {
        *(volatile UINT32 *)(s_pvDigCtl + BRAIN_DIGCTL_CTRL_SET_OFF) =
            BRAIN_DIGCTL_USB0_CLKGATE_BIT;
        DDKClockSetGatingMode(DDK_CLOCK_GATE_UTMI0_CLK480M_CLK, TRUE);
        s_usb0ClkOn = FALSE;
    }
    USBClockGatingUnlock();
    return TRUE;
}

BOOL USBClockInit(void)
{
    if (!BSPUSBClockCreateFileMapping())
    {
        return FALSE;
    }
    return BSPUSBClockSwitch(TRUE);
}

void DumpUsbClocks(void)
{
    if (EnsureDigCtlMapped())
    {
        UINT32 ctrl = *(volatile UINT32 *)(s_pvDigCtl + BRAIN_DIGCTL_CTRL_OFF);
        RETAILMSG(1, (L"[USB] DIGCTL_CTRL=0x%08X (USB0_CLKGATE=%u)\r\n",
                      ctrl, (ctrl & BRAIN_DIGCTL_USB0_CLKGATE_BIT) ? 1U : 0U));
    }
}
