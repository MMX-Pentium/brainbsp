/*
 * MIT License - SHARP Brain CE 6.0 BSP (BRAINMX28)
 *
 * Clean-room TIMROT0 variable-tick system timer + safe software-backed RTC.
 *
 * Hardware safety invariants:
 *   - Uses TIMROT0 on 24 MHz XTAL / 2 = 12 MHz (12,000 ticks/ms).
 *   - Waits for SFTRST == 0 before clearing CLKGATE per i.MX28 RM.
 *   - NEVER calls PDK1_9 InitRTC() and NEVER writes HW_RTC_PERSISTENT0 or
 *     changes 32.768 kHz crystal selection (preserves stock SHARP boot flags).
 */

#pragma warning(push)
#pragma warning(disable: 4115 4201 4204 4214)
#include <windows.h>
#include <nkintr.h>
#include <ceddk.h>
#include <oal.h>
#pragma warning(pop)

#include "bsp.h"
#include "mx28_timrot.h"
#include "pwsh1_board.h"

/* Limit single variable-tick interval to 1 Gi ticks (~89 s at 12 MHz) */
#define BRAIN_TIM0_SPAN_CAP             0x40000000U
#define BRAIN_RTC_EPOCH_YEAR            2000U
#define BRAIN_RTC_EPOCH_DOW             6U   /* 2000-01-01 = Saturday */
#define BRAIN_RTC_MAX_YEAR              2135U
#define BRAIN_TIMROT_RST_POLL           100000U

/* i.MX28 RTC register offsets (PA 0x80056000) - NEVER touch PERSISTENT0! */
#define REG_RTC_CTRL                    0x000U
#define REG_RTC_CTRL_SET                0x004U
#define REG_RTC_CTRL_CLR                0x008U
#define REG_RTC_STAT                    0x010U
#define REG_RTC_SECONDS                 0x030U
#define RTC_CTRL_SFTRST                 0x80000000U
#define RTC_CTRL_CLKGATE                0x40000000U
#define RTC_CTRL_FORCE_UPDATE           0x00000020U  /* bit 5 (bit 4 is WATCHDOGEN!) */
#define RTC_STAT_NEW_REGS_MASK          0x0000FF00U
#define RTC_STAT_STALE_REGS_MASK        0x00FF0000U
#define RTC_SYNC_POLL_MAX               200000U

OAL_TIMER_STATE g_oalTimer;
PVOID pv_HWregTIMROT = NULL;

static volatile UINT32 s_tickAnchor = 0U;
static volatile UINT32 s_remTicks   = 0U;
static volatile BRAIN_BOOT_STATE *s_bootState = NULL;

/* Safe hardware RTC (read/write SECONDS only when already running) + TIMROT fallback */
static volatile UINT8 *s_rtcBase = NULL;
static BOOL s_hwRtcReady = FALSE;
static ULONGLONG s_rtcAnchorSec = 0ULL;
static UINT32 s_rtcMarkMs = 0U;

static __inline UINT32 RtcRd(UINT32 off)
{
    return *(volatile UINT32 *)(s_rtcBase + off);
}

static __inline VOID RtcWr(UINT32 off, UINT32 val)
{
    *(volatile UINT32 *)(s_rtcBase + off) = val;
}

static BOOL BrainHwRtcReadSec(UINT32 *pSec)
{
    UINT32 s1 = 0U, s2 = 0U, tries;
    if (!s_hwRtcReady || s_rtcBase == NULL || pSec == NULL)
    {
        return FALSE;
    }
    for (tries = 0U; tries < 16U; tries++)
    {
        s1 = RtcRd(REG_RTC_SECONDS);
        s2 = RtcRd(REG_RTC_SECONDS);
        if (s1 == s2)
        {
            *pSec = s1;
            return TRUE;
        }
    }
    *pSec = s2;
    return TRUE;
}

static BOOL BrainHwRtcWriteSec(UINT32 sec)
{
    UINT32 poll;
    BOOL prevIrq;
    if (!s_hwRtcReady || s_rtcBase == NULL)
    {
        return FALSE;
    }

    prevIrq = INTERRUPTS_ENABLE(FALSE);
    for (poll = 0U; poll < RTC_SYNC_POLL_MAX; poll++)
    {
        if ((RtcRd(REG_RTC_STAT) & RTC_STAT_NEW_REGS_MASK) == 0U)
        {
            break;
        }
    }
    if ((RtcRd(REG_RTC_STAT) & RTC_STAT_NEW_REGS_MASK) != 0U)
    {
        INTERRUPTS_ENABLE(prevIrq);
        return FALSE;
    }

    RtcWr(REG_RTC_SECONDS, sec);
    for (poll = 0U; poll < RTC_SYNC_POLL_MAX; poll++)
    {
        if ((RtcRd(REG_RTC_STAT) & RTC_STAT_NEW_REGS_MASK) == 0U)
        {
            break;
        }
    }
    if ((RtcRd(REG_RTC_STAT) & RTC_STAT_NEW_REGS_MASK) != 0U)
    {
        INTERRUPTS_ENABLE(prevIrq);
        return FALSE;
    }
    RtcWr(REG_RTC_CTRL_SET, RTC_CTRL_FORCE_UPDATE);
    RtcWr(REG_RTC_CTRL_CLR, RTC_CTRL_FORCE_UPDATE);
    for (poll = 0U; poll < RTC_SYNC_POLL_MAX; poll++)
    {
        if ((RtcRd(REG_RTC_STAT) & RTC_STAT_STALE_REGS_MASK) == 0U)
        {
            break;
        }
    }
    if ((RtcRd(REG_RTC_STAT) & RTC_STAT_STALE_REGS_MASK) != 0U)
    {
        INTERRUPTS_ENABLE(prevIrq);
        return FALSE;
    }
    INTERRUPTS_ENABLE(prevIrq);
    return TRUE;
}

static VOID BrainHwRtcProbe(VOID)
{
    UINT32 ctrl, stat, sec;

    s_hwRtcReady = FALSE;
    s_rtcBase = (volatile UINT8 *)OALPAtoUA(CSP_BASE_REG_PA_RTC);
    if (s_rtcBase == NULL)
    {
        return;
    }

    ctrl = RtcRd(REG_RTC_CTRL);
    stat = RtcRd(REG_RTC_STAT);
    if ((ctrl & (RTC_CTRL_SFTRST | RTC_CTRL_CLKGATE)) != 0U)
    {
        OALMSG(1, (L"[RTC] HW RTC gated/reset (CTRL=0x%08X), using soft RTC\r\n", ctrl));
        return;
    }

    sec = RtcRd(REG_RTC_SECONDS);
    s_hwRtcReady = TRUE;
    if (sec >= 86400U)
    {
        /* Stock SHARP/CE6 i.MX28 RTC uses 1-based days since 2000-01-01 (day 1 = 86400s) */
        s_rtcAnchorSec = (ULONGLONG)(sec - 86400U);
        s_rtcMarkMs    = 0U;
    }
    OALMSG(1, (L"[RTC] Safe HW RTC ready (CTRL=0x%08X STAT=0x%08X SEC=%u)\r\n",
               ctrl, stat, sec));
}

static const UINT8 s_monthLen[12] = {31,28,31,30,31,30,31,31,30,31,30,31};

extern VOID OALCPUEnterWFI(VOID);

static BOOL BrainIsLeap(UINT32 yr)
{
    return (((yr % 4U) == 0U) && (((yr % 100U) != 0U) || ((yr % 400U) == 0U))) ? TRUE : FALSE;
}

static UINT32 BrainMonthDays(UINT32 yr, UINT32 mo)
{
    if (mo == 2U && BrainIsLeap(yr))
    {
        return 29U;
    }
    if (mo < 1U || mo > 12U)
    {
        return 31U;
    }
    return (UINT32)s_monthLen[mo - 1U];
}

static VOID ProgramNextMatch(UINT32 spanTicks)
{
    UINT32 curHw, target;

    curHw  = HW_TIMROT_RUNNING_COUNTn_RD(TIMER0);
    target = s_tickAnchor - spanTicks + s_remTicks;

    /* Ensure match target stays safely ahead of current down-counter */
    if ((INT32)((curHw - target) - g_oalTimer.countsMargin) < 0)
    {
        target = curHw - g_oalTimer.countsMargin;
    }

    BF_CLRn(TIMROT_TIMCTRLn, TIMER0, IRQ);
    HW_TIMROT_MATCH_COUNTn_WR(TIMER0, target);
}

INT32 OALTimerCountsSinceSysTick(VOID)
{
    return (INT32)(s_tickAnchor - HW_TIMROT_RUNNING_COUNTn_RD(TIMER0));
}

BOOL OALTimerQueryPerformanceFrequency(LARGE_INTEGER *pFrequency)
{
    if (pFrequency == NULL)
    {
        return FALSE;
    }
    pFrequency->HighPart = 0;
    pFrequency->LowPart  = g_oalTimer.countsPerMSec * 1000U;
    return TRUE;
}

BOOL OALTimerQueryPerformanceCounter(LARGE_INTEGER *pCounter)
{
    UINT64 snapTotal;
    INT32 snapDelta;

    if (pCounter == NULL)
    {
        return FALSE;
    }
    do
    {
        snapTotal = g_oalTimer.curCounts;
        snapDelta = OALTimerCountsSinceSysTick();
    } while (snapTotal != g_oalTimer.curCounts);

    pCounter->QuadPart = (ULONGLONG)((INT64)snapTotal + (INT64)snapDelta);
    return TRUE;
}

VOID OALTimerUpdateRescheduleTime(DWORD targetMs)
{
    BOOL prevIrq;
    UINT32 nowMs, reqMs, reqTicks;
    INT32 leftTicks;

    prevIrq = INTERRUPTS_ENABLE(FALSE);

    nowMs = CurMSec;
    if (targetMs != (nowMs + g_oalTimer.actualMSecPerSysTick))
    {
        leftTicks = (INT32)g_oalTimer.actualCountsPerSysTick - OALTimerCountsSinceSysTick();
        if (leftTicks >= (INT32)g_oalTimer.countsPerMSec)
        {
            if ((INT32)(targetMs - nowMs) <= 0)
            {
                reqMs = 0U;
            }
            else
            {
                reqMs = targetMs - nowMs;
                if (reqMs > g_oalTimer.maxPeriodMSec)
                {
                    reqMs = g_oalTimer.maxPeriodMSec;
                }
            }
            reqTicks = reqMs * g_oalTimer.countsPerMSec;
            g_oalTimer.actualMSecPerSysTick   = reqMs;
            g_oalTimer.actualCountsPerSysTick = reqTicks;
            ProgramNextMatch(reqTicks);
        }
    }

    INTERRUPTS_ENABLE(prevIrq);
}

BOOL OALTimerInit(UINT32 msecPerSysTick, UINT32 countsPerMSec, UINT32 countsMargin)
{
    UINT32 irq, sysIntr, baseSpan, poll;

    if (countsPerMSec == 0U || msecPerSysTick == 0U)
    {
        return FALSE;
    }

    baseSpan = countsPerMSec * msecPerSysTick;

    g_oalTimer.countsPerMSec          = countsPerMSec;
    g_oalTimer.countsMargin           = countsMargin;
    g_oalTimer.msecPerSysTick         = msecPerSysTick;
    g_oalTimer.actualMSecPerSysTick   = msecPerSysTick;
    g_oalTimer.countsPerSysTick       = baseSpan;
    g_oalTimer.actualCountsPerSysTick = baseSpan;
    g_oalTimer.curCounts              = 0ULL;
    g_oalTimer.maxPeriodMSec          = BRAIN_TIM0_SPAN_CAP / countsPerMSec;

    idleconv     = countsPerMSec;
    curridlehigh = 0U;
    curridlelow  = 0U;

    pOEMUpdateRescheduleTime   = OALTimerUpdateRescheduleTime;
    pQueryPerformanceFrequency = OALTimerQueryPerformanceFrequency;
    pQueryPerformanceCounter   = OALTimerQueryPerformanceCounter;

    pv_HWregTIMROT = (PVOID)OALPAtoUA(CSP_BASE_REG_PA_TIMROT);
    s_bootState    = (volatile BRAIN_BOOT_STATE *)OALPAtoVA(PWSH1_BOOT_STATE_PA, FALSE);
    if (pv_HWregTIMROT == NULL)
    {
        OALMSG(1, (L"[TIM] ERROR: TIMROT VA map failed\r\n"));
        return FALSE;
    }
    if (s_bootState != NULL)
    {
        s_bootState->timerIrqCount = 0U;
    }

    irq = IRQ_TIMER0;
    sysIntr = OALIntrRequestSysIntr(1U, &irq, OAL_INTR_FORCE_STATIC);
    if (sysIntr == (UINT32)SYSINTR_UNDEFINED)
    {
        OALMSG(1, (L"[TIM] ERROR: TIMER0 SYSINTR alloc failed\r\n"));
        return FALSE;
    }

    /* Bring TIMROT out of soft-reset first, wait for SFTRST==0, then ungate clock */
    BF_CLR(TIMROT_ROTCTRL, SFTRST);
    for (poll = 0U; poll < BRAIN_TIMROT_RST_POLL; poll++)
    {
        if ((HW_TIMROT_ROTCTRL_RD() & BM_TIMROT_ROTCTRL_SFTRST) == 0U)
        {
            break;
        }
    }
    BF_CLR(TIMROT_ROTCTRL, CLKGATE);

    /* Configure TIMER0: 24 MHz XTAL / 2 = 12 MHz free-running down-counter in match mode */
    BF_WRn(TIMROT_TIMCTRLn, TIMER0, IRQ_EN,     TIMER_INTERRUPT_DISABLE);
    BF_WRn(TIMROT_TIMCTRLn, TIMER0, POLARITY,   TIMER_INPUT_POLARITY_NO_CHANGE);
    BF_WRn(TIMROT_TIMCTRLn, TIMER0, UPDATE,     TIMER_UPDATE_RUNNING_COUNT_OFF);
    BF_WRn(TIMROT_TIMCTRLn, TIMER0, RELOAD,     TIMER_RELOAD_RUNNING_COUNT_OFF);
    BF_WRn(TIMROT_TIMCTRLn, TIMER0, PRESCALE,   DIVIDE_BY_2);
    BF_WRn(TIMROT_TIMCTRLn, TIMER0, SELECT,     TIMER_SELECT_TICK_ALWAYS);
    BF_WRn(TIMROT_TIMCTRLn, TIMER0, MATCH_MODE, TIMER_MATCH_MODE_ENABLE);

    s_tickAnchor = HW_TIMROT_RUNNING_COUNTn_RD(TIMER0);
    s_remTicks   = 0U;
    ProgramNextMatch(baseSpan);

    if (!OEMInterruptEnable(sysIntr, NULL, 0U))
    {
        OALMSG(1, (L"[TIM] ERROR: TIMER0 interrupt enable failed\r\n"));
        return FALSE;
    }

    BF_CLRn(TIMROT_TIMCTRLn, TIMER0, IRQ);
    BF_WRn(TIMROT_TIMCTRLn, TIMER0, IRQ_EN, TIMER_INTERRUPT_ENABLE);

    /* Default software RTC to 2026-01-01 00:00:00, then probe live HW RTC (read-only) */
    s_rtcAnchorSec = 9497ULL * 86400ULL;
    s_rtcMarkMs    = 0U;
    BrainHwRtcProbe();

    OALMSG(1, (L"[TIM] TIMROT0 active (12MHz, %u ticks/ms, sysIntr=%u)\r\n",
               countsPerMSec, sysIntr));
    return TRUE;
}

UINT32 OALTimerIntrHandler(VOID)
{
    UINT32 retSysIntr = SYSINTR_NOP;
    UINT32 elapsedTicks, totalTicks, elapsedMs;
    INT32 remainMs;

    elapsedTicks = (UINT32)OALTimerCountsSinceSysTick();
    g_oalTimer.curCounts += elapsedTicks;

    totalTicks = elapsedTicks + s_remTicks;
    elapsedMs  = totalTicks / g_oalTimer.countsPerMSec;
    CurMSec   += elapsedMs;
    s_remTicks = totalTicks - (elapsedMs * g_oalTimer.countsPerMSec);
    s_tickAnchor -= elapsedTicks;

    if (s_bootState != NULL)
    {
        s_bootState->timerIrqCount++;
    }

    remainMs = (INT32)(dwReschedTime - CurMSec);
    if (remainMs <= 0)
    {
        retSysIntr = SYSINTR_RESCHED;
        g_oalTimer.actualMSecPerSysTick   = g_oalTimer.maxPeriodMSec;
        g_oalTimer.actualCountsPerSysTick = g_oalTimer.maxPeriodMSec * g_oalTimer.countsPerMSec;
    }
    else if ((UINT32)remainMs < g_oalTimer.actualMSecPerSysTick)
    {
        g_oalTimer.actualMSecPerSysTick   = (UINT32)remainMs;
        g_oalTimer.actualCountsPerSysTick = (UINT32)remainMs * g_oalTimer.countsPerMSec;
    }

    ProgramNextMatch(g_oalTimer.actualCountsPerSysTick);
    return retSysIntr;
}

UINT32 OEMGetTickCount(VOID)
{
    UINT32 anchorSnap, msSnap, remSnap;
    INT32 deltaSnap;

    do
    {
        anchorSnap = s_tickAnchor;
        msSnap     = CurMSec;
        remSnap    = s_remTicks;
        deltaSnap  = OALTimerCountsSinceSysTick();
    } while (anchorSnap != s_tickAnchor);

    return msSnap + ((remSnap + (UINT32)deltaSnap) / g_oalTimer.countsPerMSec);
}

VOID OEMIdle(DWORD idleParam)
{
    INT32 t0, t1, slept;
    ULARGE_INTEGER acc;

    UNREFERENCED_PARAMETER(idleParam);

    t0 = OALTimerCountsSinceSysTick();
    OALCPUEnterWFI();
    t1 = OALTimerCountsSinceSysTick();

    slept = t1 - t0;
    if (slept > 0)
    {
        acc.LowPart  = curridlelow;
        acc.HighPart = curridlehigh;
        acc.QuadPart += (ULONGLONG)(UINT32)slept;
        curridlelow  = acc.LowPart;
        curridlehigh = acc.HighPart;
    }
}

/* Safe HW RTC (HW_RTC_SECONDS only, NEVER touches PERSISTENT0) with TIMROT fallback */
BOOL OEMGetRealTime(SYSTEMTIME *pTime)
{
    UINT32 nowMs, deltaMs, hwSec = 0U;
    ULONGLONG sec;
    UINT32 days, yr, mo, mdays;

    if (pTime == NULL)
    {
        return FALSE;
    }

    if (BrainHwRtcReadSec(&hwSec) && hwSec >= 86400U)
    {
        /* Compatible with CE6/PDK1_9 1-based day offset from 2000-01-01 */
        sec = (ULONGLONG)(hwSec - 86400U);
        pTime->wMilliseconds = 0U;
    }
    else
    {
        nowMs   = OEMGetTickCount();
        deltaMs = nowMs - s_rtcMarkMs;
        sec     = s_rtcAnchorSec + (ULONGLONG)(deltaMs / 1000U);
        pTime->wMilliseconds = (WORD)(deltaMs % 1000U);
    }

    pTime->wSecond = (WORD)(sec % 60U);
    sec /= 60U;
    pTime->wMinute = (WORD)(sec % 60U);
    sec /= 60U;
    pTime->wHour   = (WORD)(sec % 24U);
    days = (UINT32)(sec / 24U);

    pTime->wDayOfWeek = (WORD)((days + BRAIN_RTC_EPOCH_DOW) % 7U);

    yr = BRAIN_RTC_EPOCH_YEAR;
    for (;;)
    {
        UINT32 ydays = BrainIsLeap(yr) ? 366U : 365U;
        if (days < ydays)
        {
            break;
        }
        days -= ydays;
        yr++;
    }

    mo = 1U;
    for (;;)
    {
        mdays = BrainMonthDays(yr, mo);
        if (days < mdays)
        {
            break;
        }
        days -= mdays;
        mo++;
    }

    pTime->wYear  = (WORD)yr;
    pTime->wMonth = (WORD)mo;
    pTime->wDay   = (WORD)(days + 1U);
    return TRUE;
}

BOOL OEMSetRealTime(LPSYSTEMTIME pTime)
{
    UINT32 yr, mo, days;
    ULONGLONG newSec;

    if (pTime == NULL || pTime->wYear < BRAIN_RTC_EPOCH_YEAR ||
        pTime->wYear > BRAIN_RTC_MAX_YEAR ||
        pTime->wMonth < 1U || pTime->wMonth > 12U)
    {
        return FALSE;
    }
    if (pTime->wDay < 1U || pTime->wDay > BrainMonthDays(pTime->wYear, pTime->wMonth))
    {
        return FALSE;
    }
    if (pTime->wHour > 23U || pTime->wMinute > 59U || pTime->wSecond > 59U)
    {
        return FALSE;
    }

    days = 0U;
    for (yr = BRAIN_RTC_EPOCH_YEAR; yr < pTime->wYear; yr++)
    {
        days += BrainIsLeap(yr) ? 366U : 365U;
    }
    for (mo = 1U; mo < pTime->wMonth; mo++)
    {
        days += BrainMonthDays(pTime->wYear, mo);
    }
    days += (UINT32)(pTime->wDay - 1U);

    newSec = ((ULONGLONG)days * 86400ULL) +
             ((ULONGLONG)pTime->wHour * 3600ULL) +
             ((ULONGLONG)pTime->wMinute * 60ULL) +
             (ULONGLONG)pTime->wSecond;

    s_rtcAnchorSec = newSec;
    s_rtcMarkMs    = OEMGetTickCount();

    /* Persist to HW_RTC_SECONDS (1-based day offset matching stock SHARP/CE6) */
    if (s_hwRtcReady && (newSec + 86400ULL) <= 0xFFFFFFFFULL)
    {
        (void)BrainHwRtcWriteSec((UINT32)(newSec + 86400ULL));
    }
    return TRUE;
}

BOOL OEMSetAlarmTime(LPSYSTEMTIME pTime)
{
    UNREFERENCED_PARAMETER(pTime);
    return TRUE;
}

BOOL OALIoCtlHalInitRTC(UINT32 code, VOID *pInpBuffer, UINT32 inpSize,
                        VOID *pOutBuffer, UINT32 outSize, UINT32 *pOutSize)
{
    SYSTEMTIME cur;
    UNREFERENCED_PARAMETER(code);
    UNREFERENCED_PARAMETER(pOutBuffer);
    UNREFERENCED_PARAMETER(outSize);

    if (pOutSize != NULL)
    {
        *pOutSize = 0U;
    }
    if (pInpBuffer == NULL || inpSize < sizeof(SYSTEMTIME))
    {
        return FALSE;
    }

    /* Preserve valid persistent hardware RTC time (year >= 2006) across reboots.
     * Verify HW_RTC_SECONDS directly so the 2026 soft fallback is never mistaken
     * for a valid hardware clock after cold battery loss. */
    memset(&cur, 0, sizeof(cur));
    {
        UINT32 hwSec = 0U;
        if (BrainHwRtcReadSec(&hwSec) && hwSec >= 86400U &&
            OEMGetRealTime(&cur) && cur.wYear >= 2006U && cur.wYear <= BRAIN_RTC_MAX_YEAR)
        {
            return TRUE;
        }
    }
    return OEMSetRealTime((LPSYSTEMTIME)pInpBuffer);
}
