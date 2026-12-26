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
#define BRAIN_TIMROT_RST_POLL           100000U

OAL_TIMER_STATE g_oalTimer;
PVOID pv_HWregTIMROT = NULL;

static volatile UINT32 s_tickAnchor = 0U;
static volatile UINT32 s_remTicks   = 0U;
static volatile BRAIN_BOOT_STATE *s_bootState = NULL;

/* Software RTC state: seconds since 2000-01-01 00:00:00 at s_rtcMarkMs */
static ULONGLONG s_rtcAnchorSec = 0ULL;
static UINT32 s_rtcMarkMs = 0U;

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

    /* Default software RTC to 2026-01-01 00:00:00 (26 years from 2000 = 9497 days) */
    s_rtcAnchorSec = 9497ULL * 86400ULL;
    s_rtcMarkMs    = 0U;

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

/* Software-backed RTC supporting years >= 2000 (compatible with CE6 2006 InitRTC) */
BOOL OEMGetRealTime(SYSTEMTIME *pTime)
{
    UINT32 nowMs, deltaMs;
    ULONGLONG sec;
    UINT32 days, yr, mo, mdays;

    if (pTime == NULL)
    {
        return FALSE;
    }

    nowMs   = OEMGetTickCount();
    deltaMs = nowMs - s_rtcMarkMs;
    sec     = s_rtcAnchorSec + (ULONGLONG)(deltaMs / 1000U);

    pTime->wMilliseconds = (WORD)(deltaMs % 1000U);
    pTime->wSecond       = (WORD)(sec % 60U);
    sec /= 60U;
    pTime->wMinute       = (WORD)(sec % 60U);
    sec /= 60U;
    pTime->wHour         = (WORD)(sec % 24U);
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

    if (pTime == NULL || pTime->wYear < BRAIN_RTC_EPOCH_YEAR ||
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

    s_rtcAnchorSec = ((ULONGLONG)days * 86400ULL) +
                     ((ULONGLONG)pTime->wHour * 3600ULL) +
                     ((ULONGLONG)pTime->wMinute * 60ULL) +
                     (ULONGLONG)pTime->wSecond;
    s_rtcMarkMs    = OEMGetTickCount();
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
    return OEMSetRealTime((LPSYSTEMTIME)pInpBuffer);
}
