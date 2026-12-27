/*
 * MIT License - SHARP Brain CE 6.0 BSP (BRAINMX28)
 *
 * Clean-room PW-SH1 USB0 Function (Device) board initialization.
 *
 * Hardware & Safety Invariants:
 *   - Uses internal UTMI+ PHY on USB0 (0x80080000 / USBPHY0 0x8007C000) ONLY.
 *   - NEVER touches EVK VBUS/ID GPIOs (AUART2_TX, GPMI_RDY0) or PMU registers.
 */

#pragma warning(push)
#pragma warning(disable: 4100 4115 4127 4201 4204 4214)
#include <windows.h>
#include <ceddk.h>
#include "bsp.h"
#include "mx28_usb.h"
#include "mx28_usbname.h"
#include "mx28_usbcommon.h"
#include "common_usbcommon.h"
#pragma warning(pop)

extern void BSPUsbPhyStartUp(void);
extern void BSPUsbSetBusConfig(PUCHAR baseMem);
extern PUCHAR g_baseMem;

/* USB0 controller register bit constants (i.MX28 RM Ch. 29 / EHCI-derived) */
#define BRAIN_USBCMD_RS         (1UL << 0)
#define BRAIN_USBCMD_RST        (1UL << 1)
#define BRAIN_USBCMD_ITC_8      (8UL << 16)
#define BRAIN_USBMODE_CM_DEV    0x00000002UL
#define BRAIN_PORTSC_RWC_MASK   0x0000002AUL /* CSC | PEC | OCC */
#define BRAIN_PORTSC_PTS_MASK   (3UL << 30)  /* 0 = UTMI+ */
#define BRAIN_PORTSC_PHCD       (1UL << 23)

WORD BSPGetUSBControllerType(void)
{
    return USB_SEL_OTG;
}

BOOL HardwareInitialize(CSP_USB_REGS *regs)
{
    DWORD t0;
    volatile UINT32 *pCmd;
    volatile UINT32 *pMode;
    volatile UINT32 *pPortsc;
    UINT32 portsc;

    if (regs == NULL)
    {
        return FALSE;
    }

    g_baseMem = (PUCHAR)regs;

    if (!USBClockInit())
    {
        RETAILMSG(1, (L"[USBD] ERROR: USBClockInit failed\r\n"));
        return FALSE;
    }

    BSPUsbPhyStartUp();

    pCmd    = (volatile UINT32 *)((volatile UINT8 *)regs + 0x140U);
    pPortsc = (volatile UINT32 *)((volatile UINT8 *)regs + 0x184U);
    pMode   = (volatile UINT32 *)((volatile UINT8 *)regs + 0x1A8U);

    /* Ensure UTMI+ clock active (preserve R/WC bits) and stop controller before reset */
    portsc   = (*pPortsc) & ~BRAIN_PORTSC_RWC_MASK;
    *pPortsc = portsc & ~BRAIN_PORTSC_PHCD;
    *pCmd   &= ~BRAIN_USBCMD_RS;
    *pCmd   |=  BRAIN_USBCMD_RST;

    t0 = GetTickCount();
    while (((*pCmd) & BRAIN_USBCMD_RST) != 0U)
    {
        if ((GetTickCount() - t0) > 500U)
        {
            RETAILMSG(1, (L"[USBD] WARN: USB0 controller reset timeout\r\n"));
            break;
        }
        Sleep(1);
    }

    /* Select Device mode (CM=2), UTMI+ transceiver (PTS=0), AHB burst config */
    *pMode   = BRAIN_USBMODE_CM_DEV;
    portsc   = (*pPortsc) & ~BRAIN_PORTSC_RWC_MASK;
    *pPortsc = portsc & ~(BRAIN_PORTSC_PTS_MASK | BRAIN_PORTSC_PHCD);
    *pCmd    = ((*pCmd) & ~(0xFFUL << 16)) | BRAIN_USBCMD_ITC_8;
    BSPUsbSetBusConfig((PUCHAR)regs);

    RETAILMSG(1, (L"[USBD] PW-SH1 USB0 Function ready (MODE=%08X PORTSC=%08X)\r\n",
                  *pMode, *pPortsc));
    return TRUE;
}

DWORD GetSysIntr(void)
{
    /* FslUfnRequestIrq dynamically translates registry Irq=0x5D (IRQ_USB0=93) */
    return 0;
}
