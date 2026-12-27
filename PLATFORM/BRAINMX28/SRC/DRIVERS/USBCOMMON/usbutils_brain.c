/*
 * MIT License - SHARP Brain CE 6.0 BSP (BRAINMX28)
 *
 * Clean-room i.MX28 USB0 PHY & utility callbacks for PW-SH1.
 *
 * Hardware & Safety Invariants:
 *   - Strictly touches USBPHY0 (0x8007C000) ONLY (never touches unused host PHY).
 *   - NEVER maps or writes HW_POWER registers (BSPUsbSetCurrentLimitation is no-op).
 *   - Uses exact BM_USBPHY_CTRL_ENAUTOCLR_PHY_PWD bitmask (1<<20), avoiding the
 *     PDK1_9 bit-position bug.
 *   - Preserves R/WC status bits on PORTSC (0x2A) and OTGSC (0x007F0000).
 *   - Keeps USBPHY0 powered during idle (PowerDownSchemeExist=FALSE) so cable
 *     and hub hot-plug remains reliably active without wakeup-IRQ race hazards.
 */

#pragma warning(push)
#pragma warning(disable: 4100 4115 4127 4201 4204 4214)
#include <windows.h>
#include <ceddk.h>
#include "bsp.h"
#include "mx28_usb.h"
#include "common_usbcommon.h"
#include "regsusbphy.h"
#pragma warning(pop)

/* Globals expected by PDK1_9 SoC USBD / USBH libraries */
PUCHAR g_baseMem = NULL;
DWORD  g_dwHostSysIntr = 0;

/* Required by PDK1_9 HW_USBPHY_* macros for index 0 ONLY */
PVOID pv_HWregUSBPhy0 = NULL;
PVOID pv_HWregUSBPhy1 = NULL;

#define BRAIN_PORTSC_RWC_MASK   0x0000002AUL /* CSC | PEC | OCC */
#define BRAIN_PORTSC_PHCD       (1UL << 23)

extern WORD BSPGetUSBControllerType(void);
extern void DumpUsbClocks(void);

static BOOL EnsureUsbPhy0Mapped(void)
{
    if (pv_HWregUSBPhy0 == NULL)
    {
        PHYSICAL_ADDRESS pa;
        pa.QuadPart = CSP_BASE_REG_PA_USBPHY0;
        pv_HWregUSBPhy0 = (PVOID)MmMapIoSpace(pa, 0x1000, FALSE);
        if (pv_HWregUSBPhy0 == NULL)
        {
            RETAILMSG(1, (L"[USB] ERROR: MmMapIoSpace(USBPHY0) failed\r\n"));
            return FALSE;
        }
    }
    return TRUE;
}

BOOL PowerDownSchemeExist(void)
{
    /* Keep USBPHY0 awake so hot-plug works reliably after idle without wakeup races */
    return FALSE;
}

BOOL BSPUsbfnDetachNeedRSSwitch(void)
{
    return TRUE;
}

void BSPUsbXvrEnableVBUSIntr(PUCHAR baseMem, BOOL blEnable)
{
    /* PDK1_9 USBD pdd.c manages OTGSC directly; keep no-op to avoid R/WC clobber */
    UNREFERENCED_PARAMETER(baseMem);
    UNREFERENCED_PARAMETER(blEnable);
}

void BSPUsbXvrEnableIDIntr(PUCHAR baseMem, BOOL blEnable)
{
    /* PW-SH1 uses static USB0 role selection (no OTG ID pin auto-switching) */
    UNREFERENCED_PARAMETER(baseMem);
    UNREFERENCED_PARAMETER(blEnable);
}

void BSPUsbConfigurePhyWakeup(DWORD idx, BOOL blEnable)
{
    UINT32 mask;

    if (idx != OTGPHY_IDX || !EnsureUsbPhy0Mapped())
    {
        return;
    }

    mask = BM_USBPHY_CTRL_ENAUTOCLR_PHY_PWD |
           BM_USBPHY_CTRL_ENAUTOCLR_CLKGATE |
           BM_USBPHY_CTRL_ENAUTOCLR_USBCLKGATE |
           BM_USBPHY_CTRL_ENAUTOSET_USBCLKS |
           BM_USBPHY_CTRL_ENVBUSCHG_WKUP |
           BM_USBPHY_CTRL_ENDPDMCHG_WKUP |
           BM_USBPHY_CTRL_ENIRQWAKEUP;

    if (blEnable)
    {
        HW_USBPHY_CTRL_SET(OTGPHY_IDX, mask);
    }
    else
    {
        HW_USBPHY_CTRL_CLR(OTGPHY_IDX, mask | BM_USBPHY_CTRL_WAKEUP_IRQ);
    }
}

void BSPUsbPhyEnterLowPowerMode(PUCHAR baseMem, BOOL blEnable)
{
    /* With PowerDownSchemeExist()==FALSE, only guarantee PHY is awake on exit */
    if (BSPGetUSBControllerType() != USB_SEL_OTG || !EnsureUsbPhy0Mapped())
    {
        return;
    }

    if (!blEnable)
    {
        HW_USBPHY_CTRL_CLR(OTGPHY_IDX, BM_USBPHY_CTRL_CLKGATE);
        HW_USBPHY_PWD_WR(OTGPHY_IDX, 0x00000000UL);
        if (baseMem != NULL)
        {
            volatile UINT32 *pPortsc = (volatile UINT32 *)(baseMem + 0x184U);
            UINT32 v = (*pPortsc) & ~BRAIN_PORTSC_RWC_MASK;
            *pPortsc = v & ~BRAIN_PORTSC_PHCD;
        }
    }
}

void BSPUsbSetBusConfig(PUCHAR baseMem)
{
    if (baseMem != NULL)
    {
        /* SBUSCFG (offset 0x90): AHB burst INCR4/INCR8/INCR16 */
        *(volatile UINT32 *)(baseMem + 0x90U) = 0x00000006UL;
    }
}

void BSPUsbSetCurrentLimitation(BOOL bLimitOn)
{
    /* SAFETY: Never modify i.MX28 PMU / HW_POWER charger current registers */
    UNREFERENCED_PARAMETER(bLimitOn);
}

void BSPUSBInterruptControl(DWORD dwIOCTL, PVOID pSysIntr, DWORD dwLength)
{
#if !defined(USB_WAKEUP_NONE)
    if (pSysIntr != NULL && dwLength >= sizeof(DWORD))
    {
        KernelIoControl(dwIOCTL, pSysIntr, dwLength, NULL, 0, NULL);
    }
#else
    UNREFERENCED_PARAMETER(dwIOCTL);
    UNREFERENCED_PARAMETER(pSysIntr);
    UNREFERENCED_PARAMETER(dwLength);
#endif
}

void BSPUsbPhyRegDump(void)
{
    if (EnsureUsbPhy0Mapped())
    {
        RETAILMSG(1, (L"[USB] PHY0 PWD=%08X CTRL=%08X STS=%08X\r\n",
                      HW_USBPHY_PWD_RD(OTGPHY_IDX),
                      HW_USBPHY_CTRL_RD(OTGPHY_IDX),
                      HW_USBPHY_STATUS_RD(OTGPHY_IDX)));
    }
}

void DumpUSBRegs(PUCHAR baseMem)
{
    if (baseMem != NULL)
    {
        RETAILMSG(1, (L"[USB] CMD=%08X STS=%08X PORTSC=%08X MODE=%08X\r\n",
                      *(volatile UINT32 *)(baseMem + 0x140U),
                      *(volatile UINT32 *)(baseMem + 0x144U),
                      *(volatile UINT32 *)(baseMem + 0x184U),
                      *(volatile UINT32 *)(baseMem + 0x1A8U)));
    }
}

void DumpUsbExternalRegs(void)
{
    DumpUsbClocks();
    BSPUsbPhyRegDump();
}

void BSPUsbPhyStartUp(void)
{
    UINT32 poll;

    if (BSPGetUSBControllerType() != USB_SEL_OTG)
    {
        return;
    }
    if (!EnsureUsbPhy0Mapped())
    {
        return;
    }

    /* i.MX28 RM "Correct Way to Soft Reset a Block" for USBPHY0 */
    HW_USBPHY_CTRL_CLR(OTGPHY_IDX, BM_USBPHY_CTRL_SFTRST);
    for (poll = 0U; poll < 10000U; poll++)
    {
        if ((HW_USBPHY_CTRL_RD(OTGPHY_IDX) & BM_USBPHY_CTRL_SFTRST) == 0U)
        {
            break;
        }
    }
    HW_USBPHY_CTRL_CLR(OTGPHY_IDX, BM_USBPHY_CTRL_CLKGATE);

    HW_USBPHY_CTRL_SET(OTGPHY_IDX, BM_USBPHY_CTRL_SFTRST);
    for (poll = 0U; poll < 10000U; poll++)
    {
        if ((HW_USBPHY_CTRL_RD(OTGPHY_IDX) & BM_USBPHY_CTRL_CLKGATE) != 0U)
        {
            break;
        }
    }
    HW_USBPHY_CTRL_CLR(OTGPHY_IDX, BM_USBPHY_CTRL_SFTRST);
    HW_USBPHY_CTRL_CLR(OTGPHY_IDX, BM_USBPHY_CTRL_CLKGATE);

    /* Power up all UTMI+ analog blocks (0 = active) */
    HW_USBPHY_PWD_WR(OTGPHY_IDX, 0x00000000UL);

    /* Enable UTMI+ Level 2/3 (FS/LS devices) and device plugin detect (for SLI check) */
    HW_USBPHY_CTRL_SET(OTGPHY_IDX,
                       BM_USBPHY_CTRL_ENUTMILEVEL2 |
                       BM_USBPHY_CTRL_ENUTMILEVEL3 |
                       BM_USBPHY_CTRL_ENDEVPLUGINDETECT);
}

void BSPUsbResetPHY(CSP_USB_REGS *regs)
{
    UNREFERENCED_PARAMETER(regs);
    BSPUsbPhyStartUp();
}

void BSPUsbPhyExit(void)
{
    if (pv_HWregUSBPhy0 != NULL)
    {
        MmUnmapIoSpace(pv_HWregUSBPhy0, 0x1000);
        pv_HWregUSBPhy0 = NULL;
    }
}

void BSPUSBSwitchModulePower(BOOL bOn)
{
    UNREFERENCED_PARAMETER(bOn);
}

BOOL BSPPhyShowDevDiscon(void)
{
    UINT32 poll;

    if (!EnsureUsbPhy0Mapped())
    {
        return FALSE;
    }

    /* Ensure device plugin detector is active before reading DEVPLUGIN_STATUS */
    if ((HW_USBPHY_CTRL_RD(OTGPHY_IDX) & BM_USBPHY_CTRL_ENDEVPLUGINDETECT) == 0U)
    {
        HW_USBPHY_CTRL_SET(OTGPHY_IDX, BM_USBPHY_CTRL_ENDEVPLUGINDETECT);
        for (poll = 0U; poll < 100U; poll++)
        {
            if ((HW_USBPHY_STATUS_RD(OTGPHY_IDX) & BM_USBPHY_STATUS_DEVPLUGIN_STATUS) != 0U)
            {
                break;
            }
            StallExecution(10);
        }
    }

    return ((HW_USBPHY_STATUS_RD(OTGPHY_IDX) & BM_USBPHY_STATUS_DEVPLUGIN_STATUS) == 0U)
           ? TRUE : FALSE;
}

void BSPHostDisconDetect(BOOL bOn)
{
    if (!EnsureUsbPhy0Mapped())
    {
        return;
    }
    if (bOn)
    {
        HW_USBPHY_CTRL_SET(OTGPHY_IDX, BM_USBPHY_CTRL_ENHOSTDISCONDETECT);
    }
    else
    {
        HW_USBPHY_CTRL_CLR(OTGPHY_IDX, BM_USBPHY_CTRL_ENHOSTDISCONDETECT);
    }
}

void BSPUsbhPutPhySuspend(PUCHAR baseMem, BOOL bOn)
{
    /* Keep USBPHY0 powered during root-hub suspend so resume never wedges */
    UNREFERENCED_PARAMETER(baseMem);
    UNREFERENCED_PARAMETER(bOn);
}

BOOL BSPUsbhCheckPhyResume(void)
{
    return FALSE;
}

BOOL IsResetNeed(void)
{
    return TRUE;
}

void BSPHostForcePortResume(void)
{
}

void BSPUsbTestGPT(void)
{
}

void BSPHostInterruptEnable(BOOL bOn)
{
    UNREFERENCED_PARAMETER(bOn);
}
