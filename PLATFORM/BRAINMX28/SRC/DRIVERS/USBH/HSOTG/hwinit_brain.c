/*
 * MIT License - SHARP Brain CE 6.0 BSP (BRAINMX28)
 *
 * Clean-room PW-SH1 USB0 Pure Host (EHCI) board initialization.
 *
 * Hardware & Safety Invariants:
 *   - Uses USB0 (0x80080000, IRQ_USB0=93, USBPHY0 0x8007C000) ONLY.
 *   - PW-SH1 has no 5V VBUS boost GPIO: BSPUSBHostVbusControl() is a safe no-op
 *     (never touches EVK GPIO3_8/GPIO3_9 or GPMI_RDY0). Host peripherals require
 *     an externally powered OTG adapter/hub.
 */

#pragma warning(push)
#pragma warning(disable: 4100 4115 4127 4201 4204 4214)
#include <windows.h>
#include <ceddk.h>
#include <stddef.h>
#include "bsp.h"
#include "mx28_usb.h"
#include "common_usbname.h"
#include "common_usbcommon.h"
#pragma warning(pop)

extern void BSPUsbPhyStartUp(void);
extern void BSPUsbSetBusConfig(PUCHAR baseMem);
extern void BSPUSBSwitchModulePower(BOOL bOn);
extern void BSPUsbPhyEnterLowPowerMode(PUCHAR baseMem, BOOL blEnable);
extern PUCHAR g_baseMem;
extern DWORD  g_dwHostSysIntr;

/* USB0 EHCI controller bit constants (i.MX28 RM Ch. 29) */
#define BRAIN_USBCMD_RS         (1UL << 0)
#define BRAIN_USBCMD_RST        (1UL << 1)
#define BRAIN_USBMODE_CM_HOST   0x00000003UL
#define BRAIN_PORTSC_RWC_MASK   0x0000002AUL /* CSC | PEC | OCC */
#define BRAIN_PORTSC_PP         (1UL << 12)
#define BRAIN_PORTSC_PHCD       (1UL << 23)
#define BRAIN_PORTSC_PTS_MASK   (3UL << 30)  /* 0 = UTMI+ */

static TCHAR s_otgGroup[16] = TEXT("01");
static DWORD s_otgSupport = 0U;

WORD BSPGetUSBControllerType(void)
{
    return USB_SEL_OTG;
}

TCHAR *gfnGetOTGGroup(void)
{
    return s_otgGroup;
}

DWORD gfnIsOTGSupport(void)
{
    return s_otgSupport;
}

void PreSetPHYPowerMgmt(void)
{
}

void SetPHYPowerMgmt(BOOL fSuspend, BOOL blSysSus)
{
    /* Keep USBPHY0 awake on PW-SH1 (matches PDK1_9 pure-host bringup safety) */
    UNREFERENCED_PARAMETER(fSuspend);
    UNREFERENCED_PARAMETER(blSysSus);
}

BOOL InitializeTransceiver(PVOID *context, DWORD *phyregs, DWORD *dwOffset,
                           DWORD *sysintr, DWORD dwOTGSupport, TCHAR *pOTGGroup)
{
    PCSP_USB_REGS *pRegsPtr = (PCSP_USB_REGS *)context;
    volatile UINT8 *base;
    volatile UINT32 *pCmd;
    volatile UINT32 *pPortsc;
    volatile UINT32 *pMode;
    UINT32 portsc;
    DWORD irqs[3];
    DWORD t0, off;

    if (pRegsPtr == NULL || *pRegsPtr == NULL ||
        phyregs == NULL || dwOffset == NULL || sysintr == NULL)
    {
        return FALSE;
    }

    s_otgSupport = dwOTGSupport;
    if (pOTGGroup != NULL)
    {
        wcsncpy(s_otgGroup, pOTGGroup, (sizeof(s_otgGroup) / sizeof(s_otgGroup[0])) - 1);
        s_otgGroup[(sizeof(s_otgGroup) / sizeof(s_otgGroup[0])) - 1] = L'\0';
    }

    base = (volatile UINT8 *)(*pRegsPtr);
    g_baseMem = (PUCHAR)base;

    if (!USBClockInit())
    {
        RETAILMSG(1, (L"[USBH] ERROR: USBClockInit failed\r\n"));
        return FALSE;
    }

    BSPUsbPhyStartUp();

    pCmd    = (volatile UINT32 *)(base + 0x140U);
    pPortsc = (volatile UINT32 *)(base + 0x184U);
    pMode   = (volatile UINT32 *)(base + 0x1A8U);

    portsc   = (*pPortsc) & ~BRAIN_PORTSC_RWC_MASK;
    *pPortsc = portsc & ~BRAIN_PORTSC_PHCD;
    *pCmd   &= ~BRAIN_USBCMD_RS;
    *pCmd   |=  BRAIN_USBCMD_RST;

    t0 = GetTickCount();
    while (((*pCmd) & BRAIN_USBCMD_RST) != 0U)
    {
        if ((GetTickCount() - t0) > 500U)
        {
            RETAILMSG(1, (L"[USBH] WARN: USB0 EHCI reset timeout\r\n"));
            break;
        }
        Sleep(1);
    }

    /* Configure Host mode (CM=3), UTMI+ (PTS=0), Port Power=1, AHB burst config */
    *pMode   = BRAIN_USBMODE_CM_HOST;
    portsc   = (*pPortsc) & ~BRAIN_PORTSC_RWC_MASK;
    *pPortsc = (portsc & ~(BRAIN_PORTSC_PTS_MASK | BRAIN_PORTSC_PHCD)) | BRAIN_PORTSC_PP;
    BSPUsbSetBusConfig((PUCHAR)base);

    /* Request dynamic SysIntr for IRQ_USB0 (93) via BRAINMX28 OAL */
    irqs[0] = (DWORD)-1;
    irqs[1] = OAL_INTR_TRANSLATE;
    irqs[2] = IRQ_USB0;
    if (!KernelIoControl(IOCTL_HAL_REQUEST_SYSINTR, irqs, sizeof(irqs),
                         sysintr, sizeof(DWORD), NULL))
    {
        RETAILMSG(1, (L"[USBH] ERROR: IOCTL_HAL_REQUEST_SYSINTR(IRQ_USB0) failed\r\n"));
        return FALSE;
    }

    g_dwHostSysIntr = *sysintr;

    /* CRITICAL: PDK1_9 EHCI MDD expects *context and *phyregs to point at CAPLENGTH (+0x100)
     * and computes controller base via (m_capBase - dwOffset). */
    off       = (DWORD)offsetof(CSP_USB_REG, CAPLENGTH);
    *pRegsPtr = (PCSP_USB_REGS)((PUCHAR)base + off);
    *phyregs  = CSP_BASE_REG_PA_USBCTRL0 + off;
    *dwOffset = off;

    RETAILMSG(1, (L"[USBH] PW-SH1 USB0 Host ready (sysIntr=%lu off=0x%lX MODE=%08X PORTSC=%08X)\r\n",
                  *sysintr, *dwOffset, *pMode, *pPortsc));
    return TRUE;
}

BOOL BSPUsbhCheckConfigPower(UCHAR bPort, DWORD dwCfgPower, DWORD dwTotalPower)
{
    /* External powered OTG hub/adapter provides VBUS */
    UNREFERENCED_PARAMETER(bPort);
    UNREFERENCED_PARAMETER(dwCfgPower);
    UNREFERENCED_PARAMETER(dwTotalPower);
    return TRUE;
}

void BSPUsbSetWakeUp(BOOL bEnable)
{
    UNREFERENCED_PARAMETER(bEnable);
}

BOOL BSPUsbCheckWakeUp(void)
{
    return FALSE;
}

BOOL BSPUsbHostLowPowerModeEnable(void)
{
    return FALSE;
}

void BSPUSBHostVbusControl(BOOL blOn)
{
    /* SAFETY: PW-SH1 has no 5V VBUS boost GPIO; never drive EVK GPIO3_8/GPIO3_9 */
    UNREFERENCED_PARAMETER(blOn);
}

BOOL BSPNeedCloseVBus(void)
{
    return FALSE;
}

BOOL IsLowPowerSameAsSuspend(BOOL blSuspend)
{
    UNREFERENCED_PARAMETER(blSuspend);
    return FALSE;
}
