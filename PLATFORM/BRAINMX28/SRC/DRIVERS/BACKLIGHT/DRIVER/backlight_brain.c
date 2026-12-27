/*
 * MIT License - SHARP Brain CE 6.0 BSP (BRAINMX28)
 *
 * Clean-room PW-SH1 Backlight stream driver (BKL1:).
 *
 * Hardware facts (PW-SH1 DTS + real-HW verified):
 *   - PWM output : PWM_0 on AUART1_RX (DDK_IOMUX_PWM0_0 = 0x64, MODE_02, 3.3V)
 *   - Enable GPIO: GPIO3_5 on AUART1_TX (DDK_IOMUX_AUART1_TX = 0x65, Active High)
 *   - Default PWM: 20 kHz (50,000 ns) @ 24 MHz XTAL -> PERIOD=1199, CDIV=0.
 *   - Preserves EBOOT's existing PWM_0 period/polarity if already active.
 *   - NEVER touches EVK PWM_CHANNEL_2.
 */

#pragma warning(push)
#pragma warning(disable: 4100 4115 4127 4201 4204 4214)
#include <windows.h>
#include <ceddk.h>
#include <pm.h>
#include <winioctl.h>
#pragma warning(pop)

#include "bsp.h"

#define MX28_PA_PWM                     0x80064000UL
#define MX28_PWM_MAP_SIZE               0x00001000UL

#define REG_PWM_CTRL                    0x000U
#define REG_PWM_CTRL_SET                0x004U
#define REG_PWM_CTRL_CLR                0x008U
#define REG_PWM_ACTIVE0                 0x010U
#define REG_PWM_PERIOD0                 0x020U

#define PWM_CTRL_PWM0_ENABLE            0x00000001U
#define PWM_CTRL_CLKGATE                0x40000000U
#define PWM_CTRL_SFTRST                 0x80000000U

#define PWM_PERIOD_DEFAULT              1199U       /* 24 MHz / 1200 = 20 kHz */
#define PWM_STATE_LOW                   2U
#define PWM_STATE_HIGH                  3U
#define PWM_PERIOD_STATE_DEFAULT        ((PWM_STATE_LOW << 18) | (PWM_STATE_HIGH << 16))
#define PWM_RST_POLL_MAX                100000U

#define PWSH1_BKL_PWM_PIN               DDK_IOMUX_PWM0_0      /* AUART1_RX, 0x64 */
#define PWSH1_BKL_EN_PIN                DDK_IOMUX_AUART1_TX   /* GPIO3_5,   0x65 */

#define BKL_LEVEL_MIN_VISIBLE           20U   /* ~8% floor when ON in D0 */
#define BKL_LEVEL_MAX                   255U
#define BKL_LEVEL_DEFAULT               200U

#define BKL_REG_PATH                    L"ControlPanel\\Backlight"
#define BKL_CHANGE_EVENT_NAME           L"BackLightChangeEvent"

#define IOCTL_BRAIN_BKL_GET_LEVEL       CTL_CODE(FILE_DEVICE_UNKNOWN, 3300, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_BRAIN_BKL_SET_LEVEL       CTL_CODE(FILE_DEVICE_UNKNOWN, 3301, METHOD_BUFFERED, FILE_ANY_ACCESS)

typedef struct _BRAIN_BKL_CTX {
    volatile UINT8      *pwmBase;
    CRITICAL_SECTION    cs;
    HANDLE              hChangeEvent;
    HANDLE              hStopEvent;
    HANDLE              hWorkerThread;
    CEDEVICE_POWER_STATE dx;
    DWORD               battLevel;
    DWORD               acLevel;
    DWORD               curLevel;
    UINT32              periodVal;
    UINT32              periodCfgBits;
    BOOL                useEnableGpio;
} BRAIN_BKL_CTX;

static __inline UINT32 PwmRd(volatile UINT8 *base, UINT32 off)
{
    return *(volatile UINT32 *)(base + off);
}

static __inline VOID PwmWr(volatile UINT8 *base, UINT32 off, UINT32 val)
{
    *(volatile UINT32 *)(base + off) = val;
}

static VOID ReadRegistryLevels(BRAIN_BKL_CTX *ctx)
{
    HKEY hKey = NULL;
    DWORD val = 0;
    DWORD cb = sizeof(DWORD);
    DWORD type = 0;

    if (RegOpenKeyExW(HKEY_CURRENT_USER, BKL_REG_PATH, 0, 0, &hKey) != ERROR_SUCCESS)
    {
        return;
    }

    cb = sizeof(DWORD);
    if (RegQueryValueExW(hKey, L"BattBacklightLevel", NULL, &type, (LPBYTE)&val, &cb) == ERROR_SUCCESS &&
        type == REG_DWORD)
    {
        if (val > BKL_LEVEL_MAX) val = BKL_LEVEL_MAX;
        ctx->battLevel = val;
    }

    cb = sizeof(DWORD);
    if (RegQueryValueExW(hKey, L"ACBacklightLevel", NULL, &type, (LPBYTE)&val, &cb) == ERROR_SUCCESS &&
        type == REG_DWORD)
    {
        if (val > BKL_LEVEL_MAX) val = BKL_LEVEL_MAX;
        ctx->acLevel = val;
    }

    RegCloseKey(hKey);
}

typedef DWORD (WINAPI *PFN_GET_SYS_PWR_EX2)(PSYSTEM_POWER_STATUS_EX2, DWORD, BOOL);

static BOOL IsOnAcPower(VOID)
{
    static BOOL s_resolved = FALSE;
    static PFN_GET_SYS_PWR_EX2 s_pfnGetPwr = NULL;
    SYSTEM_POWER_STATUS_EX2 sps;

    if (!s_resolved)
    {
        HMODULE hCore = GetModuleHandleW(L"coredll.dll");
        if (hCore != NULL)
        {
            s_pfnGetPwr = (PFN_GET_SYS_PWR_EX2)GetProcAddressW(hCore, L"GetSystemPowerStatusEx2");
        }
        s_resolved = TRUE;
    }
    if (s_pfnGetPwr == NULL)
    {
        return FALSE;
    }

    memset(&sps, 0, sizeof(sps));
    if (s_pfnGetPwr(&sps, sizeof(sps), FALSE) != 0)
    {
        return (sps.ACLineStatus == AC_LINE_ONLINE) ? TRUE : FALSE;
    }
    return FALSE;
}

static VOID ApplyHardwareLevelLocked(BRAIN_BKL_CTX *ctx, DWORD level)
{
    UINT32 period, duty, activeReg, periodReg;
    UINT32 effLevel;

    if (ctx->pwmBase == NULL)
    {
        return;
    }

    if (ctx->dx == D4 || ctx->dx == D3 || level == 0U)
    {
        /* Drive PWM_0 strictly LOW (both ACTIVE and INACTIVE states = LOW), then disable PWM0 + GPIO3_5 */
        period = (ctx->periodVal >= 16U) ? ctx->periodVal : PWM_PERIOD_DEFAULT;
        periodReg = (ctx->periodCfgBits & 0xFFF00000U) |
                    (PWM_STATE_LOW << 18) | (PWM_STATE_LOW << 16) |
                    (period & 0xFFFFU);
        PwmWr(ctx->pwmBase, REG_PWM_ACTIVE0, 0U);
        PwmWr(ctx->pwmBase, REG_PWM_PERIOD0, periodReg);
        PwmWr(ctx->pwmBase, REG_PWM_CTRL_CLR, PWM_CTRL_PWM0_ENABLE);
        if (ctx->useEnableGpio)
        {
            DDKGpioWriteDataPin(PWSH1_BKL_EN_PIN, 0);
        }
        ctx->curLevel = 0U;
        return;
    }

    effLevel = level;
    if (ctx->dx == D2)
    {
        effLevel = (effLevel > 64U) ? (effLevel / 3U) : effLevel;
    }
    else if (ctx->dx == D1)
    {
        effLevel = (effLevel > 96U) ? ((effLevel * 2U) / 3U) : effLevel;
    }
    if (effLevel < BKL_LEVEL_MIN_VISIBLE)
    {
        effLevel = BKL_LEVEL_MIN_VISIBLE;
    }
    if (effLevel > BKL_LEVEL_MAX)
    {
        effLevel = BKL_LEVEL_MAX;
    }

    period = (ctx->periodVal >= 16U) ? ctx->periodVal : PWM_PERIOD_DEFAULT;
    duty = (effLevel * (period + 1U)) / BKL_LEVEL_MAX;
    if (duty < 1U)
    {
        duty = 1U;
    }
    if (duty > period)
    {
        duty = period;
    }

    /* Program PWM_0 ACTIVE0/PERIOD0 and enable PWM0 + GPIO3_5 enable */
    activeReg = (duty << 16) | 0U;
    periodReg = (ctx->periodCfgBits & 0xFFFF0000U) | (period & 0xFFFFU);

    PwmWr(ctx->pwmBase, REG_PWM_ACTIVE0, activeReg);
    PwmWr(ctx->pwmBase, REG_PWM_PERIOD0, periodReg);
    PwmWr(ctx->pwmBase, REG_PWM_CTRL_SET, PWM_CTRL_PWM0_ENABLE);

    if (ctx->useEnableGpio)
    {
        DDKGpioWriteDataPin(PWSH1_BKL_EN_PIN, 1);
    }
    ctx->curLevel = effLevel;
}

static VOID RefreshFromRegistry(BRAIN_BKL_CTX *ctx)
{
    BOOL onAc = IsOnAcPower();
    DWORD target;
    EnterCriticalSection(&ctx->cs);
    ReadRegistryLevels(ctx);
    target = onAc ? ctx->acLevel : ctx->battLevel;
    ApplyHardwareLevelLocked(ctx, target);
    LeaveCriticalSection(&ctx->cs);
}

static DWORD WINAPI BklWatchThread(LPVOID lpParam)
{
    BRAIN_BKL_CTX *ctx = (BRAIN_BKL_CTX *)lpParam;
    HANDLE handles[2];

    handles[0] = ctx->hStopEvent;
    handles[1] = ctx->hChangeEvent;

    for (;;)
    {
        DWORD res = WaitForMultipleObjects(2, handles, FALSE, INFINITE);
        if (res == WAIT_OBJECT_0)
        {
            break;
        }
        if (res == (WAIT_OBJECT_0 + 1))
        {
            RefreshFromRegistry(ctx);
        }
        else if (res == WAIT_FAILED)
        {
            Sleep(100);
        }
    }
    return 0;
}

static BOOL InitPwmHardware(BRAIN_BKL_CTX *ctx)
{
    PHYSICAL_ADDRESS pa;
    UINT32 ctrl, act0, per0, poll;
    DDK_GPIO_CFG gpioCfg;

    pa.QuadPart = MX28_PA_PWM;
    ctx->pwmBase = (volatile UINT8 *)MmMapIoSpace(pa, MX28_PWM_MAP_SIZE, FALSE);
    if (ctx->pwmBase == NULL)
    {
        RETAILMSG(1, (L"[BKL] ERROR: MmMapIoSpace(PWM) failed\r\n"));
        return FALSE;
    }

    ctrl = PwmRd(ctx->pwmBase, REG_PWM_CTRL);
    act0 = PwmRd(ctx->pwmBase, REG_PWM_ACTIVE0);
    per0 = PwmRd(ctx->pwmBase, REG_PWM_PERIOD0);
    RETAILMSG(1, (L"[BKL] EBOOT PWM0 state: CTRL=0x%08X ACT0=0x%08X PER0=0x%08X\r\n",
                  ctrl, act0, per0));

    /* Ungate PWM block if needed without disturbing active channels */
    if ((ctrl & PWM_CTRL_SFTRST) != 0U)
    {
        PwmWr(ctx->pwmBase, REG_PWM_CTRL_CLR, PWM_CTRL_SFTRST);
        for (poll = 0U; poll < PWM_RST_POLL_MAX; poll++)
        {
            if ((PwmRd(ctx->pwmBase, REG_PWM_CTRL) & PWM_CTRL_SFTRST) == 0U)
            {
                break;
            }
        }
        ctrl = PwmRd(ctx->pwmBase, REG_PWM_CTRL);
    }
    if ((ctrl & PWM_CTRL_CLKGATE) != 0U)
    {
        PwmWr(ctx->pwmBase, REG_PWM_CTRL_CLR, PWM_CTRL_CLKGATE);
    }

    /* Preserve EBOOT PWM0 period/polarity if already active; else use 20 kHz default */
    if ((ctrl & PWM_CTRL_PWM0_ENABLE) != 0U && (per0 & 0xFFFFU) >= 16U)
    {
        ctx->periodVal     = per0 & 0xFFFFU;
        ctx->periodCfgBits = per0 & 0xFFFF0000U;
    }
    else
    {
        ctx->periodVal     = PWM_PERIOD_DEFAULT;
        ctx->periodCfgBits = PWM_PERIOD_STATE_DEFAULT;
    }

    /* Configure PW-SH1 PWM_0 pin (AUART1_RX = 0x64, MODE_02, explicit 3.3V) */
    DDKIomuxSetPinMux(PWSH1_BKL_PWM_PIN, DDK_IOMUX_MODE_02);
    DDKIomuxSetPadConfig(PWSH1_BKL_PWM_PIN,
                         DDK_IOMUX_PAD_DRIVE_4MA,
                         DDK_IOMUX_PAD_PULL_DISABLE,
                         DDK_IOMUX_PAD_VOLTAGE_3V3);

    /* Configure GPIO3_5 backlight enable (AUART1_TX = 0x65, Active High, 3.3V).
     * Latch output HIGH before enabling DOE to avoid any momentary low glitch. */
    DDKIomuxSetPinMux(PWSH1_BKL_EN_PIN, DDK_IOMUX_MODE_GPIO);
    DDKIomuxSetPadConfig(PWSH1_BKL_EN_PIN,
                         DDK_IOMUX_PAD_DRIVE_4MA,
                         DDK_IOMUX_PAD_PULL_DISABLE,
                         DDK_IOMUX_PAD_VOLTAGE_3V3);
    DDKGpioWriteDataPin(PWSH1_BKL_EN_PIN, 1);
    memset(&gpioCfg, 0, sizeof(gpioCfg));
    gpioCfg.DDK_PIN_IO = DDK_GPIO_OUTPUT;
    DDKGpioConfig(PWSH1_BKL_EN_PIN, gpioCfg);
    ctx->useEnableGpio = TRUE;

    return TRUE;
}

DWORD BKL_Init(LPCTSTR pContext, LPCVOID lpvBusContext)
{
    BRAIN_BKL_CTX *ctx;
    UNREFERENCED_PARAMETER(pContext);
    UNREFERENCED_PARAMETER(lpvBusContext);

    ctx = (BRAIN_BKL_CTX *)LocalAlloc(LPTR, sizeof(BRAIN_BKL_CTX));
    if (ctx == NULL)
    {
        return 0;
    }

    InitializeCriticalSection(&ctx->cs);
    ctx->dx        = D0;
    ctx->battLevel = BKL_LEVEL_DEFAULT;
    ctx->acLevel   = BKL_LEVEL_DEFAULT;
    ctx->curLevel  = BKL_LEVEL_DEFAULT;

    if (!InitPwmHardware(ctx))
    {
        goto fail;
    }

    ctx->hChangeEvent = CreateEventW(NULL, FALSE, FALSE, BKL_CHANGE_EVENT_NAME);
    ctx->hStopEvent   = CreateEventW(NULL, TRUE, FALSE, NULL);
    if (ctx->hChangeEvent == NULL || ctx->hStopEvent == NULL)
    {
        goto fail;
    }

    RefreshFromRegistry(ctx);

    ctx->hWorkerThread = CreateThread(NULL, 0, BklWatchThread, ctx, 0, NULL);
    if (ctx->hWorkerThread == NULL)
    {
        goto fail;
    }

    RETAILMSG(1, (L"[BKL] PW-SH1 PWM_0 backlight ready (period=%u level=%lu)\r\n",
                  ctx->periodVal, ctx->curLevel));
    return (DWORD)ctx;

fail:
    if (ctx->hChangeEvent != NULL) CloseHandle(ctx->hChangeEvent);
    if (ctx->hStopEvent != NULL) CloseHandle(ctx->hStopEvent);
    if (ctx->pwmBase != NULL) MmUnmapIoSpace((PVOID)ctx->pwmBase, MX28_PWM_MAP_SIZE);
    DeleteCriticalSection(&ctx->cs);
    LocalFree(ctx);
    return 0;
}

BOOL BKL_Deinit(DWORD hDeviceContext)
{
    BRAIN_BKL_CTX *ctx = (BRAIN_BKL_CTX *)hDeviceContext;
    BOOL stopped = TRUE;

    if (ctx == NULL)
    {
        return FALSE;
    }

    if (ctx->hStopEvent != NULL) SetEvent(ctx->hStopEvent);
    if (ctx->hWorkerThread != NULL)
    {
        stopped = (WaitForSingleObject(ctx->hWorkerThread, 2000) == WAIT_OBJECT_0);
        CloseHandle(ctx->hWorkerThread);
        ctx->hWorkerThread = NULL;
    }

    if (stopped)
    {
        if (ctx->hChangeEvent != NULL) CloseHandle(ctx->hChangeEvent);
        if (ctx->hStopEvent != NULL) CloseHandle(ctx->hStopEvent);
        if (ctx->pwmBase != NULL) MmUnmapIoSpace((PVOID)ctx->pwmBase, MX28_PWM_MAP_SIZE);
        DeleteCriticalSection(&ctx->cs);
        LocalFree(ctx);
    }
    return TRUE;
}

DWORD BKL_Open(DWORD hDeviceContext, DWORD AccessCode, DWORD ShareMode)
{
    UNREFERENCED_PARAMETER(AccessCode);
    UNREFERENCED_PARAMETER(ShareMode);
    return hDeviceContext;
}

BOOL BKL_Close(DWORD hOpenContext)
{
    UNREFERENCED_PARAMETER(hOpenContext);
    return TRUE;
}

DWORD BKL_Read(DWORD hOpenContext, LPVOID pBuffer, DWORD Count)
{
    UNREFERENCED_PARAMETER(hOpenContext);
    UNREFERENCED_PARAMETER(pBuffer);
    UNREFERENCED_PARAMETER(Count);
    return 0;
}

DWORD BKL_Write(DWORD hOpenContext, LPCVOID pBuffer, DWORD Count)
{
    UNREFERENCED_PARAMETER(hOpenContext);
    UNREFERENCED_PARAMETER(pBuffer);
    UNREFERENCED_PARAMETER(Count);
    return 0;
}

DWORD BKL_Seek(DWORD hOpenContext, long Amount, WORD Type)
{
    UNREFERENCED_PARAMETER(hOpenContext);
    UNREFERENCED_PARAMETER(Amount);
    UNREFERENCED_PARAMETER(Type);
    return (DWORD)-1;
}

VOID BKL_PowerDown(DWORD hDeviceContext)
{
    UNREFERENCED_PARAMETER(hDeviceContext);
}

VOID BKL_PowerUp(DWORD hDeviceContext)
{
    UNREFERENCED_PARAMETER(hDeviceContext);
}

BOOL BKL_IOControl(DWORD hOpenContext, DWORD dwCode,
                   PBYTE pBufIn, DWORD dwLenIn,
                   PBYTE pBufOut, DWORD dwLenOut,
                   PDWORD pdwActualOut)
{
    BRAIN_BKL_CTX *ctx = (BRAIN_BKL_CTX *)hOpenContext;

    if (ctx == NULL)
    {
        SetLastError(ERROR_INVALID_HANDLE);
        return FALSE;
    }

    switch (dwCode)
    {
    case IOCTL_POWER_CAPABILITIES:
        if (pBufOut == NULL || dwLenOut < sizeof(POWER_CAPABILITIES))
        {
            SetLastError(ERROR_INVALID_PARAMETER);
            return FALSE;
        }
        {
            PPOWER_CAPABILITIES ppc = (PPOWER_CAPABILITIES)pBufOut;
            memset(ppc, 0, sizeof(*ppc));
            ppc->DeviceDx = DX_MASK(D0) | DX_MASK(D1) | DX_MASK(D2) | DX_MASK(D4);
            if (pdwActualOut != NULL)
            {
                *pdwActualOut = sizeof(*ppc);
            }
            return TRUE;
        }

    case IOCTL_POWER_QUERY:
        if (pBufOut == NULL || dwLenOut < sizeof(CEDEVICE_POWER_STATE))
        {
            SetLastError(ERROR_INVALID_PARAMETER);
            return FALSE;
        }
        {
            CEDEVICE_POWER_STATE reqDx = *(PCEDEVICE_POWER_STATE)pBufOut;
            if (!VALID_DX(reqDx))
            {
                SetLastError(ERROR_INVALID_PARAMETER);
                return FALSE;
            }
            if (pdwActualOut != NULL)
            {
                *pdwActualOut = sizeof(CEDEVICE_POWER_STATE);
            }
            return TRUE;
        }

    case IOCTL_POWER_SET:
        if (pBufOut == NULL || dwLenOut < sizeof(CEDEVICE_POWER_STATE))
        {
            SetLastError(ERROR_INVALID_PARAMETER);
            return FALSE;
        }
        {
            CEDEVICE_POWER_STATE reqDx = *(PCEDEVICE_POWER_STATE)pBufOut;
            BOOL onAc;
            DWORD target;
            if (!VALID_DX(reqDx))
            {
                SetLastError(ERROR_INVALID_PARAMETER);
                return FALSE;
            }
            if (reqDx == D3)
            {
                reqDx = D4;
            }
            onAc = IsOnAcPower();
            EnterCriticalSection(&ctx->cs);
            ctx->dx = reqDx;
            target = onAc ? ctx->acLevel : ctx->battLevel;
            ApplyHardwareLevelLocked(ctx, target);
            LeaveCriticalSection(&ctx->cs);

            *(PCEDEVICE_POWER_STATE)pBufOut = reqDx;
            if (pdwActualOut != NULL)
            {
                *pdwActualOut = sizeof(CEDEVICE_POWER_STATE);
            }
            return TRUE;
        }

    case IOCTL_POWER_GET:
        if (pBufOut == NULL || dwLenOut < sizeof(CEDEVICE_POWER_STATE))
        {
            SetLastError(ERROR_INVALID_PARAMETER);
            return FALSE;
        }
        EnterCriticalSection(&ctx->cs);
        *(PCEDEVICE_POWER_STATE)pBufOut = ctx->dx;
        LeaveCriticalSection(&ctx->cs);
        if (pdwActualOut != NULL)
        {
            *pdwActualOut = sizeof(CEDEVICE_POWER_STATE);
        }
        return TRUE;

    case IOCTL_BRAIN_BKL_GET_LEVEL:
        if (pBufOut == NULL || dwLenOut < sizeof(DWORD))
        {
            SetLastError(ERROR_INVALID_PARAMETER);
            return FALSE;
        }
        EnterCriticalSection(&ctx->cs);
        *(DWORD *)pBufOut = ctx->curLevel;
        LeaveCriticalSection(&ctx->cs);
        if (pdwActualOut != NULL)
        {
            *pdwActualOut = sizeof(DWORD);
        }
        return TRUE;

    case IOCTL_BRAIN_BKL_SET_LEVEL:
        if (pBufIn == NULL || dwLenIn < sizeof(DWORD))
        {
            SetLastError(ERROR_INVALID_PARAMETER);
            return FALSE;
        }
        {
            DWORD req = *(const DWORD *)pBufIn;
            if (req > BKL_LEVEL_MAX) req = BKL_LEVEL_MAX;
            EnterCriticalSection(&ctx->cs);
            ctx->battLevel = req;
            ctx->acLevel   = req;
            ctx->dx        = (req == 0U) ? D4 : D0;
            ApplyHardwareLevelLocked(ctx, req);
            LeaveCriticalSection(&ctx->cs);
            return TRUE;
        }

    default:
        SetLastError(ERROR_NOT_SUPPORTED);
        return FALSE;
    }
}

BOOL WINAPI DllMain(HANDLE hInst, DWORD dwReason, LPVOID lpReserved)
{
    UNREFERENCED_PARAMETER(lpReserved);
    if (dwReason == DLL_PROCESS_ATTACH)
    {
        DisableThreadLibraryCalls((HMODULE)hInst);
    }
    return TRUE;
}
