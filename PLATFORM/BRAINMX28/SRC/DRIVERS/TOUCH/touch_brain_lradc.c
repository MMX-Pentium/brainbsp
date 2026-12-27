/*
 * MIT License - SHARP Brain CE 6.0 BSP (BRAINMX28)
 *
 * Clean-room single-IRQ 4-wire resistive touch PDD for NXP i.MX28 LRADC,
 * including PW-SH1 right-hand bezel touch soft-button decoding.
 *
 * Architecture:
 *   - Links only with CE 6.0 standard tchmdd.lib + tch_cal.lib (no PDK1_9
 *     dual-IRQ lradc_touch library and no lradc.dll IOCTL indirection).
 *   - Uses ONE SYSINTR (gIntrTouch = IRQ_LRADC_TOUCH [10], gIntrTouchChanged =
 *     SYSINTR_NOP) + tchmdd's gdwTouchIstTimeout (INFINITE when pen up, 15 ms
 *     when pen down). Eliminates dual-IRQ race/deadlock and busy-wait starvation.
 *   - Hardware facts (MCIMX28RM / PW-SH1 4-wire touchscreen):
 *       * X-plate drive: XPULSW=1 (X+ -> VDD), XNURSW=2 (X- -> GND), read CH3 (YP)
 *       * Y-plate drive: YPLLSW=1 (Y+ -> VDD), YNLRSW=1 (Y- -> GND), read CH2 (XP)
 *       * Pen-down detect: TOUCH_DETECT_ENABLE=1, poll HW_LRADC_STATUS.TOUCH_DETECT_RAW
 *       * Glass layout: Left ~88% is 800x480 active LCD (rawX < SoftKeyRawXMin);
 *         Right ~12% is 7 printed vertical bezel touch soft-buttons (top -> bottom):
 *         HOME (VK_LWIN), Big (VK_PRIOR), Small (VK_NEXT), OK (VK_RETURN),
 *         Back (VK_ESCAPE), Tools (VK_APPS), Function (VK_KANJI / IME toggle).
 *   - Soft-button keybd_event() injection runs on a dedicated normal-priority
 *     worker thread outside tchmdd's csMutex to avoid any GWES lock inversion.
 */

#pragma warning(push)
#pragma warning(disable: 4100 4115 4127 4201 4204 4214)
#include <windows.h>
#include <ceddk.h>
#include <nkintr.h>
#include <tchddsi.h>
#pragma warning(pop)

#include "bsp.h"
#include "pwsh1_board.h"

#define PWSH1_TOUCH_SCREEN_W        800
#define PWSH1_TOUCH_SCREEN_H        480
#define PWSH1_TOUCH_POLL_MS         15U
#define PWSH1_TOUCH_LID_POLL_MS     250U
#define PWSH1_TOUCH_SETTLE_MS       3U
#define PWSH1_TOUCH_POST_SETTLE_MS  1U
#define PWSH1_TOUCH_MEDIAN_SAMPLES  7U
#define PWSH1_TOUCH_CONV_POLL_MAX   2000U

/* PW-SH1 right-hand bezel touch soft-button defaults (12-bit LRADC raw counts) */
#define PWSH1_SOFTKEY_DEFAULT_XMIN  3600U
#define PWSH1_SOFTKEY_DEFAULT_YTOP  3850U
#define PWSH1_SOFTKEY_DEFAULT_YBOT  250U
#define PWSH1_SOFTKEY_COUNT         7U
#define PWSH1_SOFTKEY_QUEUE_SIZE    16U
#define PWSH1_LRADC_RST_POLL_MAX    100000U
/* Touch virtual channels 2..5 in HW_LRADC_DELAYn.TRIGGER_LRADCS (bits 26..29) */
#define DELAY_TRIGGER_TOUCH_MASK    0x3C000000U

/* i.MX28 LRADC register offsets (PA 0x80050000) */
#define REG_LRADC_CTRL0             0x000U
#define REG_LRADC_CTRL0_SET         0x004U
#define REG_LRADC_CTRL0_CLR         0x008U
#define REG_LRADC_CTRL1             0x010U
#define REG_LRADC_CTRL1_SET         0x014U
#define REG_LRADC_CTRL1_CLR         0x018U
#define REG_LRADC_CTRL2_CLR         0x028U
#define REG_LRADC_CTRL3_SET         0x034U
#define REG_LRADC_CTRL3_CLR         0x038U
#define REG_LRADC_STATUS            0x040U
#define REG_LRADC_CH(n)             (0x050U + ((n) * 0x10U))
#define REG_LRADC_CH_CLR(n)         (0x058U + ((n) * 0x10U))
#define REG_LRADC_DELAY_CLR(n)      (0x0D8U + ((n) * 0x10U))
#define REG_LRADC_CTRL4_SET         0x144U
#define REG_LRADC_CTRL4_CLR         0x148U

/* HW_LRADC_CTRL0 bitmasks */
#define CTRL0_SFTRST                0x80000000U
#define CTRL0_CLKGATE               0x40000000U
#define CTRL0_ONCHIP_GROUNDREF      0x04000000U
#define CTRL0_TOUCH_DETECT_ENABLE   0x00800000U
#define CTRL0_TOUCH_SCREEN_TYPE     0x00400000U
#define CTRL0_YNLRSW                0x00200000U  /* Y- -> GND (4-wire) */
#define CTRL0_YPLLSW_VDD            0x00080000U  /* YPLLSW = 1 (Y+ -> VDD) */
#define CTRL0_YPLLSW_MASK           0x00180000U
#define CTRL0_XNURSW_GND            0x00040000U  /* XNURSW = 2 (X- -> GND) */
#define CTRL0_XNURSW_MASK           0x00060000U
#define CTRL0_XPULSW                0x00010000U  /* X+ -> VDD (4-wire) */
#define CTRL0_ALL_PLATES            (CTRL0_YNLRSW | CTRL0_YPLLSW_MASK | CTRL0_XNURSW_MASK | CTRL0_XPULSW)
#define CTRL0_X_DRIVE               (CTRL0_XPULSW | CTRL0_XNURSW_GND)
#define CTRL0_Y_DRIVE               (CTRL0_YPLLSW_VDD | CTRL0_YNLRSW)

/* HW_LRADC_CTRL1 bitmasks */
#define CTRL1_TOUCH_DETECT_IRQ_EN   0x01000000U
#define CTRL1_TOUCH_DETECT_IRQ      0x00000100U
#define CTRL1_CH_IRQ_EN(ch)         (1U << (16U + (ch)))
#define CTRL1_CH_IRQ(ch)            (1U << (ch))

/* HW_LRADC_CTRL2 / CTRL3 / CTRL4 / STATUS */
#define CTRL2_DIV2_CH2_TO_5         0x3C000000U
#define CTRL3_CYCLE_TIME_MASK       0x00000300U  /* 0 = 6 MHz */
#define CTRL3_FORCE_ANALOG_PWUP     0x00800000U
#define CTRL3_FORCE_ANALOG_PWDN     0x00400000U
#define CTRL4_CH2_TO_5_MASK         0x00FFFF00U
#define CTRL4_CH2_TO_5_ID           0x00543200U  /* CH2=XP, CH3=YP, CH4=XM, CH5=YM */
#define STATUS_TOUCH_DETECT_RAW     0x00000001U

#define LRADC_CH_XP                 2U
#define LRADC_CH_YP                 3U

typedef struct _BRAIN_SOFTKEY_DEF {
    BYTE  vk;
    DWORD flags;
} BRAIN_SOFTKEY_DEF;

typedef struct _BRAIN_SOFTKEY_EV {
    BYTE  vk;
    DWORD flags;
} BRAIN_SOFTKEY_EV;

/* Top-to-bottom PW-SH1 right bezel touch buttons */
static const BRAIN_SOFTKEY_DEF s_bezelButtons[PWSH1_SOFTKEY_COUNT] = {
    { VK_LWIN,   KEYEVENTF_EXTENDEDKEY }, /* 0: HOME     -> Start Menu */
    { VK_PRIOR,  KEYEVENTF_EXTENDEDKEY }, /* 1: Big (A+) -> Page Up */
    { VK_NEXT,   KEYEVENTF_EXTENDEDKEY }, /* 2: Small(A-)-> Page Down */
    { VK_RETURN, 0                     }, /* 3: Enter/OK -> Return */
    { VK_ESCAPE, 0                     }, /* 4: Back     -> Escape */
    { VK_APPS,   KEYEVENTF_EXTENDEDKEY }, /* 5: Tools    -> Context Menu */
    { VK_KANJI,  0                     }  /* 6: Function -> IME 3.1 Toggle */
};

/* Globals required by tchmdd.lib */
const int MIN_CAL_COUNT = 5;
DWORD gIntrTouch        = (DWORD)SYSINTR_UNDEFINED;
DWORD gIntrTouchChanged = (DWORD)SYSINTR_NOP;
extern DWORD gdwTouchIstTimeout;

static volatile UINT32 *s_pLradc = NULL;
static BOOL   s_penDown          = FALSE;
static BOOL   s_debounced        = FALSE;
static volatile BOOL   s_poweredOff = FALSE;
static volatile UINT32 s_powerGen   = 0U;
static INT    s_sampleRateHigh   = 1;
static HANDLE s_hLidClosedEvent  = NULL;

static BOOL IsLidClosed(VOID)
{
    return (s_hLidClosedEvent != NULL &&
            WaitForSingleObject(s_hLidClosedEvent, 0) == WAIT_OBJECT_0) ? TRUE : FALSE;
}

/* Bezel soft-button state & registry-tunable bounds */
static BOOL   s_softKeyEnable    = TRUE;
static UINT32 s_softKeyRawXMin   = PWSH1_SOFTKEY_DEFAULT_XMIN;
static UINT32 s_softKeyRawYTop   = PWSH1_SOFTKEY_DEFAULT_YTOP;
static UINT32 s_softKeyRawYBot   = PWSH1_SOFTKEY_DEFAULT_YBOT;
static BOOL   s_softKeyActive    = FALSE;
static BYTE   s_softKeyVk        = 0;
static DWORD  s_softKeyFlags     = 0;

/* Async soft-key injector queue (keeps keybd_event out of tchmdd csMutex) */
static CRITICAL_SECTION s_skCs;
static BOOL             s_skCsInit    = FALSE;
static HANDLE           s_hSkEvent    = NULL;
static HANDLE           s_hSkStop     = NULL;
static HANDLE           s_hSkThread   = NULL;
static BRAIN_SOFTKEY_EV s_skQueue[PWSH1_SOFTKEY_QUEUE_SIZE];
static UINT32           s_skHead      = 0U;
static UINT32           s_skTail      = 0U;

static __inline UINT32 LradcRd(UINT32 off)
{
    return s_pLradc[off >> 2];
}

static __inline VOID LradcWr(UINT32 off, UINT32 val)
{
    s_pLradc[off >> 2] = val;
}

static VOID LoadSoftKeyConfig(VOID)
{
    HKEY hKey = NULL;
    DWORD val = 0;
    DWORD cb = sizeof(DWORD);
    DWORD type = 0;

    s_softKeyEnable  = TRUE;
    s_softKeyRawXMin = PWSH1_SOFTKEY_DEFAULT_XMIN;
    s_softKeyRawYTop = PWSH1_SOFTKEY_DEFAULT_YTOP;
    s_softKeyRawYBot = PWSH1_SOFTKEY_DEFAULT_YBOT;

    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"HARDWARE\\DEVICEMAP\\TOUCH", 0, 0, &hKey) != ERROR_SUCCESS)
    {
        return;
    }

    cb = sizeof(DWORD);
    if (RegQueryValueExW(hKey, L"SoftKeyEnable", NULL, &type, (LPBYTE)&val, &cb) == ERROR_SUCCESS &&
        type == REG_DWORD)
    {
        s_softKeyEnable = (val != 0U) ? TRUE : FALSE;
    }

    cb = sizeof(DWORD);
    if (RegQueryValueExW(hKey, L"SoftKeyRawXMin", NULL, &type, (LPBYTE)&val, &cb) == ERROR_SUCCESS &&
        type == REG_DWORD && val >= 2000U && val <= 4050U)
    {
        s_softKeyRawXMin = val;
    }

    cb = sizeof(DWORD);
    if (RegQueryValueExW(hKey, L"SoftKeyRawYTop", NULL, &type, (LPBYTE)&val, &cb) == ERROR_SUCCESS &&
        type == REG_DWORD && val >= 2000U && val <= 4095U)
    {
        s_softKeyRawYTop = val;
    }

    cb = sizeof(DWORD);
    if (RegQueryValueExW(hKey, L"SoftKeyRawYBot", NULL, &type, (LPBYTE)&val, &cb) == ERROR_SUCCESS &&
        type == REG_DWORD && val <= 2000U)
    {
        s_softKeyRawYBot = val;
    }

    RegCloseKey(hKey);

    if (s_softKeyRawYTop <= (s_softKeyRawYBot + 140U))
    {
        s_softKeyRawYTop = PWSH1_SOFTKEY_DEFAULT_YTOP;
        s_softKeyRawYBot = PWSH1_SOFTKEY_DEFAULT_YBOT;
    }
}

static VOID EnqueueSoftKey(BYTE vk, DWORD flags)
{
    UINT32 nextHead;

    if (!s_skCsInit || s_hSkEvent == NULL || vk == 0)
    {
        return;
    }

    EnterCriticalSection(&s_skCs);
    nextHead = (s_skHead + 1U) % PWSH1_SOFTKEY_QUEUE_SIZE;
    if (nextHead != s_skTail)
    {
        s_skQueue[s_skHead].vk    = vk;
        s_skQueue[s_skHead].flags = flags;
        s_skHead = nextHead;
    }
    LeaveCriticalSection(&s_skCs);

    SetEvent(s_hSkEvent);
}

static VOID DrainSoftKeyQueue(VOID)
{
    for (;;)
    {
        BRAIN_SOFTKEY_EV ev;
        BOOL hasEv = FALSE;

        ev.vk    = 0;
        ev.flags = 0;

        EnterCriticalSection(&s_skCs);
        if (s_skTail != s_skHead)
        {
            ev = s_skQueue[s_skTail];
            s_skTail = (s_skTail + 1U) % PWSH1_SOFTKEY_QUEUE_SIZE;
            hasEv = TRUE;
        }
        LeaveCriticalSection(&s_skCs);

        if (!hasEv)
        {
            break;
        }
        keybd_event(ev.vk, 0, ev.flags, 0);
    }
}

static DWORD WINAPI SoftKeyWorkerProc(LPVOID lpParam)
{
    HANDLE handles[2];
    UNREFERENCED_PARAMETER(lpParam);

    handles[0] = s_hSkStop;
    handles[1] = s_hSkEvent;

    for (;;)
    {
        DWORD waitRes = WaitForMultipleObjects(2, handles, FALSE, INFINITE);
        if (waitRes == WAIT_OBJECT_0)
        {
            /* Drain any pending KEYUP events before exiting so no key stays stuck */
            DrainSoftKeyQueue();
            break;
        }
        if (waitRes == WAIT_FAILED)
        {
            Sleep(50);
            continue;
        }
        if (waitRes != (WAIT_OBJECT_0 + 1))
        {
            continue;
        }

        DrainSoftKeyQueue();
    }

    return 0;
}

static UINT32 MapRawYToBezelButton(UINT32 rawY)
{
    UINT32 span, idx;

    if (rawY >= s_softKeyRawYTop)
    {
        return 0U;
    }
    if (rawY <= s_softKeyRawYBot)
    {
        return PWSH1_SOFTKEY_COUNT - 1U;
    }

    span = s_softKeyRawYTop - s_softKeyRawYBot;
    idx = ((s_softKeyRawYTop - rawY) * PWSH1_SOFTKEY_COUNT) / span;
    if (idx >= PWSH1_SOFTKEY_COUNT)
    {
        idx = PWSH1_SOFTKEY_COUNT - 1U;
    }
    return idx;
}

static VOID ReleaseActiveSoftKey(VOID)
{
    if (s_softKeyActive)
    {
        EnqueueSoftKey(s_softKeyVk, s_softKeyFlags | KEYEVENTF_KEYUP);
        s_softKeyActive = FALSE;
        s_softKeyVk     = 0;
        s_softKeyFlags  = 0;
    }
}

static VOID ArmTouchDetectIrq(VOID)
{
    if (s_pLradc == NULL)
    {
        return;
    }
    LradcWr(REG_LRADC_CTRL0_CLR, CTRL0_ALL_PLATES);
    LradcWr(REG_LRADC_CTRL1_CLR, CTRL1_TOUCH_DETECT_IRQ | CTRL1_CH_IRQ(LRADC_CH_XP) | CTRL1_CH_IRQ(LRADC_CH_YP));
    LradcWr(REG_LRADC_CTRL0_SET, CTRL0_TOUCH_DETECT_ENABLE);
    LradcWr(REG_LRADC_CTRL1_SET, CTRL1_TOUCH_DETECT_IRQ_EN);
}

static UINT32 ReadSingleConv(UINT32 ch, BOOL *pOk)
{
    UINT32 poll;
    UINT32 irqMask = CTRL1_CH_IRQ(ch);
    UINT32 schedMask = (1U << ch);

    LradcWr(REG_LRADC_CH_CLR(ch), 0xFFFFFFFFU);
    LradcWr(REG_LRADC_CTRL1_CLR, irqMask);
    LradcWr(REG_LRADC_CTRL0_SET, schedMask);

    for (poll = 0U; poll < PWSH1_TOUCH_CONV_POLL_MAX; poll++)
    {
        if ((LradcRd(REG_LRADC_CTRL1) & irqMask) != 0U)
        {
            UINT32 val = LradcRd(REG_LRADC_CH(ch)) & 0x3FFFFU;
            LradcWr(REG_LRADC_CTRL1_CLR, irqMask);
            if (pOk != NULL) *pOk = TRUE;
            return val;
        }
    }

    if (pOk != NULL) *pOk = FALSE;
    return 0U;
}

static UINT32 SampleChannelMedian(UINT32 ch, BOOL *pValid)
{
    UINT32 vals[PWSH1_TOUCH_MEDIAN_SAMPLES];
    UINT32 count = 0U;
    UINT32 i, j, key;
    BOOL ok = FALSE;

    /* Discard 1 dummy conversion right after plate settling */
    (void)ReadSingleConv(ch, &ok);

    for (i = 0U; i < PWSH1_TOUCH_MEDIAN_SAMPLES; i++)
    {
        UINT32 v = ReadSingleConv(ch, &ok);
        if (ok)
        {
            vals[count++] = v;
        }
    }

    if (count == 0U)
    {
        if (pValid != NULL) *pValid = FALSE;
        return 0U;
    }

    /* Insertion sort for median / trimmed mean */
    for (i = 1U; i < count; i++)
    {
        key = vals[i];
        j = i;
        while (j > 0U && vals[j - 1U] > key)
        {
            vals[j] = vals[j - 1U];
            j--;
        }
        vals[j] = key;
    }

    if (pValid != NULL) *pValid = TRUE;

    /* Average middle 3 samples when >= 5 valid samples (suppresses ADC spikes) */
    if (count >= 5U)
    {
        UINT32 mid = count / 2U;
        return (vals[mid - 1U] + vals[mid] + vals[mid + 1U]) / 3U;
    }
    return vals[count / 2U];
}

LONG DdsiTouchPanelAttach(void)
{
    DWORD irq = IRQ_LRADC_TOUCH;
    DWORD cbRet = 0;

    gIntrTouchChanged = (DWORD)SYSINTR_NOP;

    if (!KernelIoControl(IOCTL_HAL_REQUEST_SYSINTR,
                         &irq, sizeof(irq),
                         &gIntrTouch, sizeof(gIntrTouch),
                         &cbRet))
    {
        RETAILMSG(1, (L"[TOUCH] ERROR: IOCTL_HAL_REQUEST_SYSINTR(LRADC_TOUCH) failed\r\n"));
        gIntrTouch = (DWORD)SYSINTR_UNDEFINED;
        return -1;
    }

    RETAILMSG(1, (L"[TOUCH] MIT 4-wire LRADC touch attached (sysIntr=%u)\r\n", gIntrTouch));
    return 0;
}

LONG DdsiTouchPanelDetach(void)
{
    if (gIntrTouch != (DWORD)SYSINTR_UNDEFINED)
    {
        KernelIoControl(IOCTL_HAL_RELEASE_SYSINTR,
                        &gIntrTouch, sizeof(gIntrTouch), NULL, 0, NULL);
        gIntrTouch = (DWORD)SYSINTR_UNDEFINED;
    }
    return 0;
}

BOOL DdsiTouchPanelEnable(void)
{
    PHYSICAL_ADDRESS pa;
    UINT32 d, poll;

    /* Map LRADC registers first so failure never leaks worker thread/events */
    if (s_pLradc == NULL)
    {
        pa.QuadPart = CSP_BASE_REG_PA_LRADC;
        s_pLradc = (volatile UINT32 *)MmMapIoSpace(pa, 0x1000, FALSE);
        if (s_pLradc == NULL)
        {
            RETAILMSG(1, (L"[TOUCH] ERROR: MmMapIoSpace(LRADC) failed\r\n"));
            return FALSE;
        }
    }

    LoadSoftKeyConfig();

    if (!s_skCsInit)
    {
        InitializeCriticalSection(&s_skCs);
        s_skCsInit = TRUE;
    }
    s_skHead = 0U;
    s_skTail = 0U;
    if (s_hSkEvent == NULL)
    {
        s_hSkEvent = CreateEvent(NULL, FALSE, FALSE, NULL);
    }
    if (s_hSkStop == NULL)
    {
        s_hSkStop = CreateEvent(NULL, TRUE, FALSE, NULL);
    }
    else
    {
        ResetEvent(s_hSkStop);
    }
    if (s_hLidClosedEvent == NULL)
    {
        s_hLidClosedEvent = CreateEventW(NULL, TRUE, FALSE, BRAIN_LID_CLOSED_EVENT_NAME);
    }
    if (s_hSkThread == NULL && s_hSkEvent != NULL && s_hSkStop != NULL)
    {
        s_hSkThread = CreateThread(NULL, 0, SoftKeyWorkerProc, NULL, 0, NULL);
    }

    s_penDown       = FALSE;
    s_debounced     = FALSE;
    s_softKeyActive = FALSE;
    s_softKeyVk     = 0;
    s_softKeyFlags  = 0;
    s_poweredOff    = FALSE;

    /* Two-step i.MX28 block bringup: clear SFTRST and wait == 0 before clearing CLKGATE */
    LradcWr(REG_LRADC_CTRL0_CLR, CTRL0_SFTRST);
    for (poll = 0U; poll < PWSH1_LRADC_RST_POLL_MAX; poll++)
    {
        if ((LradcRd(REG_LRADC_CTRL0) & CTRL0_SFTRST) == 0U)
        {
            break;
        }
    }
    LradcWr(REG_LRADC_CTRL0_CLR, CTRL0_CLKGATE | CTRL0_TOUCH_SCREEN_TYPE | CTRL0_ALL_PLATES);
    LradcWr(REG_LRADC_CTRL0_SET, CTRL0_ONCHIP_GROUNDREF);

    /* Remove touch channels (CH2..CH5) from any residual delay triggers while
     * preserving non-touch periodic triggers (e.g. CH6 VDDIO / CH7 BATT). */
    for (d = 0U; d < 4U; d++)
    {
        LradcWr(REG_LRADC_DELAY_CLR(d), DELAY_TRIGGER_TOUCH_MASK);
    }

    /* 6 MHz conversion clock, analog powered up */
    LradcWr(REG_LRADC_CTRL3_CLR, CTRL3_CYCLE_TIME_MASK | CTRL3_FORCE_ANALOG_PWDN);
    LradcWr(REG_LRADC_CTRL3_SET, CTRL3_FORCE_ANALOG_PWUP);

    /* Map virtual channels 2..5 1:1 (preserve CH6 VDDIO / CH7 BATT) */
    LradcWr(REG_LRADC_CTRL4_CLR, CTRL4_CH2_TO_5_MASK);
    LradcWr(REG_LRADC_CTRL4_SET, CTRL4_CH2_TO_5_ID);

    /* Disable divide-by-two and channel IRQs for touch channels 2..5 */
    LradcWr(REG_LRADC_CTRL2_CLR, CTRL2_DIV2_CH2_TO_5);
    LradcWr(REG_LRADC_CTRL1_CLR,
            CTRL1_CH_IRQ_EN(2U) | CTRL1_CH_IRQ_EN(3U) |
            CTRL1_CH_IRQ_EN(4U) | CTRL1_CH_IRQ_EN(5U) |
            CTRL1_CH_IRQ(2U)    | CTRL1_CH_IRQ(3U)    |
            CTRL1_CH_IRQ(4U)    | CTRL1_CH_IRQ(5U)    |
            CTRL1_TOUCH_DETECT_IRQ);

    LradcWr(REG_LRADC_CH_CLR(LRADC_CH_XP), 0xFFFFFFFFU);
    LradcWr(REG_LRADC_CH_CLR(LRADC_CH_YP), 0xFFFFFFFFU);

    /* Arm touch detect IRQ and idle until first pen-down */
    gdwTouchIstTimeout = INFINITE;
    ArmTouchDetectIrq();

    RETAILMSG(1, (L"[TOUCH] MIT 4-wire LRADC touch enabled (800x480, softKey=%u xMin=%u y=%u..%u)\r\n",
                  s_softKeyEnable ? 1U : 0U, s_softKeyRawXMin,
                  s_softKeyRawYTop, s_softKeyRawYBot));
    return TRUE;
}

void DdsiTouchPanelDisable(void)
{
    BOOL workerStopped = TRUE;

    /* Enqueue ordered KEYUP through worker thread (never call keybd_event
     * directly under tchmdd's csMutex). */
    ReleaseActiveSoftKey();

    if (s_hSkStop != NULL)
    {
        SetEvent(s_hSkStop);
    }
    if (s_hSkEvent != NULL)
    {
        SetEvent(s_hSkEvent);
    }
    if (s_hSkThread != NULL)
    {
        workerStopped = (WaitForSingleObject(s_hSkThread, 2000) == WAIT_OBJECT_0);
        CloseHandle(s_hSkThread);
        s_hSkThread = NULL;
    }
    if (workerStopped)
    {
        if (s_hSkEvent != NULL)
        {
            CloseHandle(s_hSkEvent);
            s_hSkEvent = NULL;
        }
        if (s_hSkStop != NULL)
        {
            CloseHandle(s_hSkStop);
            s_hSkStop = NULL;
        }
        if (s_skCsInit)
        {
            DeleteCriticalSection(&s_skCs);
            s_skCsInit = FALSE;
        }
    }
    else
    {
        RETAILMSG(1, (L"[TOUCH] WARN: SoftKeyWorker did not exit in time; skipping handle teardown\r\n"));
    }

    if (s_hLidClosedEvent != NULL)
    {
        CloseHandle(s_hLidClosedEvent);
        s_hLidClosedEvent = NULL;
    }

    if (s_pLradc != NULL)
    {
        LradcWr(REG_LRADC_CTRL1_CLR, CTRL1_TOUCH_DETECT_IRQ_EN | CTRL1_TOUCH_DETECT_IRQ);
        LradcWr(REG_LRADC_CTRL0_CLR, CTRL0_TOUCH_DETECT_ENABLE | CTRL0_ALL_PLATES);
        MmUnmapIoSpace((PVOID)s_pLradc, 0x1000);
        s_pLradc = NULL;
    }
    s_penDown   = FALSE;
    s_debounced = FALSE;
    gdwTouchIstTimeout = INFINITE;
}

void DdsiTouchPanelPowerHandler(BOOL bOff)
{
    /* Called in non-preemptible kernel power context: no Win32 sync/keybd calls */
    s_poweredOff = bOff;
    s_powerGen++;
    if (s_pLradc != NULL)
    {
        if (bOff)
        {
            LradcWr(REG_LRADC_CTRL1_CLR, CTRL1_TOUCH_DETECT_IRQ_EN);
            LradcWr(REG_LRADC_CTRL0_CLR, CTRL0_TOUCH_DETECT_ENABLE | CTRL0_ALL_PLATES);
        }
        else
        {
            ArmTouchDetectIrq();
        }
    }
}

void DdsiTouchPanelGetPoint(P_TOUCH_PANEL_SAMPLE_FLAGS pTipStateFlags,
                            INT *pUncalX,
                            INT *pUncalY)
{
    UINT32 rawX, rawY, genBefore;
    BOOL xValid = FALSE, yValid = FALSE;
    BOOL stillDown;
    BOOL lidClosed;

    if (pTipStateFlags == NULL || pUncalX == NULL || pUncalY == NULL)
    {
        return;
    }

    lidClosed = IsLidClosed();

    if (s_pLradc == NULL || s_poweredOff || lidClosed)
    {
        ReleaseActiveSoftKey();
        if (s_penDown)
        {
            s_penDown   = FALSE;
            s_debounced = FALSE;
            *pTipStateFlags = TouchSampleValidFlag;
        }
        else
        {
            s_debounced = FALSE;
            *pTipStateFlags = TouchSampleIgnore;
        }

        if (s_pLradc != NULL && !s_poweredOff && lidClosed)
        {
            /* Mask LRADC IRQ and poll slowly via tchmdd timeout (releasing csMutex) so
             * a closed lid pressing the glass causes zero IRQ storm and zero Sleep-in-lock. */
            LradcWr(REG_LRADC_CTRL1_CLR, CTRL1_TOUCH_DETECT_IRQ_EN | CTRL1_TOUCH_DETECT_IRQ);
            LradcWr(REG_LRADC_CTRL0_CLR, CTRL0_TOUCH_DETECT_ENABLE | CTRL0_ALL_PLATES);
            gdwTouchIstTimeout = PWSH1_TOUCH_LID_POLL_MS;
        }
        else
        {
            gdwTouchIstTimeout = INFINITE;
            if (gIntrTouch != (DWORD)SYSINTR_UNDEFINED)
            {
                InterruptDone(gIntrTouch);
            }
        }
        return;
    }

    genBefore = s_powerGen;

    /* Disable touch-detect IRQ while verifying contact and sampling plates */
    LradcWr(REG_LRADC_CTRL1_CLR, CTRL1_TOUCH_DETECT_IRQ_EN | CTRL1_TOUCH_DETECT_IRQ);

    /* Pre-check contact before driving plates */
    LradcWr(REG_LRADC_CTRL0_CLR, CTRL0_ALL_PLATES);
    LradcWr(REG_LRADC_CTRL0_SET, CTRL0_TOUCH_DETECT_ENABLE);
    if ((LradcRd(REG_LRADC_STATUS) & STATUS_TOUCH_DETECT_RAW) == 0U)
    {
        if (s_softKeyActive)
        {
            ReleaseActiveSoftKey();
            s_debounced = FALSE;
            *pTipStateFlags = TouchSampleIgnore;
        }
        else if (s_penDown)
        {
            s_penDown   = FALSE;
            s_debounced = FALSE;
            *pTipStateFlags = TouchSampleValidFlag;
        }
        else
        {
            s_debounced = FALSE;
            *pTipStateFlags = TouchSampleIgnore;
        }
        gdwTouchIstTimeout = INFINITE;
        ArmTouchDetectIrq();
        InterruptDone(gIntrTouch);
        return;
    }

    LradcWr(REG_LRADC_CTRL0_CLR, CTRL0_TOUCH_DETECT_ENABLE | CTRL0_ALL_PLATES);

    /* Sample X coordinate: drive X-plate (X+ -> VDD, X- -> GND), settle, median-7 on Y+ (CH3) */
    LradcWr(REG_LRADC_CTRL0_SET, CTRL0_X_DRIVE);
    Sleep(PWSH1_TOUCH_SETTLE_MS);
    if (s_poweredOff || s_powerGen != genBefore || IsLidClosed())
    {
        goto power_aborted;
    }
    rawX = SampleChannelMedian(LRADC_CH_YP, &xValid);
    LradcWr(REG_LRADC_CTRL0_CLR, CTRL0_ALL_PLATES);

    /* Sample Y coordinate: drive Y-plate (Y+ -> VDD, Y- -> GND), settle, median-7 on X+ (CH2) */
    LradcWr(REG_LRADC_CTRL0_SET, CTRL0_Y_DRIVE);
    Sleep(PWSH1_TOUCH_SETTLE_MS);
    if (s_poweredOff || s_powerGen != genBefore || IsLidClosed())
    {
        goto power_aborted;
    }
    rawY = SampleChannelMedian(LRADC_CH_XP, &yValid);
    LradcWr(REG_LRADC_CTRL0_CLR, CTRL0_ALL_PLATES);

    /* Re-verify pen is still firmly contacting the panel after sampling */
    LradcWr(REG_LRADC_CTRL0_SET, CTRL0_TOUCH_DETECT_ENABLE);
    Sleep(PWSH1_TOUCH_POST_SETTLE_MS);
    if (s_poweredOff || s_powerGen != genBefore || IsLidClosed())
    {
        goto power_aborted;
    }
    stillDown = ((LradcRd(REG_LRADC_STATUS) & STATUS_TOUCH_DETECT_RAW) != 0U) ? TRUE : FALSE;

    if (stillDown)
    {
        if (!xValid || !yValid)
        {
            *pTipStateFlags = TouchSampleIgnore;
            gdwTouchIstTimeout = PWSH1_TOUCH_POLL_MS;
            return;
        }
        /* Discard first touch-down sample to avoid light-contact resistance bounce */
        if (!s_debounced)
        {
            s_debounced = TRUE;
            *pTipStateFlags = TouchSampleIgnore;
            gdwTouchIstTimeout = PWSH1_TOUCH_POLL_MS;
            return;
        }

        /* If already holding a right-bezel soft-button, stay latched until pen lift */
        if (s_softKeyActive)
        {
            *pTipStateFlags = TouchSampleIgnore;
            gdwTouchIstTimeout = PWSH1_TOUCH_POLL_MS;
            return;
        }

        /* Fresh debounced press on right-hand bezel soft-button strip */
        if (s_softKeyEnable && !s_penDown && rawX >= s_softKeyRawXMin)
        {
            UINT32 btnIdx = MapRawYToBezelButton(rawY);
            s_softKeyVk     = s_bezelButtons[btnIdx].vk;
            s_softKeyFlags  = s_bezelButtons[btnIdx].flags;
            s_softKeyActive = TRUE;
            EnqueueSoftKey(s_softKeyVk, s_softKeyFlags);

            *pTipStateFlags = TouchSampleIgnore;
            gdwTouchIstTimeout = PWSH1_TOUCH_POLL_MS;
            return;
        }

        /* Clamp X during active LCD drag so drifting onto bezel never jumps past edge */
        if (s_softKeyEnable && rawX >= s_softKeyRawXMin)
        {
            rawX = s_softKeyRawXMin - 1U;
        }

        s_penDown = TRUE;
        *pUncalX = (INT)rawX;
        *pUncalY = (INT)rawY;
        *pTipStateFlags = TouchSampleValidFlag | TouchSampleDownFlag;
        gdwTouchIstTimeout = PWSH1_TOUCH_POLL_MS;
    }
    else
    {
        if (s_softKeyActive)
        {
            ReleaseActiveSoftKey();
            s_debounced = FALSE;
            *pTipStateFlags = TouchSampleIgnore;
        }
        else if (s_penDown)
        {
            s_penDown   = FALSE;
            s_debounced = FALSE;
            *pTipStateFlags = TouchSampleValidFlag; /* Pen-up transition */
        }
        else
        {
            s_debounced = FALSE;
            *pTipStateFlags = TouchSampleIgnore;    /* Brief glitch, no down sent */
        }
        gdwTouchIstTimeout = INFINITE;
        ArmTouchDetectIrq();
        InterruptDone(gIntrTouch);
    }
    return;

power_aborted:
    ReleaseActiveSoftKey();
    if (s_penDown)
    {
        s_penDown   = FALSE;
        s_debounced = FALSE;
        *pTipStateFlags = TouchSampleValidFlag;
    }
    else
    {
        s_debounced = FALSE;
        *pTipStateFlags = TouchSampleIgnore;
    }
    if (!s_poweredOff && IsLidClosed())
    {
        LradcWr(REG_LRADC_CTRL1_CLR, CTRL1_TOUCH_DETECT_IRQ_EN | CTRL1_TOUCH_DETECT_IRQ);
        LradcWr(REG_LRADC_CTRL0_CLR, CTRL0_TOUCH_DETECT_ENABLE | CTRL0_ALL_PLATES);
        gdwTouchIstTimeout = PWSH1_TOUCH_LID_POLL_MS;
    }
    else
    {
        gdwTouchIstTimeout = INFINITE;
        if (!s_poweredOff)
        {
            ArmTouchDetectIrq();
        }
        InterruptDone(gIntrTouch);
    }
}

BOOL DdsiTouchPanelGetDeviceCaps(INT iIndex, LPVOID lpOutput)
{
    if (lpOutput == NULL)
    {
        return FALSE;
    }

    switch (iIndex)
    {
    case TPDC_SAMPLE_RATE_ID:
        {
            struct TPDC_SAMPLE_RATE *pRate = (struct TPDC_SAMPLE_RATE *)lpOutput;
            pRate->SamplesPerSecondLow     = 50;
            pRate->SamplesPerSecondHigh    = 66;
            pRate->CurrentSampleRateSetting = s_sampleRateHigh;
            return TRUE;
        }

    case TPDC_CALIBRATION_POINT_COUNT_ID:
        {
            struct TPDC_CALIBRATION_POINT_COUNT *pCnt = (struct TPDC_CALIBRATION_POINT_COUNT *)lpOutput;
            pCnt->flags              = 0;
            pCnt->cCalibrationPoints = 5;
            return TRUE;
        }

    case TPDC_CALIBRATION_POINT_ID:
        {
            struct TPDC_CALIBRATION_POINT *pPt = (struct TPDC_CALIBRATION_POINT *)lpOutput;
            INT w = (pPt->cDisplayWidth  > 0) ? pPt->cDisplayWidth  : PWSH1_TOUCH_SCREEN_W;
            INT h = (pPt->cDisplayHeight > 0) ? pPt->cDisplayHeight : PWSH1_TOUCH_SCREEN_H;

            switch (pPt->PointNumber)
            {
            case 0: pPt->CalibrationX = w / 2;         pPt->CalibrationY = h / 2;         break;
            case 1: pPt->CalibrationX = w / 5;         pPt->CalibrationY = h / 5;         break;
            case 2: pPt->CalibrationX = w / 5;         pPt->CalibrationY = h - (h / 5);   break;
            case 3: pPt->CalibrationX = w - (w / 5);   pPt->CalibrationY = h - (h / 5);   break;
            case 4: pPt->CalibrationX = w - (w / 5);   pPt->CalibrationY = h / 5;         break;
            default:
                SetLastError(ERROR_INVALID_PARAMETER);
                return FALSE;
            }
            return TRUE;
        }

    default:
        return FALSE;
    }
}

BOOL DdsiTouchPanelSetMode(INT iIndex, LPVOID lpInput)
{
    UNREFERENCED_PARAMETER(lpInput);
    if (iIndex == TPSM_SAMPLERATE_LOW_ID)
    {
        s_sampleRateHigh = 0;
        return TRUE;
    }
    if (iIndex == TPSM_SAMPLERATE_HIGH_ID)
    {
        s_sampleRateHigh = 1;
        return TRUE;
    }
    return FALSE;
}
