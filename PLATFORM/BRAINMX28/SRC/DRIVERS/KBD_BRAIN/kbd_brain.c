/*
 * MIT License - SHARP Brain CE 6.0 BSP (BRAINMX28)
 *
 * Clean-room PW-SH1 I2C1 keyboard stream driver (BKB1:).
 *
 * Hardware facts (verified against PW-SH1 schematics/DTS & MCIMX28RM):
 *   - Bus     : i.MX28 I2C1 (PDK1_9 I2C2:, PWM0/PWM1 MODE_01 3.3V, 100 kHz default)
 *   - Address : 7-bit 0x28 (8-bit write 0x50, read 0x51)
 *   - IRQ pin : GPIO4_2 (DDK_IOMUX_ENET0_RX_EN = 0x82, IRQ_GPIO4_PIN2, Level High)
 *   - Protocol: Command 0x04 returns [n, k1]; if n >= 2, second read returns [k2, k3].
 *   - Injection: Injects decoded Win32 keys into GWES via keybd_event() over
 *                KbdNopJpn2.dll (00000411 / e0010411 IME 3.1).
 */

#pragma warning(push)
#pragma warning(disable: 4100 4115 4127 4201 4204 4214)
#include <windows.h>
#include <ceddk.h>
#include <nkintr.h>
#include <pkfuncs.h>
#include <pm.h>
#include <winioctl.h>
#pragma warning(pop)

#include "bsp.h"
#include "i2cbus.h"
#include "pwsh1_board.h"
#include "brain_kbd_proto.h"

#define PWSH1_KBD_I2C_DEV           L"I2C2:"
#define PWSH1_KBD_ADDR_7BIT         0x28U
#define PWSH1_KBD_ADDR_WR           ((BYTE)((PWSH1_KBD_ADDR_7BIT << 1) | 0U))
#define PWSH1_KBD_ADDR_RD           ((BYTE)((PWSH1_KBD_ADDR_7BIT << 1) | 1U))
#define PWSH1_KBD_CMD_KEYCODE       0x04U

#define PWSH1_KBD_IRQ_PIN           DDK_IOMUX_ENET0_RX_EN  /* Bank 4 Pin 2 (0x82) */
#define PWSH1_KBD_IRQ_NUM           IRQ_GPIO4_PIN2

#define PWSH1_KBD_IRQ_WATCHDOG_MS   2000U
#define PWSH1_KBD_POLL_FALLBACK_MS  25U
#define PWSH1_KBD_MAX_DRAIN_LOOP    16U
#define PWSH1_KBD_REG_PATH          L"Drivers\\BuiltIn\\BrainKbd"
#define PWSH1_BKL_DEV_NAME          L"BKL1:"

#define IOCTL_BRAIN_KBD_GET_STATS       CTL_CODE(FILE_DEVICE_KEYBOARD, 3200, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_BRAIN_KBD_GET_HINGE_STATE CTL_CODE(FILE_DEVICE_KEYBOARD, 3201, METHOD_BUFFERED, FILE_ANY_ACCESS)

typedef struct _BRAIN_KBD_STATS {
    DWORD ready;
    DWORD i2cOpenOk;
    DWORD irqBoundOk;
    DWORD irqCount;
    DWORD i2cErrors;
    DWORD keyEvents;
    DWORD switchEvents;
    BYTE  lastRawByte;
    BYTE  lastVk;
    BYTE  symbolHeld;
    BYTE  hingeFlags; /* bit0=lidClosed, bit1=tabletMode, bit2=usbVbusOn */
} BRAIN_KBD_STATS;

typedef struct _BRAIN_HINGE_STATE {
    DWORD lidClosed;
    DWORD tabletMode;
    DWORD usbVbusOn;
    DWORD hingeControlEnable;
    DWORD switchEvents;
    DWORD blockedEvents;
    BYTE  lastSwitchRaw;
    BYTE  closingDir;
    BYTE  reserved[2];
} BRAIN_HINGE_STATE;

typedef struct _BRAIN_KBD_CTX {
    HANDLE          hI2c;
    HANDLE          hIrqEvent;
    HANDLE          hLidClosedEvent;
    HANDLE          hLidWakeEvent;
    HANDLE          hWorkerThread;
    volatile BOOL   stopRequested;
    DWORD           sysIntr;
    volatile BOOL   irqInitialized;
    BOOL            hingeControlEnable;
    BOOL            lidAppliedClosed;
    BRAIN_KBD_STATE proto;
    BRAIN_KBD_STATS stats;
    CRITICAL_SECTION cs;
} BRAIN_KBD_CTX;

static BOOL BrainI2cWriteByte(BRAIN_KBD_CTX *ctx, BYTE reg, BYTE val)
{
    BYTE txBuf[3];
    INT res = I2C_ERR_GENERAL;
    I2C_PACKET pkt;
    I2C_TRANSFER_BLOCK xfer;
    DWORD cbRet = 0;

    txBuf[0] = PWSH1_KBD_ADDR_WR;
    txBuf[1] = reg;
    txBuf[2] = val;

    pkt.byRW      = I2C_RW_WRITE;
    pkt.pbyBuf    = txBuf;
    pkt.wLen      = 3;
    pkt.lpiResult = &res;

    xfer.pI2CPackets = &pkt;
    xfer.iNumPackets = 1;

    if (!DeviceIoControl(ctx->hI2c, I2C_IOCTL_TRANSFER,
                         &xfer, sizeof(xfer), NULL, 0, &cbRet, NULL))
    {
        return FALSE;
    }
    return (res == I2C_NO_ERROR) ? TRUE : FALSE;
}

static BOOL BrainI2cReadBytes(BRAIN_KBD_CTX *ctx, BYTE reg, BYTE *outBuf, WORD outLen)
{
    BYTE wrCmd[2];
    BYTE rdAddr[1];
    INT res[3];
    I2C_PACKET pkts[3];
    I2C_TRANSFER_BLOCK xfer;
    DWORD cbRet = 0;

    wrCmd[0]  = PWSH1_KBD_ADDR_WR;
    wrCmd[1]  = reg;
    rdAddr[0] = PWSH1_KBD_ADDR_RD;

    res[0] = I2C_ERR_GENERAL;
    res[1] = I2C_ERR_GENERAL;
    res[2] = I2C_ERR_GENERAL;

    /* i.MX28 PDK1_9 3-packet combined SMBus write-command + repeated-START + read */
    pkts[0].byRW      = I2C_RW_WRITE;
    pkts[0].pbyBuf    = wrCmd;
    pkts[0].wLen      = 2;
    pkts[0].lpiResult = &res[0];

    pkts[1].byRW      = I2C_RW_WRITE;
    pkts[1].pbyBuf    = rdAddr;
    pkts[1].wLen      = 1;
    pkts[1].lpiResult = &res[1];

    pkts[2].byRW      = I2C_RW_READ;
    pkts[2].pbyBuf    = outBuf;
    pkts[2].wLen      = outLen;
    pkts[2].lpiResult = &res[2];

    xfer.pI2CPackets = pkts;
    xfer.iNumPackets = 3;

    if (!DeviceIoControl(ctx->hI2c, I2C_IOCTL_TRANSFER,
                         &xfer, sizeof(xfer), NULL, 0, &cbRet, NULL))
    {
        return FALSE;
    }
    return (res[0] == I2C_NO_ERROR &&
            res[1] == I2C_NO_ERROR &&
            res[2] == I2C_NO_ERROR) ? TRUE : FALSE;
}

static VOID InjectActions(BRAIN_KBD_CTX *ctx, const BRAIN_KBD_ACTION *acts, UINT32 count)
{
    UINT32 i;
    for (i = 0; i < count; i++)
    {
        DWORD flags = 0;
        if (!acts[i].isDown)
        {
            flags |= KEYEVENTF_KEYUP;
        }
        if (acts[i].isExtended)
        {
            flags |= KEYEVENTF_EXTENDEDKEY;
        }
        keybd_event(acts[i].vk, 0, flags, 0);

        EnterCriticalSection(&ctx->cs);
        ctx->stats.keyEvents++;
        ctx->stats.lastVk = acts[i].vk;
        LeaveCriticalSection(&ctx->cs);
    }
}

static VOID SetBacklightPower(CEDEVICE_POWER_STATE dx)
{
    HANDLE hBkl;
    CEDEVICE_POWER_STATE state = dx;
    DWORD cbRet = 0;

    hBkl = CreateFileW(PWSH1_BKL_DEV_NAME,
                       GENERIC_READ | GENERIC_WRITE,
                       FILE_SHARE_READ | FILE_SHARE_WRITE,
                       NULL, OPEN_EXISTING, 0, NULL);
    if (hBkl == INVALID_HANDLE_VALUE)
    {
        RETAILMSG(1, (L"[KBD] WARN: Failed to open %s for D%u (err=%lu)\r\n",
                      PWSH1_BKL_DEV_NAME, (unsigned int)dx, GetLastError()));
        return;
    }

    if (!DeviceIoControl(hBkl, IOCTL_POWER_SET,
                         NULL, 0,
                         &state, sizeof(state),
                         &cbRet, NULL))
    {
        RETAILMSG(1, (L"[KBD] WARN: %s IOCTL_POWER_SET(D%u) failed (err=%lu)\r\n",
                      PWSH1_BKL_DEV_NAME, (unsigned int)dx, GetLastError()));
    }
    CloseHandle(hBkl);
}

static VOID ApplyLidPowerState(BRAIN_KBD_CTX *ctx, BOOL closed)
{
    if (ctx == NULL || !ctx->hingeControlEnable)
    {
        return;
    }
    if (closed == ctx->lidAppliedClosed)
    {
        return;
    }

    ctx->lidAppliedClosed = closed;
    if (closed)
    {
        if (ctx->hLidClosedEvent != NULL)
        {
            SetEvent(ctx->hLidClosedEvent);
        }
        SetBacklightPower(D4);
        RETAILMSG(1, (L"[KBD] Hinge: LID CLOSED (backlight OFF, LCD paused, input locked)\r\n"));
    }
    else
    {
        if (ctx->hLidClosedEvent != NULL)
        {
            ResetEvent(ctx->hLidClosedEvent);
        }
        if (ctx->hLidWakeEvent != NULL)
        {
            SetEvent(ctx->hLidWakeEvent);
        }
        SetBacklightPower(D0);
        RETAILMSG(1, (L"[KBD] Hinge: LID OPEN (backlight ON, LCD & input resumed)\r\n"));
    }
}

static VOID LoadHingeConfig(BRAIN_KBD_CTX *ctx)
{
    HKEY hKey = NULL;
    DWORD val = 1U;
    DWORD cb = sizeof(DWORD);
    DWORD type = 0;

    ctx->hingeControlEnable = TRUE;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, PWSH1_KBD_REG_PATH, 0, 0, &hKey) == ERROR_SUCCESS)
    {
        if (RegQueryValueExW(hKey, L"HingeControlEnable", NULL, &type, (LPBYTE)&val, &cb) == ERROR_SUCCESS &&
            type == REG_DWORD)
        {
            ctx->hingeControlEnable = (val != 0U) ? TRUE : FALSE;
        }
        RegCloseKey(hKey);
    }
}

static VOID ProcessDecodedEvent(BRAIN_KBD_CTX *ctx, BYTE rawByte)
{
    BRAIN_KBD_ACTION acts[BRAIN_KBD_MAX_KEYCODE];
    unsigned char prevLid;
    unsigned char prevTablet;
    UINT32 emitted;

    EnterCriticalSection(&ctx->cs);
    ctx->stats.lastRawByte = rawByte;
    prevLid    = ctx->proto.lidClosed;
    prevTablet = ctx->proto.tabletMode;
    emitted    = BrainKbdDecodeEvent(&ctx->proto, rawByte, acts, BRAIN_KBD_MAX_KEYCODE);
    ctx->stats.switchEvents = ctx->proto.switchEvents;
    ctx->stats.symbolHeld   = ctx->proto.symbolHeld;
    ctx->stats.hingeFlags   = (BYTE)((ctx->proto.lidClosed  ? 0x01U : 0x00U) |
                                     (ctx->proto.tabletMode ? 0x02U : 0x00U) |
                                     (ctx->proto.usbVbusOn  ? 0x04U : 0x00U));
    LeaveCriticalSection(&ctx->cs);

    if (emitted > 0U)
    {
        InjectActions(ctx, acts, emitted);
    }

    if (ctx->proto.tabletMode != prevTablet)
    {
        RETAILMSG(1, (L"[KBD] Hinge: TABLET MODE %s (physical keyboard %s)\r\n",
                      ctx->proto.tabletMode ? L"ON" : L"OFF",
                      ctx->proto.tabletMode ? L"locked" : L"resumed"));
    }

    if (ctx->proto.lidClosed != prevLid)
    {
        ApplyLidPowerState(ctx, ctx->proto.lidClosed ? TRUE : FALSE);
    }
}

static BOOL DrainOnePacket(BRAIN_KBD_CTX *ctx)
{
    BYTE w1[2];
    BYTE w2[2];
    UINT32 n, count;
    int needSecond = 0;

    w1[0] = 0;
    w1[1] = 0;
    if (!BrainI2cReadBytes(ctx, PWSH1_KBD_CMD_KEYCODE, w1, 2))
    {
        EnterCriticalSection(&ctx->cs);
        ctx->stats.i2cErrors++;
        LeaveCriticalSection(&ctx->cs);
        return FALSE;
    }

    /* Wire byte order: w1[0] = event count n, w1[1] = first event k1 */
    n = BrainKbdParseHeader(w1[0], w1[1], &needSecond);
    if (n == 0U)
    {
        return FALSE;
    }

    ProcessDecodedEvent(ctx, w1[1]);

    if (needSecond)
    {
        w2[0] = 0;
        w2[1] = 0;
        if (BrainI2cReadBytes(ctx, PWSH1_KBD_CMD_KEYCODE, w2, 2))
        {
            for (count = 0; count < (n - 1U) && count < 2U; count++)
            {
                if (w2[count] != 0x00U)
                {
                    ProcessDecodedEvent(ctx, w2[count]);
                }
            }
        }
        else
        {
            EnterCriticalSection(&ctx->cs);
            ctx->stats.i2cErrors++;
            LeaveCriticalSection(&ctx->cs);
        }
    }

    return TRUE;
}

static VOID InitKeyboardMcu(BRAIN_KBD_CTX *ctx)
{
    BYTE dummy[2];
    DWORD initErrs = 0;
    UINT32 i;

    /* Clean-room PW-SH1 keyboard controller wakeup, status probe, & scan enable */
    if (ctx->stopRequested) return;
    if (!BrainI2cReadBytes(ctx, 0x40, dummy, 1)) { initErrs++; }
    if (!BrainI2cReadBytes(ctx, 0x41, dummy, 1)) { initErrs++; }
    if (!BrainI2cReadBytes(ctx, 0x48, dummy, 1)) { initErrs++; }
    if (!BrainI2cReadBytes(ctx, PWSH1_KBD_CMD_KEYCODE, dummy, 2)) { initErrs++; }
    if (ctx->stopRequested) return;

    if (!BrainI2cReadBytes(ctx, 0x0A, dummy, 1)) { initErrs++; }
    if (!BrainI2cReadBytes(ctx, 0x00, dummy, 1)) { initErrs++; }
    if (!BrainI2cReadBytes(ctx, 0x0A, dummy, 1)) { initErrs++; }
    if (!BrainI2cReadBytes(ctx, 0x01, dummy, 1)) { initErrs++; }
    if (ctx->stopRequested) return;

    if (!BrainI2cWriteByte(ctx, 0x88, 0x08)) { initErrs++; }
    if (!BrainI2cWriteByte(ctx, 0x82, 0x05)) { initErrs++; }

    if (!BrainI2cReadBytes(ctx, 0x00, dummy, 1)) { initErrs++; }
    if (!BrainI2cReadBytes(ctx, 0x0A, dummy, 1)) { initErrs++; }
    if (ctx->stopRequested) return;

    if (!BrainI2cWriteByte(ctx, 0x82, 0x02)) { initErrs++; }
    if (!BrainI2cWriteByte(ctx, 0x82, 0x03)) { initErrs++; }

    for (i = 0; i < 10U; i++)
    {
        if (ctx->stopRequested) return;
        Sleep(50);
    }

    /* Flush any stale event queued in MCU */
    if (!BrainI2cReadBytes(ctx, PWSH1_KBD_CMD_KEYCODE, dummy, 2)) { initErrs++; }

    if (initErrs > 0)
    {
        EnterCriticalSection(&ctx->cs);
        ctx->stats.i2cErrors += initErrs;
        LeaveCriticalSection(&ctx->cs);
        RETAILMSG(1, (L"[KBD] WARN: InitKeyboardMcu saw %lu I2C error(s)\r\n", initErrs));
    }
}

static BOOL ConfigureIrqPin(BRAIN_KBD_CTX *ctx)
{
    DDK_GPIO_CFG cfg;
    DWORD irq = PWSH1_KBD_IRQ_NUM;
    DWORD sysIntr = (DWORD)SYSINTR_UNDEFINED;
    DWORD cbRet = 0;

    if (ctx->stopRequested)
    {
        return FALSE;
    }

    /* Active-HIGH level IRQ: disable internal pull-up so line is never latched HIGH */
    DDKIomuxSetPinMux(PWSH1_KBD_IRQ_PIN, DDK_IOMUX_MODE_GPIO);
    DDKIomuxSetPadConfig(PWSH1_KBD_IRQ_PIN,
                         DDK_IOMUX_PAD_DRIVE_4MA,
                         DDK_IOMUX_PAD_PULL_DISABLE,
                         DDK_IOMUX_PAD_VOLTAGE_3V3);

    memset(&cfg, 0, sizeof(cfg));
    cfg.DDK_PIN_IO           = DDK_GPIO_INPUT;
    cfg.DDK_PIN_IRQ_CAPABLE  = DDK_GPIO_IRQ_CAPABLE;
    cfg.DDK_PIN_IRQ_ENABLE   = DDK_GPIO_IRQ_DISABLED;
    cfg.DDK_PIN_IRQ_LEVEL    = DDK_GPIO_IRQ_LEVEL;
    cfg.DDK_PIN_IRQ_POLARITY = DDK_GPIO_IRQ_POLARITY_HI;
    DDKGpioConfig(PWSH1_KBD_IRQ_PIN, cfg);
    DDKGpioClearIntrPin(PWSH1_KBD_IRQ_PIN);

    if (!KernelIoControl(IOCTL_HAL_REQUEST_SYSINTR,
                         &irq, sizeof(irq),
                         &sysIntr, sizeof(sysIntr),
                         &cbRet))
    {
        RETAILMSG(1, (L"[KBD] ERROR: IOCTL_HAL_REQUEST_SYSINTR(GPIO4_2) failed\r\n"));
        return FALSE;
    }

    EnterCriticalSection(&ctx->cs);
    if (ctx->stopRequested)
    {
        LeaveCriticalSection(&ctx->cs);
        KernelIoControl(IOCTL_HAL_RELEASE_SYSINTR, &sysIntr, sizeof(sysIntr), NULL, 0, NULL);
        return FALSE;
    }
    if (!InterruptInitialize(sysIntr, ctx->hIrqEvent, NULL, 0))
    {
        LeaveCriticalSection(&ctx->cs);
        RETAILMSG(1, (L"[KBD] ERROR: InterruptInitialize(sysIntr=%u) failed\r\n", sysIntr));
        KernelIoControl(IOCTL_HAL_RELEASE_SYSINTR, &sysIntr, sizeof(sysIntr), NULL, 0, NULL);
        return FALSE;
    }
    ctx->sysIntr        = sysIntr;
    ctx->irqInitialized = TRUE;
    LeaveCriticalSection(&ctx->cs);
    return TRUE;
}

static DWORD WINAPI KbdWorkerThread(LPVOID lpParam)
{
    BRAIN_KBD_CTX *ctx = (BRAIN_KBD_CTX *)lpParam;
    UINT32 retry, drain;
    UINT32 pinVal;

    /* Wait until I2C2: stream driver finishes loading */
    for (retry = 0; retry < 40U; retry++)
    {
        if (ctx->stopRequested)
        {
            return 0;
        }
        ctx->hI2c = CreateFile(PWSH1_KBD_I2C_DEV,
                               GENERIC_READ | GENERIC_WRITE,
                               FILE_SHARE_READ | FILE_SHARE_WRITE,
                               NULL, OPEN_EXISTING, 0, NULL);
        if (ctx->hI2c != INVALID_HANDLE_VALUE)
        {
            break;
        }
        Sleep(100);
    }

    if (ctx->hI2c == INVALID_HANDLE_VALUE)
    {
        RETAILMSG(1, (L"[KBD] ERROR: Failed to open %s\r\n", PWSH1_KBD_I2C_DEV));
        return 1;
    }

    EnterCriticalSection(&ctx->cs);
    ctx->stats.i2cOpenOk = 1;
    LeaveCriticalSection(&ctx->cs);

    /* Ensure I2C2 master mode (default clock in PDK1_9 is already 100 kHz) */
    DeviceIoControl(ctx->hI2c, I2C_IOCTL_SET_MASTER_MODE, NULL, 0, NULL, 0, NULL, NULL);

    InitKeyboardMcu(ctx);
    if (ctx->stopRequested)
    {
        return 0;
    }

    if (ConfigureIrqPin(ctx))
    {
        EnterCriticalSection(&ctx->cs);
        ctx->stats.irqBoundOk = 1;
        LeaveCriticalSection(&ctx->cs);
    }

    EnterCriticalSection(&ctx->cs);
    ctx->stats.ready = 1;
    LeaveCriticalSection(&ctx->cs);

    RETAILMSG(1, (L"[KBD] PW-SH1 I2C1 keyboard ready (irq=%u sysIntr=%u)\r\n",
                  ctx->stats.irqBoundOk, ctx->sysIntr));

    /* IMPORTANT (CE 6.0 kernel rule): An event bound with InterruptInitialize()
     * MUST be waited on with WaitForSingleObject(), NEVER WaitForMultipleObjects()
     * (which rejects interrupt events with WAIT_FAILED and would busy-spin).
     * Use a low-rate 2 s watchdog when IRQ-driven so OEMIdle WFI saves power. */
    while (!ctx->stopRequested)
    {
        DWORD timeoutMs = ctx->irqInitialized ? PWSH1_KBD_IRQ_WATCHDOG_MS : PWSH1_KBD_POLL_FALLBACK_MS;
        DWORD waitRes = WaitForSingleObject(ctx->hIrqEvent, timeoutMs);
        if (ctx->stopRequested)
        {
            break;
        }
        if (waitRes == WAIT_FAILED)
        {
            Sleep(PWSH1_KBD_POLL_FALLBACK_MS);
            continue;
        }

        if (waitRes == WAIT_OBJECT_0)
        {
            EnterCriticalSection(&ctx->cs);
            ctx->stats.irqCount++;
            LeaveCriticalSection(&ctx->cs);
        }

        /* Drain pending MCU events while GPIO4_2 is High (or once on IRQ wakeup) */
        for (drain = 0; drain < PWSH1_KBD_MAX_DRAIN_LOOP; drain++)
        {
            pinVal = 0;
            DDKGpioReadDataPin(PWSH1_KBD_IRQ_PIN, &pinVal);
            if (pinVal == 0U && !(waitRes == WAIT_OBJECT_0 && drain == 0U))
            {
                break;
            }
            if (!DrainOnePacket(ctx))
            {
                break;
            }
        }

        if (waitRes == WAIT_OBJECT_0 && ctx->irqInitialized)
        {
            /* Bounded backoff if active-HIGH level IRQ remains asserted after drain/error */
            pinVal = 0;
            DDKGpioReadDataPin(PWSH1_KBD_IRQ_PIN, &pinVal);
            if (pinVal != 0U)
            {
                Sleep(50);
            }
            DDKGpioClearIntrPin(PWSH1_KBD_IRQ_PIN);
            InterruptDone(ctx->sysIntr);
        }
    }

    return 0;
}

/* --- CE 6.0 Stream Driver Entry Points --- */

DWORD BKB_Init(LPCTSTR pContext, LPCVOID lpvBusContext)
{
    BRAIN_KBD_CTX *ctx;
    UNREFERENCED_PARAMETER(pContext);
    UNREFERENCED_PARAMETER(lpvBusContext);

    ctx = (BRAIN_KBD_CTX *)LocalAlloc(LPTR, sizeof(BRAIN_KBD_CTX));
    if (ctx == NULL)
    {
        return 0;
    }

    InitializeCriticalSection(&ctx->cs);
    ctx->hI2c    = INVALID_HANDLE_VALUE;
    ctx->sysIntr = (DWORD)SYSINTR_UNDEFINED;
    BrainKbdStateInit(&ctx->proto);
    LoadHingeConfig(ctx);
    ctx->proto.keyLockDisabled = ctx->hingeControlEnable ? 0U : 1U;

    ctx->hIrqEvent       = CreateEvent(NULL, FALSE, FALSE, NULL);
    ctx->hLidClosedEvent = CreateEventW(NULL, TRUE, FALSE, BRAIN_LID_CLOSED_EVENT_NAME);
    ctx->hLidWakeEvent   = CreateEventW(NULL, FALSE, FALSE, BRAIN_LID_WAKE_EVENT_NAME);
    if (ctx->hLidClosedEvent != NULL)
    {
        ResetEvent(ctx->hLidClosedEvent);
    }
    if (ctx->hIrqEvent == NULL)
    {
        goto fail;
    }

    ctx->hWorkerThread = CreateThread(NULL, 0, KbdWorkerThread, ctx, 0, NULL);
    if (ctx->hWorkerThread == NULL)
    {
        goto fail;
    }

    return (DWORD)ctx;

fail:
    if (ctx->hLidClosedEvent != NULL) CloseHandle(ctx->hLidClosedEvent);
    if (ctx->hLidWakeEvent != NULL) CloseHandle(ctx->hLidWakeEvent);
    if (ctx->hIrqEvent != NULL) CloseHandle(ctx->hIrqEvent);
    DeleteCriticalSection(&ctx->cs);
    LocalFree(ctx);
    return 0;
}

BOOL BKB_Deinit(DWORD hDeviceContext)
{
    BRAIN_KBD_CTX *ctx = (BRAIN_KBD_CTX *)hDeviceContext;
    DWORD sysIntrToRelease = (DWORD)SYSINTR_UNDEFINED;
    BOOL workerStopped = TRUE;

    if (ctx == NULL)
    {
        return FALSE;
    }

    /* Unbind IRQ BEFORE signaling hIrqEvent so CE kernel never sees SetEvent on a live ISR event */
    EnterCriticalSection(&ctx->cs);
    ctx->stopRequested = TRUE;
    if (ctx->irqInitialized)
    {
        sysIntrToRelease    = ctx->sysIntr;
        ctx->irqInitialized = FALSE;
        ctx->sysIntr        = (DWORD)SYSINTR_UNDEFINED;
        InterruptDisable(sysIntrToRelease);
    }
    LeaveCriticalSection(&ctx->cs);

    if (ctx->hIrqEvent != NULL)
    {
        SetEvent(ctx->hIrqEvent);
    }
    if (ctx->hWorkerThread != NULL)
    {
        workerStopped = (WaitForSingleObject(ctx->hWorkerThread, 5000) == WAIT_OBJECT_0);
        CloseHandle(ctx->hWorkerThread);
        ctx->hWorkerThread = NULL;
    }
    if (sysIntrToRelease != (DWORD)SYSINTR_UNDEFINED)
    {
        KernelIoControl(IOCTL_HAL_RELEASE_SYSINTR, &sysIntrToRelease, sizeof(sysIntrToRelease), NULL, 0, NULL);
    }
    if (!workerStopped)
    {
        RETAILMSG(1, (L"[KBD] WARN: KbdWorkerThread did not exit in time; skipping context free\r\n"));
        if (ctx->lidAppliedClosed)
        {
            ApplyLidPowerState(ctx, FALSE);
        }
        return FALSE;
    }
    /* Never leave LCD/backlight/touch locked if keyboard driver unloads while closed */
    if (ctx->lidAppliedClosed)
    {
        ApplyLidPowerState(ctx, FALSE);
    }
    if (ctx->hI2c != INVALID_HANDLE_VALUE)
    {
        CloseHandle(ctx->hI2c);
    }
    if (ctx->hLidClosedEvent != NULL) CloseHandle(ctx->hLidClosedEvent);
    if (ctx->hLidWakeEvent != NULL) CloseHandle(ctx->hLidWakeEvent);
    if (ctx->hIrqEvent != NULL) CloseHandle(ctx->hIrqEvent);
    DeleteCriticalSection(&ctx->cs);
    LocalFree(ctx);
    return TRUE;
}

DWORD BKB_Open(DWORD hDeviceContext, DWORD AccessCode, DWORD ShareMode)
{
    UNREFERENCED_PARAMETER(AccessCode);
    UNREFERENCED_PARAMETER(ShareMode);
    return hDeviceContext;
}

BOOL BKB_Close(DWORD hOpenContext)
{
    UNREFERENCED_PARAMETER(hOpenContext);
    return TRUE;
}

DWORD BKB_Read(DWORD hOpenContext, LPVOID pBuffer, DWORD Count)
{
    UNREFERENCED_PARAMETER(hOpenContext);
    UNREFERENCED_PARAMETER(pBuffer);
    UNREFERENCED_PARAMETER(Count);
    return 0;
}

DWORD BKB_Write(DWORD hOpenContext, LPCVOID pBuffer, DWORD Count)
{
    UNREFERENCED_PARAMETER(hOpenContext);
    UNREFERENCED_PARAMETER(pBuffer);
    UNREFERENCED_PARAMETER(Count);
    return 0;
}

DWORD BKB_Seek(DWORD hOpenContext, long Amount, DWORD Type)
{
    UNREFERENCED_PARAMETER(hOpenContext);
    UNREFERENCED_PARAMETER(Amount);
    UNREFERENCED_PARAMETER(Type);
    return (DWORD)-1;
}

BOOL BKB_IOControl(DWORD hOpenContext, DWORD dwCode,
                   PBYTE pBufIn, DWORD dwLenIn,
                   PBYTE pBufOut, DWORD dwLenOut, PDWORD pdwActualOut)
{
    BRAIN_KBD_CTX *ctx = (BRAIN_KBD_CTX *)hOpenContext;
    UNREFERENCED_PARAMETER(pBufIn);
    UNREFERENCED_PARAMETER(dwLenIn);

    if (pdwActualOut != NULL)
    {
        *pdwActualOut = 0;
    }
    if (ctx == NULL)
    {
        SetLastError(ERROR_INVALID_HANDLE);
        return FALSE;
    }

    if (dwCode == IOCTL_BRAIN_KBD_GET_STATS)
    {
        if (pBufOut == NULL || dwLenOut < sizeof(BRAIN_KBD_STATS))
        {
            SetLastError(ERROR_INSUFFICIENT_BUFFER);
            return FALSE;
        }
        EnterCriticalSection(&ctx->cs);
        memcpy(pBufOut, &ctx->stats, sizeof(BRAIN_KBD_STATS));
        LeaveCriticalSection(&ctx->cs);
        if (pdwActualOut != NULL)
        {
            *pdwActualOut = sizeof(BRAIN_KBD_STATS);
        }
        return TRUE;
    }

    if (dwCode == IOCTL_BRAIN_KBD_GET_HINGE_STATE)
    {
        BRAIN_HINGE_STATE hs;
        if (pBufOut == NULL || dwLenOut < sizeof(BRAIN_HINGE_STATE))
        {
            SetLastError(ERROR_INSUFFICIENT_BUFFER);
            return FALSE;
        }
        memset(&hs, 0, sizeof(hs));
        EnterCriticalSection(&ctx->cs);
        hs.lidClosed          = ctx->proto.lidClosed;
        hs.tabletMode         = ctx->proto.tabletMode;
        hs.usbVbusOn          = ctx->proto.usbVbusOn;
        hs.hingeControlEnable = ctx->hingeControlEnable ? 1U : 0U;
        hs.switchEvents       = ctx->proto.switchEvents;
        hs.blockedEvents      = ctx->proto.blockedEvents;
        hs.lastSwitchRaw      = ctx->proto.lastSwitchRaw;
        hs.closingDir         = ctx->proto.closingDir;
        LeaveCriticalSection(&ctx->cs);
        memcpy(pBufOut, &hs, sizeof(hs));
        if (pdwActualOut != NULL)
        {
            *pdwActualOut = sizeof(BRAIN_HINGE_STATE);
        }
        return TRUE;
    }

    SetLastError(ERROR_NOT_SUPPORTED);
    return FALSE;
}

VOID BKB_PowerUp(DWORD hDeviceContext)
{
    UNREFERENCED_PARAMETER(hDeviceContext);
}

VOID BKB_PowerDown(DWORD hDeviceContext)
{
    UNREFERENCED_PARAMETER(hDeviceContext);
}

BOOL WINAPI DllMain(HANDLE hInst, DWORD dwReason, LPVOID lpReserved)
{
    UNREFERENCED_PARAMETER(lpReserved);
    if (dwReason == DLL_PROCESS_ATTACH)
    {
        DisableThreadLibraryCalls((HINSTANCE)hInst);
    }
    return TRUE;
}
