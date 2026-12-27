/*
 * MIT License - SHARP Brain CE 6.0 BSP (BRAINMX28)
 *
 * Clean-room OEMInit() for PW-SH1 (i.MX28).
 *
 * Hardware safety invariants:
 *   - NEVER mutates PMU/VDDD/VDDIO/VDDA, PLL0, EMI (LPDDR), or LCDIF PIX clocks.
 *     When BRAIN_CPU_454MHZ is enabled, safely adjusts only CPUFRAC/HBUS/DIV_CPU
 *     after verifying EBOOT's VDDD rail, PLL0 power, and async EMI mode.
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

extern BOOL OALBspArgsInit(VOID);
extern VOID OALBspArgsPrint(VOID);

PVOID pv_HWregCLKCTRL = NULL;
PVOID pv_HWregPOWER   = NULL;
PVOID pv_HWregDIGCTL  = NULL;
PVOID pv_HWregRTC     = NULL;

#ifdef BRAIN_CPU_454MHZ
/*
 * Safely raises CPU/HBUS from EBOOT's half-speed boot divider (240/120 MHz)
 * to NXP's rated operating point supported by EBOOT's existing VDDD rail.
 *
 * Hardware safety invariants:
 *   - NEVER modifies PMU/VDDD/VDDIO/VDDA, PLL0, EMI (LPDDR), or LCDIF PIX.
 *   - Verifies stock EBOOT already powered PLL0 and left EMI in async mode
 *     (EMI_SYNC_MODE_EN == 0) so HBUS divider changes cannot affect LPDDR.
 *   - Selects CPUFRAC strictly within the existing VDDD rail:
 *       * TRG >= 28 (>= 1.500 V): CPUFRAC=19 (454.7 MHz, HBUS=151.6 MHz)
 *       * TRG 22..27 (1.350..1.475 V): CPUFRAC=22 (392.7 MHz, HBUS=130.9 MHz)
 *       * TRG < 22 (< 1.350 V): skip boost
 *   - Gates/updates/ungates HW_CLKCTRL_FRAC0 byte 0 ONLY (8-bit access) so
 *     EMIFRAC/IO0/IO1 are never disturbed, and verifies all BUSY/STABLE polls
 *     before clearing BYPASS_CPU.
 */
static VOID BrainBoostCpuClock454MHz(VOID)
{
    UINT32 vdddCtrl, vdddTrg, vdddMv, pll0Ctrl, emiCtrl, prevStable, poll;
    UINT8 targetFrac;
    BOOL ok;
    volatile UINT8 *pFrac0Base;

    if (pv_HWregCLKCTRL == NULL || pv_HWregPOWER == NULL)
    {
        return;
    }

    vdddCtrl = *(volatile UINT32 *)((volatile UINT8 *)pv_HWregPOWER + 0x40U);
    vdddTrg  = vdddCtrl & 0x1FU;
    vdddMv   = 800U + (vdddTrg * 25U);
    if (vdddTrg >= 28U)
    {
        targetFrac = 19U; /* 454.736 MHz */
    }
    else if (vdddTrg >= 22U)
    {
        targetFrac = 22U; /* 392.727 MHz */
    }
    else
    {
        OALMSG(1, (L"[CLK] Skip CPU boost: VDDD TRG=%u (%u mV < 1350 mV)\r\n",
                   vdddTrg, vdddMv));
        return;
    }

    pll0Ctrl = HW_CLKCTRL_PLL0CTRL0_RD();
    if ((pll0Ctrl & BM_CLKCTRL_PLL0CTRL0_POWER) == 0U)
    {
        OALMSG(1, (L"[CLK] Skip CPU boost: PLL0 not powered\r\n"));
        return;
    }

    emiCtrl = HW_CLKCTRL_EMI_RD();
    if ((emiCtrl & BM_CLKCTRL_EMI_SYNC_MODE_EN) != 0U)
    {
        OALMSG(1, (L"[CLK] Skip CPU boost: EMI is in HBUS sync mode\r\n"));
        return;
    }

    /* Temporarily bypass CPU to 24 MHz XTAL while reprogramming dividers */
    HW_CLKCTRL_CLKSEQ_SET(BM_CLKCTRL_CLKSEQ_BYPASS_CPU);
    ok = FALSE;
    for (poll = 0U; poll < 100000U; poll++)
    {
        if ((HW_CLKCTRL_CPU_RD() & BM_CLKCTRL_CPU_BUSY_REF_XTAL) == 0U)
        {
            ok = TRUE;
            break;
        }
    }
    if (!ok)
    {
        OALMSG(1, (L"[CLK] WARN: Timeout entering XTAL bypass, keeping EBOOT clocks\r\n"));
        return;
    }

    /* Gate FRAC0 byte 0 ONLY, write target CPUFRAC, snapshot STABLE, ungate */
    pFrac0Base = (volatile UINT8 *)pv_HWregCLKCTRL + 0x1B0U;
    pFrac0Base[4] = 0x80U;                      /* HW_CLKCTRL_FRAC0_SET byte 0: CLKGATECPU=1 */
    pFrac0Base[0] = (UINT8)(0x80U | targetFrac);
    prevStable    = HW_CLKCTRL_FRAC0_RD() & BM_CLKCTRL_FRAC0_CPU_STABLE;
    pFrac0Base[8] = 0x80U;                      /* HW_CLKCTRL_FRAC0_CLR byte 0: CLKGATECPU=0 */

    ok = FALSE;
    for (poll = 0U; poll < 100000U; poll++)
    {
        if ((HW_CLKCTRL_FRAC0_RD() & BM_CLKCTRL_FRAC0_CPU_STABLE) != prevStable)
        {
            ok = TRUE;
            break;
        }
    }
    if (!ok)
    {
        OALMSG(1, (L"[CLK] WARN: FRAC0 CPU_STABLE timeout (frac=%u), keeping XTAL bypass\r\n",
                   (UINT32)targetFrac));
        OALBspArgsInit();
        return;
    }

    /* Set HBUS = CPU / 3 (<= 151.6 MHz <= 160 MHz spec) BEFORE un-dividing CPU */
    HW_CLKCTRL_HBUS_WR(BF_CLKCTRL_HBUS_DIV(3));
    ok = FALSE;
    for (poll = 0U; poll < 100000U; poll++)
    {
        if ((HW_CLKCTRL_HBUS_RD() & BM_CLKCTRL_HBUS_ASM_BUSY) == 0U)
        {
            ok = TRUE;
            break;
        }
    }
    if (!ok)
    {
        OALMSG(1, (L"[CLK] WARN: HBUS ASM_BUSY timeout, keeping XTAL bypass\r\n"));
        OALBspArgsInit();
        return;
    }

    /* Set DIV_CPU = 1, keeping INTERRUPT_WAIT=1 and DIV_XTAL=1 */
    HW_CLKCTRL_CPU_WR(BF_CLKCTRL_CPU_DIV_CPU(1) |
                      BF_CLKCTRL_CPU_INTERRUPT_WAIT(1) |
                      BF_CLKCTRL_CPU_DIV_XTAL(1));
    ok = FALSE;
    for (poll = 0U; poll < 100000U; poll++)
    {
        if ((HW_CLKCTRL_CPU_RD() & BM_CLKCTRL_CPU_BUSY_REF_CPU) == 0U)
        {
            ok = TRUE;
            break;
        }
    }
    if (!ok)
    {
        OALMSG(1, (L"[CLK] WARN: CPU BUSY_REF_CPU timeout, keeping XTAL bypass\r\n"));
        OALBspArgsInit();
        return;
    }

    /* Switch CPU back from XTAL bypass to ref_cpu */
    HW_CLKCTRL_CLKSEQ_CLR(BM_CLKCTRL_CLKSEQ_BYPASS_CPU);
    for (poll = 0U; poll < 4096U; poll++)
    {
        (void)HW_CLKCTRL_CPU_RD();
    }

    OALMSG(1, (L"[CLK] CPU boost OK (VDDD=%umV, CPUFRAC=%u, HBUS=CPU/3)\r\n",
               vdddMv, (UINT32)targetFrac));

    /* Refresh shared DDK_CLK_CONFIG with updated CPU/HBUS frequencies */
    OALBspArgsInit();
}
#endif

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
#ifdef BRAIN_CPU_454MHZ
    BrainBoostCpuClock454MHz();
#endif
    OALBspArgsPrint();

    dwNKDrWatsonSize = 0;
    pOEMIsProcessorFeaturePresent = OALIsProcessorFeaturePresent;
    g_pOemGlobal->pfnHaltSystem = OEMHaltSystem;
    CEProcessorType = PROCESSOR_ARM920;

    OALCacheGlobalsInit();
    OALMSG(1, (L"[OAL] Cache L1I=%uB L1D=%uB\r\n",
               g_oalCacheInfo.L1ISize, g_oalCacheInfo.L1DSize));

#ifdef BRAIN_PERSISTENT_HIVE
    /* Preserve persistent Hive-Based Registry on external microSD (\Storage Card\System) */
    OALMSG(1, (L"[OAL] Persistent SD Hive mode enabled (clean boot skipped)\r\n"));
#else
    /* Start with a clean RAM filesystem/registry */
    NKForceCleanBoot();
#endif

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
