/*
 * MIT License - SHARP Brain CE 6.0 BSP (BRAINMX28)
 *
 * Clean-room OEMInit() for PW-SH1 (i.MX28).
 *
 * Hardware safety invariants:
 *   - NEVER calls OALInitCpuHclkClock() (no VDDD / PLL / CPU clock mutation).
 *   - NEVER enables 4.5-second watchdog during bringup.
 *   - NEVER enables DVFC reschedule hooks.
 *   - NEVER writes HW_RTC_PERSISTENT0.
 */

#pragma warning(push)
#pragma warning(disable: 4115 4201 4204 4214)
#include <windows.h>
#include <nkintr.h>
#include <oal.h>
#pragma warning(pop)

#include "bsp.h"
#include "pwsh1_board.h"

extern VOID OALBspArgsPrint(VOID);

PVOID pv_HWregCLKCTRL = NULL;
PVOID pv_HWregPOWER   = NULL;
PVOID pv_HWregDIGCTL  = NULL;
PVOID pv_HWregRTC     = NULL;

static VOID DumpBootTelemetry(VOID)
{
    volatile BRAIN_BOOT_STATE *st =
        (volatile BRAIN_BOOT_STATE *)OALPAtoVA(PWSH1_BOOT_STATE_PA, FALSE);

    if (st == NULL || st->magic != BRAIN_BOOT_STATE_MAGIC)
    {
        OALMSG(1, (L"[BOOT] Telemetry missing or bad magic\r\n"));
        return;
    }

    OALMSG(1, (L"[BOOT] PC=0x%08X CPSR=0x%08X SP=0x%08X MMU=%u\r\n",
               st->entryPc, st->entryCpsr, st->entrySp, st->mmuWasOn));
    OALMSG(1, (L"[BOOT] CP15 c1=0x%08X c2=0x%08X c13=0x%08X\r\n",
               st->entryCp15Ctrl, st->entryCp15Ttb, st->entryCp15Fcse));
    OALMSG(1, (L"[LCD ] CTRL=0x%08X CTRL1=0x%08X BUF=0x%08X XFER=0x%08X\r\n",
               st->ebootLcdifCtrl, st->ebootLcdifCtrl1,
               st->ebootLcdifCurBuf, st->ebootLcdifXferCnt));
    OALMSG(1, (L"[LCD ] TIM=0x%08X APBH13=0x%08X PWM=0x%08X EARLY=%u\r\n",
               st->ebootLcdifTiming, st->ebootApbhLcdifSema,
               st->ebootPwmCtrl, st->earlyLcdActive));
    OALMSG(1, (L"[PIN ] DRV14=0x%08X DRV15=0x%08X\r\n",
               st->ebootPinctrlDrive14, st->ebootPinctrlDrive15));
    OALMSG(1, (L"[CLK ] CPU=0x%08X HBUS=0x%08X EMI=0x%08X SEQ=0x%08X\r\n",
               st->ebootClkCpu, st->ebootClkHbus,
               st->ebootClkEmi, st->ebootClkSeq));
}

VOID OEMHaltSystem(VOID)
{
    OALMSG(1, (L"[OAL] OEMHaltSystem()\r\n"));
}

VOID OEMInit(VOID)
{
    BSP_ARGS *pArgs;

    OALLogSetZones(initialOALLogZones);
    OALMSG(1, (L"=== BRAINMX28 OEMInit() [PW-SH1 M1/M2/M3 Bringup] ===\r\n"));

    pv_HWregCLKCTRL = (PVOID)OALPAtoVA(CSP_BASE_REG_PA_CLKCTRL, FALSE);
    pv_HWregPOWER   = (PVOID)OALPAtoVA(CSP_BASE_REG_PA_POWER,   FALSE);
    pv_HWregDIGCTL  = (PVOID)OALPAtoVA(CSP_BASE_REG_PA_DIGCTL,  FALSE);
    pv_HWregRTC     = (PVOID)OALPAtoVA(CSP_BASE_REG_PA_RTC,     FALSE);

    /* Explicitly zero BSP_ARGS before OALArgsInit so no stale stock EBOOT
     * signature at 0x400F7000 can leak flags (e.g. bFormatPartFlag) into CE. */
    pArgs = (BSP_ARGS *)IMAGE_SHARE_ARGS_UA_START;
    if (pArgs != NULL)
    {
        memset(pArgs, 0, sizeof(BSP_ARGS));
        OALArgsInit(pArgs);
    }

    DumpBootTelemetry();
    OALBspArgsPrint();

    dwNKDrWatsonSize = 0;
    pOEMIsProcessorFeaturePresent = OALIsProcessorFeaturePresent;
    g_pOemGlobal->pfnHaltSystem = OEMHaltSystem;
    CEProcessorType = PROCESSOR_ARM920;

    OALCacheGlobalsInit();
    OALMSG(1, (L"[OAL] Cache L1I=%uB L1D=%uB\r\n",
               g_oalCacheInfo.L1ISize, g_oalCacheInfo.L1DSize));

    /* Always start with a clean RAM filesystem/registry */
    NKForceCleanBoot();

    if (!OALIntrInit())
    {
        OALMSG(1, (L"[OAL] FATAL: OALIntrInit failed!\r\n"));
        return;
    }

    if (!OALTimerInit(RESCHED_PERIOD, OEM_TICKS_PER_1MS, OEM_TICKS_MARGIN))
    {
        OALMSG(1, (L"[OAL] FATAL: OALTimerInit failed!\r\n"));
        return;
    }

    OALMSG(1, (L"[OAL] OEMInit complete -> starting CE 6.0 scheduler...\r\n"));
}
