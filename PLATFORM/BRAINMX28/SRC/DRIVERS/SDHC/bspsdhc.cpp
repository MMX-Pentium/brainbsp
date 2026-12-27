/*
 * MIT License - SHARP Brain CE 6.0 BSP (BRAINMX28)
 *
 * Clean-room PW-SH1 board-level SDHC callbacks + SHC_Init safety gate.
 *
 * Hardware & Safety Invariants (PW-SH1 / i.MX28):
 *   - External microSD ONLY: SSP1 (PDK1_9 Index=2 -> dwSSPIndex=1).
 *   - Internal eMMC (SSP0 / Index=1 / dwSSPIndex=0) is STRICTLY FORBIDDEN:
 *       1) BrainShcInit() reads registry "Index" BEFORE calling PDK1_9 SHC_Init()
 *          or SDInitialize() and immediately returns 0 if Index != 2.
 *       2) Every BSPSDHC* callback rejects dwIndex != 1 without touching MMIO.
 *   - 4-bit bus ONLY on GPMI_D00..D03 (DDK_IOMUX_SSP1_D0_0..D3_0),
 *     GPMI_RDY1 (DDK_IOMUX_SSP1_CMD_0), GPMI_WRN (DDK_IOMUX_SSP1_SCK_0) at
 *     explicit DDK_IOMUX_PAD_VOLTAGE_3V3 (NEVER touches GPMI_D04..D07).
 *   - Clocking   : REF_IO0 = 432 MHz (IO0FRAC=20, stably ungated), SSP1 = 144 MHz
 *                  (in-spec <= 160 MHz; yields 100 kHz init / 24 MHz FS / 36 MHz HS).
 *   - Card Detect: PW-SH1 has no hardware CD GPIO; software hot-plug polling
 *                  (CMD13 when mounted, CMD0+CMD8/CMD55/CMD1 when unmounted).
 *   - Slot Power : GPIO2_21 (DDK_IOMUX_SSP2_D5, 0x55, Active Low: 0=ON, 1=OFF).
 *   - Write Protect: always FALSE (microSD has no physical WP switch).
 *   - 8-bit & DDR mode: always FALSE.
 */

#pragma warning(push)
#pragma warning(disable: 4100 4115 4127 4201 4204 4214)
#include "bsp.h"
#include "sdhc.h"
#include "image_cfg.h"
#pragma warning(pop)

/* PW-SH1 external microSD slot constants */
#define PWSH1_SD_ALLOWED_REG_INDEX  2UL
#define PWSH1_SD_ALLOWED_SSP_INDEX  1UL

#define PWSH1_SD_CD_PIN             DDK_IOMUX_SSP1_CARD_DETECT  /* Bank 0 Pin 20 (0x14), Active Low */
#define PWSH1_SD_CD_BIT             (1UL << 20)
#define PWSH1_SD_CD_IRQ             IRQ_GPIO0_PIN20

#define PWSH1_SD_PWR_PIN            DDK_IOMUX_SSP2_D5           /* Bank 2 Pin 21 (0x55), Active Low */

/* Provided by sdhc_mx28_fsl_v2_pdk1_9.lib (C++ linkage) */
extern DWORD SHC_Init(LPCTSTR pContext);
extern BOOL  SHC_Deinit(DWORD hDeviceContext);
extern void  ProcessCardInsertion(void *pContext);
extern void  ProcessCardRemoval(void *pContext);
extern PVOID pv_HWregCLKCTRL;
extern PVOID pv_HWregSSP1;

/* Required by PDK1_9 HW_PINCTRL_* register macros */
PVOID pv_HWregPINCTRL = NULL;

/* Forward declarations for pin/power/thread helpers */
static VOID SetExternalSdPower(BOOL bEnable);
static VOID ConfigSsp1PinsForSd4Bit(VOID);
static VOID ConfigSsp1PinsToGpioLow(VOID);
static VOID StopPollThread(VOID);

/* Direct SSP1 register offsets (i.MX28 RM / regsssp.h) - SSP1 ONLY */
#define SSP1_OFF_CTRL0      0x000U
#define SSP1_OFF_CTRL0_SET  0x004U
#define SSP1_OFF_CTRL0_CLR  0x008U
#define SSP1_OFF_CMD0       0x010U
#define SSP1_OFF_CMD0_SET   0x014U
#define SSP1_OFF_CMD0_CLR   0x018U
#define SSP1_OFF_CMD1       0x020U
#define SSP1_OFF_XFER_SIZE  0x030U
#define SSP1_OFF_BLOCK_SIZE 0x040U
#define SSP1_OFF_TIMING     0x070U
#define SSP1_OFF_CTRL1      0x080U
#define SSP1_OFF_CTRL1_CLR  0x088U
#define SSP1_OFF_STATUS     0x100U

static __inline UINT32 Ssp1Rd(UINT32 off)
{
    return *(volatile UINT32 *)((volatile UINT8 *)pv_HWregSSP1 + off);
}

static __inline VOID Ssp1Wr(UINT32 off, UINT32 val)
{
    *(volatile UINT32 *)((volatile UINT8 *)pv_HWregSSP1 + off) = val;
}

/* Local CLKCTRL & shared DDK_CLK_CONFIG mappings for safe 144 MHz SSP1 init */
static PVOID s_pvClkCtrl = NULL;
static PDDK_CLK_CONFIG s_pClkCfg = NULL;
static BOOL  s_refIo0Held = FALSE;
static PSD_BUS_REQUEST_HANDLER s_pfnOrigBusReq = NULL;
static DWORD s_sdErrCount = 0U;

/* Software card-presence polling state (PW-SH1 has no hardware CD GPIO) */
static volatile LONG  s_cardPresent    = 1;     /* Card booted EDSA1EXE.BIN */
static volatile DWORD s_cardRca        = 0U;    /* Captured from CMD7 (RCA << 16) */
static volatile DWORD s_lastBusReqTick = 0U;
static volatile DWORD s_insertTick     = 0U;
static HANDLE s_hPollThread    = NULL;
static HANDLE s_hPollStopEvent = NULL;
static HANDLE s_hPollWakeEvent = NULL;

#define PWSH1_SD_POLL_INTERVAL_MS   1000U
#define PWSH1_SD_IDLE_GUARD_MS      500U
#define PWSH1_SD_ENUM_TIMEOUT_MS    5000U
#define PWSH1_SD_TIMING_INIT        0xFFFF3C17UL /* 144 MHz / (60 * (23 + 1)) = 100 kHz */

/*
 * Configures REF_IO0 = 432 MHz (IO0FRAC=20, stably ungated via 8-bit FRAC0
 * byte-3 access) and SSP1 = REF_IO0 / 3 = 144 MHz (strictly <= 160 MHz i.MX28
 * silicon max). Holding a rootRefCount on REF_IO0 prevents PDK1_9's per-command
 * SDHCClockGate() from toggling CLKGATEIO0 without waiting for IO0_STABLE, and
 * keeping SSP1 at 144 MHz ensures PDK1_9 SetClockRate() always hits bSkip=TRUE
 * (100 kHz init / 24 MHz Full-Speed / 36 MHz High-Speed) instead of jumping to
 * the out-of-spec 240 MHz SSP_CLK.
 */
static BOOL InitSafeSsp1Clock144MHz(VOID)
{
    volatile UINT8 *pFrac0;
    volatile UINT32 *pFrac0Word;
    volatile UINT32 *pSsp1Clk;
    UINT32 prevStable, poll;

    if (s_pvClkCtrl == NULL)
    {
        PHYSICAL_ADDRESS pa;
        pa.QuadPart = CSP_BASE_REG_PA_CLKCTRL;
        s_pvClkCtrl = (PVOID)MmMapIoSpace(pa, 0x1000, FALSE);
        if (s_pvClkCtrl == NULL)
        {
            RETAILMSG(1, (L"[SDHC] ERROR: MmMapIoSpace(CLKCTRL) failed\r\n"));
            return FALSE;
        }
    }

    if (s_pClkCfg == NULL)
    {
        PHYSICAL_ADDRESS pa;
        pa.QuadPart = IMAGE_WINCE_DDKCLK_RAM_PA_START;
        s_pClkCfg = (PDDK_CLK_CONFIG)MmMapIoSpace(pa, IMAGE_WINCE_DDKCLK_RAM_SIZE, FALSE);
        if (s_pClkCfg == NULL)
        {
            RETAILMSG(1, (L"[SDHC] ERROR: MmMapIoSpace(DDKCLK) failed\r\n"));
            return FALSE;
        }
    }

    pFrac0     = (volatile UINT8 *)s_pvClkCtrl + 0x1B0U;
    pFrac0Word = (volatile UINT32 *)((volatile UINT8 *)s_pvClkCtrl + 0x1B0U);
    pSsp1Clk   = (volatile UINT32 *)((volatile UINT8 *)s_pvClkCtrl + 0x0A0U);

    /* 8-bit access to FRAC0 byte 3 (IO0FRAC) ONLY - never disturbs CPU/EMI/IO1 */
    pFrac0[3 + 4] = 0x80U;              /* SET CLKGATEIO0 */
    pFrac0[3]     = (UINT8)(0x80U | 20U); /* IO0FRAC=20 -> 480*18/20 = 432 MHz */
    prevStable    = (*pFrac0Word) & (1UL << 30); /* BM_CLKCTRL_FRAC0_IO0_STABLE */
    pFrac0[3 + 8] = 0x80U;              /* CLR CLKGATEIO0 */

    for (poll = 0U; poll < 100000U; poll++)
    {
        if (((*pFrac0Word) & (1UL << 30)) != prevStable)
        {
            break;
        }
    }

    /* Update shared DDK_CLK_CONFIG and hold REF_IO0 active across SD commands */
    DDKClockLock();
    s_pClkCfg->clockFreq[DDK_CLOCK_SIGNAL_REF_IO0] = 432000000U;
    if (!s_refIo0Held)
    {
        s_pClkCfg->rootRefCount[DDK_CLOCK_BAUD_SOURCE_REF_IO0]++;
        s_refIo0Held = TRUE;
    }
    DDKClockUnlock();

    /* Switch SSP1 to REF_IO0 / 3 = 144 MHz (in-spec <= 160 MHz).
     * Temporarily clear CLKGATE so BUSY clears promptly if previously gated. */
    {
        UINT32 wasGated;
        DDKClockLock();
        wasGated = (*pSsp1Clk) & (1UL << 31);
        if (wasGated != 0U)
        {
            *pSsp1Clk &= ~(1UL << 31);
        }
        DDKClockUnlock();

        if (!DDKClockConfigBaud(DDK_CLOCK_SIGNAL_SSP1, DDK_CLOCK_BAUD_SOURCE_REF_IO0, 3U))
        {
            if (wasGated != 0U)
            {
                DDKClockLock();
                *pSsp1Clk |= (1UL << 31);
                DDKClockUnlock();
            }
            RETAILMSG(1, (L"[SDHC] WARN: DDKClockConfigBaud(SSP1, REF_IO0, 3) failed\r\n"));
            return FALSE;
        }

        for (poll = 0U; poll < 100000U; poll++)
        {
            if (((*pSsp1Clk) & (1UL << 29)) == 0U) /* HW_CLKCTRL_SSP1.BUSY == 0 */
            {
                break;
            }
        }

        if (wasGated != 0U)
        {
            DDKClockLock();
            *pSsp1Clk |= (1UL << 31);
            DDKClockUnlock();
        }
    }

    RETAILMSG(1, (L"[SDHC] Safe SSP1 clock ready: REF_IO0=432MHz, SSP1=144MHz (CLK1=%08X F0=%08X)\r\n",
                  *pSsp1Clk, *pFrac0Word));
    return TRUE;
}

static SD_API_STATUS BrainBusRequestHandler(PSDCARD_HC_CONTEXT pHCContext,
                                            DWORD Slot,
                                            PSD_BUS_REQUEST pRequest)
{
    SD_API_STATUS st;
    PSDHC_HARDWARE_CONTEXT pHw = GetExtensionFromHCDContext(PSDHC_HARDWARE_CONTEXT, pHCContext);
    UINT32 cmdCode = 0U;
    DWORD  cmdArg = 0U;
    SD_TRANSFER_CLASS xferClass = SD_COMMAND;
    DWORD  numBlocks = 0U;
    DWORD  blockSize = 0U;

    if (pHw == NULL || pHw->runContext.dwSSPIndex != PWSH1_SD_ALLOWED_SSP_INDEX ||
        s_pfnOrigBusReq == NULL)
    {
        return SD_API_STATUS_INVALID_PARAMETER;
    }

    /* Snapshot pRequest fields BEFORE invoking PDK1_9 handler (for async PENDING
     * requests, ControllerIst can complete and recycle pRequest before return). */
    if (pRequest != NULL)
    {
        cmdCode   = (UINT32)pRequest->CommandCode;
        cmdArg    = pRequest->CommandArgument;
        xferClass = pRequest->TransferClass;
        numBlocks = pRequest->NumBlocks;
        blockSize = pRequest->BlockSize;
    }

    s_lastBusReqTick = GetTickCount();
    st = s_pfnOrigBusReq(pHCContext, Slot, pRequest);
    s_lastBusReqTick = GetTickCount();

    /* Capture active card RCA when SDBus selects/deselects card via CMD7 */
    if (pRequest != NULL && cmdCode == 7U &&
        (st == SD_API_STATUS_SUCCESS ||
         st == SD_API_STATUS_FAST_PATH_SUCCESS ||
         st == SD_API_STATUS_PENDING))
    {
        DWORD newRca = cmdArg & 0xFFFF0000UL;
        if (newRca != s_cardRca)
        {
            s_cardRca = newRca;
            RETAILMSG(1, (L"[SDHC] Card selected: RCA=0x%04X\r\n", (newRca >> 16)));
        }
    }

    /* For completed synchronous/fast-path writes, ensure SSP1 finishes clocking
     * write CRC/busy before idle gating (never spin on async PENDING requests). */
    if (pRequest != NULL && xferClass == SD_WRITE && st != SD_API_STATUS_PENDING)
    {
        SDHCDAcquireHCLock(pHCContext);
        if (pv_HWregSSP1 != NULL && s_pvClkCtrl != NULL && !pHw->runContext.bUseDMA)
        {
            volatile UINT32 *pSsp1Clk = (volatile UINT32 *)((volatile UINT8 *)s_pvClkCtrl + 0x0A0U);
            UINT32 wasGated;
            DWORD t0 = GetTickCount();

            DDKClockLock();
            wasGated = (*pSsp1Clk) & (1UL << 31);
            if (wasGated != 0U)
            {
                *pSsp1Clk &= ~(1UL << 31);
            }
            DDKClockUnlock();

            while (((Ssp1Rd(SSP1_OFF_CTRL0) & BM_SSP_CTRL0_RUN) != 0U ||
                    (Ssp1Rd(SSP1_OFF_STATUS) & (BM_SSP_STATUS_BUSY | BM_SSP_STATUS_DATA_BUSY | BM_SSP_STATUS_CMD_BUSY)) != 0U) &&
                   (GetTickCount() - t0) < 50U)
            {
                Sleep(0);
            }

            if (wasGated != 0U)
            {
                DDKClockLock();
                *pSsp1Clk |= (1UL << 31);
                DDKClockUnlock();
            }
        }
        SDHCDReleaseHCLock(pHCContext);
    }

    if (!SD_API_SUCCESS(st) && st != SD_API_STATUS_PENDING)
    {
        /* Log real post-enumeration I/O errors (suppress expected CMD5/CMD1 probe timeouts) */
        if (s_cardRca != 0U)
        {
            s_sdErrCount++;
            if (s_sdErrCount <= 16U)
            {
                UINT32 c1 = 0U, stat = 0U, tim = 0U;
                SDHCDAcquireHCLock(pHCContext);
                if (pv_HWregSSP1 != NULL)
                {
                    tim  = Ssp1Rd(SSP1_OFF_TIMING);
                    c1   = Ssp1Rd(SSP1_OFF_CTRL1);
                    stat = Ssp1Rd(SSP1_OFF_STATUS);
                }
                SDHCDReleaseHCLock(pHCContext);
                RETAILMSG(1, (L"[SDHC] ERR#%lu CMD%u tc=%u blk=%ux%u st=0x%08X C1=%08X ST=%08X TIM=%08X\r\n",
                              s_sdErrCount, cmdCode, (UINT32)xferClass,
                              numBlocks, blockSize, (UINT32)st, c1, stat, tim));
            }
        }

        /* Wake card-presence poller quickly if a live card stopped responding */
        if (st == SD_API_STATUS_RESPONSE_TIMEOUT &&
            s_cardPresent != 0 && s_cardRca != 0U && s_hPollWakeEvent != NULL)
        {
            SetEvent(s_hPollWakeEvent);
        }
    }

    return st;
}

/*
 * Sends a single command-only SD probe on SSP1 while caller holds HC lock,
 * has masked dwSysIntr, and has ungated HW_CLKCTRL_SSP1.
 * Uses a real-time GetTickCount() deadline (independent of CPU/HBUS speed).
 * Returns TRUE if command completed without timeout or response error.
 */
static BOOL ProbeSsp1Cmd(UINT8 cmd, UINT32 arg, BOOL getResp, BOOL ignoreCrc)
{
    UINT32 ctrl0, c1;
    DWORD t0;
    BOOL done = FALSE;

    if (pv_HWregSSP1 == NULL)
    {
        return FALSE;
    }

    t0 = GetTickCount();
    for (;;)
    {
        UINT32 st = Ssp1Rd(SSP1_OFF_STATUS);
        if ((st & (BM_SSP_STATUS_BUSY | BM_SSP_STATUS_DATA_BUSY | BM_SSP_STATUS_CMD_BUSY)) == 0U)
        {
            break;
        }
        if ((GetTickCount() - t0) >= 25U)
        {
            /* DAT0 held low (DATA_BUSY) during NAND flash write/erase proves a card is present */
            if (cmd == 13 && (st & BM_SSP_STATUS_DATA_BUSY) != 0U)
            {
                return TRUE;
            }
            return FALSE;
        }
    }

    Ssp1Wr(SSP1_OFF_CTRL0_CLR, 0xEFFFFFFFU);
    Ssp1Wr(SSP1_OFF_CMD0_CLR,  0xFFFFFFFFU);
    Ssp1Wr(SSP1_OFF_XFER_SIZE, 0U);
    Ssp1Wr(SSP1_OFF_BLOCK_SIZE, 0U);

    Ssp1Wr(SSP1_OFF_CMD0_SET, BF_SSP_CMD0_CMD(cmd));
    Ssp1Wr(SSP1_OFF_CMD1, arg);

    ctrl0 = BM_SSP_CTRL0_ENABLE | BM_SSP_CTRL0_WAIT_FOR_IRQ;
    if (getResp)
    {
        ctrl0 |= BM_SSP_CTRL0_GET_RESP;
    }
    if (ignoreCrc)
    {
        ctrl0 |= BM_SSP_CTRL0_IGNORE_CRC;
    }

    Ssp1Wr(SSP1_OFF_CTRL1_CLR, 0xAAA08000U);
    Ssp1Wr(SSP1_OFF_CTRL0, ctrl0);
    Ssp1Wr(SSP1_OFF_CTRL0_SET, BM_SSP_CTRL0_RUN);

    t0 = GetTickCount();
    for (;;)
    {
        if ((Ssp1Rd(SSP1_OFF_CTRL0) & BM_SSP_CTRL0_RUN) == 0U)
        {
            done = TRUE;
            break;
        }
        if ((GetTickCount() - t0) >= 25U)
        {
            break;
        }
    }

    c1 = Ssp1Rd(SSP1_OFF_CTRL1);
    Ssp1Wr(SSP1_OFF_CTRL1_CLR, 0xAAA08000U);

    if (!done)
    {
        return FALSE;
    }
    if (getResp && ((c1 & (BM_SSP_CTRL1_RESP_TIMEOUT_IRQ | BM_SSP_CTRL1_RESP_ERR_IRQ)) != 0U))
    {
        return FALSE;
    }
    return TRUE;
}

static BOOL IsSdMountBootable(VOID)
{
    HKEY hKey = NULL;
    DWORD val = 0U, cb = sizeof(DWORD), type = 0U;
    BOOL bootable = FALSE;

    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE,
                      L"System\\StorageManager\\Profiles\\SDMemory",
                      0, 0, &hKey) == ERROR_SUCCESS)
    {
        if (RegQueryValueExW(hKey, L"MountAsBootable", NULL, &type,
                             (LPBYTE)&val, &cb) == ERROR_SUCCESS &&
            type == REG_DWORD && val != 0U)
        {
            bootable = TRUE;
        }
        RegCloseKey(hKey);
    }
    return bootable;
}

/*
 * Software card-detect polling thread (PW-SH1 has no hardware CD GPIO):
 *   - Mounted  : periodically probes CMD13(RCA) when bus is idle; 2 misses
 *                (4 misses when MountAsBootable=1 for SD Hive write safety) -> eject.
 *   - Unmounted: periodically powers slot briefly and probes CMD0 + CMD8/CMD55/CMD1.
 */
static DWORD WINAPI BrainSdPollThread(LPVOID lpParam)
{
    PSDHC_HARDWARE_CONTEXT pHw = (PSDHC_HARDWARE_CONTEXT)lpParam;
    HANDLE waitHandles[2];
    DWORD missCount = 0U;
    BOOL mountBootable = IsSdMountBootable();
    DWORD missThreshold = mountBootable ? 4U : 2U;

    if (pHw == NULL || pHw->pHCContext == NULL)
    {
        return 0;
    }

    waitHandles[0] = s_hPollStopEvent;
    waitHandles[1] = s_hPollWakeEvent;

    for (;;)
    {
        DWORD waitMs = (missCount > 0U) ? 80U : PWSH1_SD_POLL_INTERVAL_MS;
        DWORD wr = WaitForMultipleObjects(2, waitHandles, FALSE, waitMs);
        if (wr == WAIT_OBJECT_0 || pHw->runContext.bDriverShutdown)
        {
            break;
        }

        if (s_cardPresent != 0)
        {
            DWORD rca = s_cardRca;
            DWORD now = GetTickCount();

            if (rca == 0U)
            {
                /* Card not enumerated yet; eject if enumeration never completed */
                if (s_insertTick != 0U && (now - s_insertTick) > PWSH1_SD_ENUM_TIMEOUT_MS)
                {
                    RETAILMSG(1, (L"[SDHC] Poll: card enumeration timeout -> eject\r\n"));
                    s_cardPresent = 0;
                    missCount = 0U;
                    if (pHw->runContext.bCardDetectThreadRunning &&
                        !pHw->runContext.bDriverShutdown &&
                        pHw->runContext.hCardDetectEvent != NULL)
                    {
                        SetEvent(pHw->runContext.hCardDetectEvent);
                    }
                }
                continue;
            }

            /* Skip idle CMD13 probe during active I/O unless woken by RESP_TIMEOUT */
            if (wr != (WAIT_OBJECT_0 + 1) && (now - s_lastBusReqTick) < PWSH1_SD_IDLE_GUARD_MS)
            {
                missCount = 0U;
                continue;
            }

            SDHCDAcquireHCLock(pHw->pHCContext);
            /* Re-read RCA under HCLock to avoid probing with stale RCA mid-enumeration */
            rca = s_cardRca;
            if (s_cardPresent != 0 && rca != 0U &&
                pHw->runContext.bCardPresent && !pHw->runContext.bUseDMA)
            {
                PSD_BUS_REQUEST pCur = SDHCDGetAndLockCurrentRequest(pHw->pHCContext, 0);
                if (pCur != NULL)
                {
                    SDHCDUnlockRequest(pHw->pHCContext, pCur);
                }
                else if (s_pvClkCtrl != NULL && pv_HWregSSP1 != NULL)
                {
                    volatile UINT32 *pSsp1Clk = (volatile UINT32 *)((volatile UINT8 *)s_pvClkCtrl + 0x0A0U);
                    UINT32 wasGated;
                    BOOL alive;

                    InterruptMask(pHw->runContext.dwSysIntr, TRUE);
                    DDKClockLock();
                    wasGated = (*pSsp1Clk) & (1UL << 31);
                    if (wasGated != 0U)
                    {
                        *pSsp1Clk &= ~(1UL << 31);
                    }
                    DDKClockUnlock();

                    alive = ProbeSsp1Cmd(13, rca, TRUE, FALSE);

                    if (wasGated != 0U)
                    {
                        DDKClockLock();
                        *pSsp1Clk |= (1UL << 31);
                        DDKClockUnlock();
                    }
                    InterruptMask(pHw->runContext.dwSysIntr, FALSE);

                    if (alive)
                    {
                        missCount = 0U;
                    }
                    else
                    {
                        missCount++;
                    }
                }
            }
            SDHCDReleaseHCLock(pHw->pHCContext);

            if (missCount >= missThreshold)
            {
                RETAILMSG(1, (L"[SDHC] Poll: CMD13 timeout x%lu -> microSD removed\r\n", missThreshold));
                s_cardPresent = 0;
                s_cardRca = 0U;
                missCount = 0U;
                if (pHw->runContext.bCardDetectThreadRunning &&
                    !pHw->runContext.bDriverShutdown &&
                    pHw->runContext.hCardDetectEvent != NULL)
                {
                    SetEvent(pHw->runContext.hCardDetectEvent);
                }
            }
        }
        else
        {
            BOOL found = FALSE;
            missCount = 0U;

            SDHCDAcquireHCLock(pHw->pHCContext);
            if (s_cardPresent == 0 && !pHw->runContext.bCardPresent &&
                s_pvClkCtrl != NULL && pv_HWregSSP1 != NULL)
            {
                volatile UINT32 *pSsp1Clk = (volatile UINT32 *)((volatile UINT8 *)s_pvClkCtrl + 0x0A0U);
                UINT32 wasGated, savedTim;

                InterruptMask(pHw->runContext.dwSysIntr, TRUE);

                /* Briefly power slot ON and probe CMD0 + CMD8/CMD55/CMD1 at 100 kHz */
                SetExternalSdPower(TRUE);
                Sleep(30);
                ConfigSsp1PinsForSd4Bit();

                DDKClockLock();
                wasGated = (*pSsp1Clk) & (1UL << 31);
                if (wasGated != 0U)
                {
                    *pSsp1Clk &= ~(1UL << 31);
                }
                DDKClockUnlock();

                savedTim = Ssp1Rd(SSP1_OFF_TIMING);
                Ssp1Wr(SSP1_OFF_TIMING, PWSH1_SD_TIMING_INIT);
                Ssp1Wr(SSP1_OFF_CMD0_SET, BM_SSP_CMD0_CONT_CLKING_EN);
                Sleep(4);
                Ssp1Wr(SSP1_OFF_CMD0_CLR, BM_SSP_CMD0_CONT_CLKING_EN);

                (void)ProbeSsp1Cmd(0, 0U, FALSE, FALSE);
                Sleep(2);

                found = ProbeSsp1Cmd(8, 0x000001AAU, TRUE, FALSE);
                if (!found)
                {
                    found = ProbeSsp1Cmd(55, 0U, TRUE, FALSE);
                }
                if (!found)
                {
                    found = ProbeSsp1Cmd(1, 0x40FF8000U, TRUE, TRUE);
                }

                Ssp1Wr(SSP1_OFF_TIMING, savedTim);
                if (wasGated != 0U)
                {
                    DDKClockLock();
                    *pSsp1Clk |= (1UL << 31);
                    DDKClockUnlock();
                }

                /* Power back OFF cleanly (if found, CD thread does cold power-up) */
                ConfigSsp1PinsToGpioLow();
                SetExternalSdPower(FALSE);

                InterruptMask(pHw->runContext.dwSysIntr, FALSE);
            }
            SDHCDReleaseHCLock(pHw->pHCContext);

            if (found)
            {
                RETAILMSG(1, (L"[SDHC] Poll: microSD card detected -> inserting\r\n"));
                if (WaitForSingleObject(s_hPollStopEvent, 50) == WAIT_OBJECT_0 ||
                    pHw->runContext.bDriverShutdown)
                {
                    break;
                }
                s_cardPresent = 1;
                s_cardRca = 0U;
                s_insertTick = GetTickCount();
                if (pHw->runContext.bCardDetectThreadRunning &&
                    !pHw->runContext.bDriverShutdown &&
                    pHw->runContext.hCardDetectEvent != NULL)
                {
                    SetEvent(pHw->runContext.hCardDetectEvent);
                }
            }
        }
    }

    return 0;
}

static const DDK_IOMUX_PIN s_ssp1BusPins[6] = {
    DDK_IOMUX_SSP1_SCK_0,   /* GPMI_WRN  (0x19), MODE_01 */
    DDK_IOMUX_SSP1_CMD_0,   /* GPMI_RDY1 (0x15), MODE_01 */
    DDK_IOMUX_SSP1_D0_0,    /* GPMI_D00  (0x00), MODE_01 */
    DDK_IOMUX_SSP1_D1,      /* GPMI_D01  (0x01), MODE_01 */
    DDK_IOMUX_SSP1_D2,      /* GPMI_D02  (0x02), MODE_01 */
    DDK_IOMUX_SSP1_D3_0     /* GPMI_D03  (0x03), MODE_01 */
};

static VOID SetExternalSdPower(BOOL bEnable)
{
    /* GPIO2_21 is Active Low: 0 = slot power ON, 1 = slot power OFF */
    DDKGpioWriteDataPin(PWSH1_SD_PWR_PIN, bEnable ? 0U : 1U);
}

static VOID ConfigSsp1PinsForSd4Bit(VOID)
{
    UINT32 i;
    for (i = 0U; i < 6U; i++)
    {
        DDK_IOMUX_PAD_DRIVE drive = (i == 0U) ? DDK_IOMUX_PAD_DRIVE_12MA : DDK_IOMUX_PAD_DRIVE_8MA;
        DDK_IOMUX_PAD_PULL  pull  = (i == 0U) ? DDK_IOMUX_PAD_PULL_DISABLE : DDK_IOMUX_PAD_PULL_ENABLE;

        DDKIomuxSetPinMux(s_ssp1BusPins[i], DDK_IOMUX_MODE_01);
        DDKIomuxSetPadConfig(s_ssp1BusPins[i],
                             drive,
                             pull,
                             DDK_IOMUX_PAD_VOLTAGE_3V3);
    }
}

static VOID ConfigSsp1PinsToGpioLow(VOID)
{
    UINT32 i;
    for (i = 0U; i < 6U; i++)
    {
        DDKIomuxSetPinMux(s_ssp1BusPins[i], DDK_IOMUX_MODE_GPIO);
        DDKIomuxSetPadConfig(s_ssp1BusPins[i],
                             DDK_IOMUX_PAD_DRIVE_4MA,
                             DDK_IOMUX_PAD_PULL_DISABLE,
                             DDK_IOMUX_PAD_VOLTAGE_3V3);
        DDKGpioEnableDataPin(s_ssp1BusPins[i], 1);
        DDKGpioWriteDataPin(s_ssp1BusPins[i], 0);
    }
}

/*
 * SHC_Init entry-point safety wrapper (exported as SHC_Init via sdhc.def).
 * Rejects any registry instance whose Index != 2 BEFORE PDK1_9 SHC_Init()
 * or SDInitialize() can map or ungate SSP0 (internal eMMC).
 */
extern "C" DWORD BrainShcInit(LPCTSTR pContext)
{
    HKEY  hKey = NULL;
    DWORD dwDevIndex = 0;
    DWORD dwType = 0;
    DWORD cbData = sizeof(DWORD);
    LONG  regRes;

    if (pContext == NULL)
    {
        RETAILMSG(1, (L"[SDHC] SAFETY REJECT: NULL context\r\n"));
        return 0;
    }

    hKey = OpenDeviceKey(pContext);
    if (hKey == NULL)
    {
        RETAILMSG(1, (L"[SDHC] SAFETY REJECT: OpenDeviceKey failed\r\n"));
        return 0;
    }

    regRes = RegQueryValueExW(hKey, L"Index", NULL, &dwType,
                              (LPBYTE)&dwDevIndex, &cbData);
    RegCloseKey(hKey);

    if (regRes != ERROR_SUCCESS || dwType != REG_DWORD)
    {
        RETAILMSG(1, (L"[SDHC] SAFETY REJECT: Missing or non-DWORD Index\r\n"));
        return 0;
    }

    if (dwDevIndex != PWSH1_SD_ALLOWED_REG_INDEX)
    {
        RETAILMSG(1, (L"[SDHC] SAFETY REJECT: Index=%lu != %lu (internal eMMC SSP0 forbidden)\r\n",
                      dwDevIndex, PWSH1_SD_ALLOWED_REG_INDEX));
        return 0;
    }

    RETAILMSG(1, (L"[SDHC] Allowing PW-SH1 external microSD (SSP1 / Index=2, 4-bit, hotplug-poll)\r\n"));
    {
        DWORD hRet = SHC_Init(pContext);
        if (hRet != 0U && IsSdMountBootable())
        {
            /* In Boot Phase 1 Hive-on-SD mode, wait briefly for async CardDetectThread
             * + SDBus enumeration (CMD7 RCA capture) before returning from SHC_Init so
             * SDMemory finishes mounting well inside Boot Phase 1. */
            DWORD t0 = GetTickCount();
            while (s_cardRca == 0U && (GetTickCount() - t0) < 1500U)
            {
                Sleep(20);
            }
            RETAILMSG(1, (L"[SDHC] BootPhase1 wait done: RCA=0x%04X (%lums)\r\n",
                          (s_cardRca >> 16), (GetTickCount() - t0)));
        }
        return hRet;
    }
}

static VOID StopPollThread(VOID)
{
    if (s_hPollStopEvent != NULL)
    {
        SetEvent(s_hPollStopEvent);
    }
    if (s_hPollThread != NULL)
    {
        WaitForSingleObject(s_hPollThread, 3000);
        CloseHandle(s_hPollThread);
        s_hPollThread = NULL;
    }
    if (s_hPollStopEvent != NULL)
    {
        CloseHandle(s_hPollStopEvent);
        s_hPollStopEvent = NULL;
    }
    if (s_hPollWakeEvent != NULL)
    {
        CloseHandle(s_hPollWakeEvent);
        s_hPollWakeEvent = NULL;
    }
}

/*
 * SHC_Deinit safety wrapper (exported as SHC_Deinit via sdhc.def).
 * Stops BrainSdPollThread BEFORE PDK1_9 SDDeinitialize() closes
 * hCardDetectEvent, releases dwSysIntr, and unmaps pv_HWregSSP1.
 */
extern "C" BOOL BrainShcDeinit(DWORD hDeviceContext)
{
    StopPollThread();
    return SHC_Deinit(hDeviceContext);
}

BOOL BSPSDHCInit(void *pContext)
{
    PSDHC_HARDWARE_CONTEXT pHw = (PSDHC_HARDWARE_CONTEXT)pContext;
    PHYSICAL_ADDRESS pa;

    if (pHw == NULL || pHw->runContext.dwSSPIndex != PWSH1_SD_ALLOWED_SSP_INDEX)
    {
        RETAILMSG(1, (L"[SDHC] SAFETY REJECT in BSPSDHCInit (invalid SSP index)\r\n"));
        return FALSE;
    }

    if (pv_HWregPINCTRL == NULL)
    {
        pa.QuadPart = CSP_BASE_REG_PA_PINCTRL;
        pv_HWregPINCTRL = (PVOID)MmMapIoSpace(pa, 0x2000, FALSE);
        if (pv_HWregPINCTRL == NULL)
        {
            RETAILMSG(1, (L"[SDHC] ERROR: MmMapIoSpace(PINCTRL) failed\r\n"));
            return FALSE;
        }
    }

    /* PW-SH1 has no hardware CD GPIO on GPMI_RDY0: disconnect pin from GPIO IRQ
     * block and drive insertion/removal cleanly via BrainSdPollThread(). */
    DDKIomuxSetPinMux(PWSH1_SD_CD_PIN, DDK_IOMUX_MODE_GPIO);
    DDKIomuxSetPadConfig(PWSH1_SD_CD_PIN,
                         DDK_IOMUX_PAD_DRIVE_8MA,
                         DDK_IOMUX_PAD_PULL_DISABLE,
                         DDK_IOMUX_PAD_VOLTAGE_3V3);
    DDKGpioEnableDataPin(PWSH1_SD_CD_PIN, 0);
    HW_PINCTRL_IRQEN0_CLR(PWSH1_SD_CD_BIT);
    HW_PINCTRL_PIN2IRQ0_CLR(PWSH1_SD_CD_BIT);
    HW_PINCTRL_IRQSTAT0_CLR(PWSH1_SD_CD_BIT);

    s_cardPresent = 1;
    s_cardRca     = 0U;
    s_insertTick  = GetTickCount();

    /* Drive 4-bit SSP1 bus pins low and cycle external SD slot power OFF cleanly
     * before CardDetectThread powers the card back ON into clean idle state. */
    ConfigSsp1PinsToGpioLow();

    DDKIomuxSetPinMux(PWSH1_SD_PWR_PIN, DDK_IOMUX_MODE_GPIO);
    DDKIomuxSetPadConfig(PWSH1_SD_PWR_PIN,
                         DDK_IOMUX_PAD_DRIVE_8MA,
                         DDK_IOMUX_PAD_PULL_DISABLE,
                         DDK_IOMUX_PAD_VOLTAGE_3V3);
    DDKGpioEnableDataPin(PWSH1_SD_PWR_PIN, 1);
    SetExternalSdPower(FALSE);

    Sleep(20);

    /* Configure safe in-spec 144 MHz SSP1 clock & hold REF_IO0 stably ungated */
    if (!InitSafeSsp1Clock144MHz())
    {
        return FALSE;
    }

    /* Wrap PDK1_9 bus request handler for safe write completion & error logging */
    if (pHw->pHCContext != NULL && pHw->pHCContext->pBusRequestHandler != NULL &&
        pHw->pHCContext->pBusRequestHandler != BrainBusRequestHandler)
    {
        s_pfnOrigBusReq = pHw->pHCContext->pBusRequestHandler;
        pHw->pHCContext->pBusRequestHandler = BrainBusRequestHandler;
    }

    return TRUE;
}

void BSPSDHCDeinit(void *pContext)
{
    PSDHC_HARDWARE_CONTEXT pHw = (PSDHC_HARDWARE_CONTEXT)pContext;

    /* Idempotent poll thread stop (covers SDInitialize failure rollback path) */
    StopPollThread();

    if (s_refIo0Held && s_pClkCfg != NULL)
    {
        DDKClockLock();
        if (s_pClkCfg->rootRefCount[DDK_CLOCK_BAUD_SOURCE_REF_IO0] > 0U)
        {
            s_pClkCfg->rootRefCount[DDK_CLOCK_BAUD_SOURCE_REF_IO0]--;
        }
        DDKClockUnlock();
        s_refIo0Held = FALSE;
    }

    if (s_pClkCfg != NULL)
    {
        MmUnmapIoSpace((PVOID)s_pClkCfg, IMAGE_WINCE_DDKCLK_RAM_SIZE);
        s_pClkCfg = NULL;
    }

    if (s_pvClkCtrl != NULL)
    {
        MmUnmapIoSpace(s_pvClkCtrl, 0x1000);
        s_pvClkCtrl = NULL;
    }

    if (pHw != NULL && pHw->runContext.dwSSPIndex == PWSH1_SD_ALLOWED_SSP_INDEX)
    {
        if (pv_HWregPINCTRL != NULL)
        {
            HW_PINCTRL_IRQEN0_CLR(PWSH1_SD_CD_BIT);
            HW_PINCTRL_IRQSTAT0_CLR(PWSH1_SD_CD_BIT);
        }
        ConfigSsp1PinsToGpioLow();
        SetExternalSdPower(FALSE);
    }

    if (pv_HWregPINCTRL != NULL)
    {
        MmUnmapIoSpace(pv_HWregPINCTRL, 0x2000);
        pv_HWregPINCTRL = NULL;
    }
}

BOOL BSPSDHCSysIntrInit(DWORD dwIndex, PDWORD pdwSysIntr)
{
    DWORD dwIrqs[4];

    if (dwIndex != PWSH1_SD_ALLOWED_SSP_INDEX || pdwSysIntr == NULL)
    {
        return FALSE;
    }

    dwIrqs[0] = (DWORD)-1;
    dwIrqs[1] = OAL_INTR_TRANSLATE;
    dwIrqs[2] = IRQ_SSP1_ERROR;
    dwIrqs[3] = IRQ_SSP1_DMA;

    return KernelIoControl(IOCTL_HAL_REQUEST_SYSINTR,
                           dwIrqs, sizeof(dwIrqs),
                           pdwSysIntr, sizeof(DWORD),
                           NULL);
}

BOOL BSPSDHCIsCardPresent(DWORD dwIndex)
{
    if (dwIndex != PWSH1_SD_ALLOWED_SSP_INDEX || pv_HWregPINCTRL == NULL)
    {
        return FALSE;
    }
    return (s_cardPresent != 0) ? TRUE : FALSE;
}

BOOL BSPSDHCIsWriteProtected(DWORD dwIndex)
{
    UNREFERENCED_PARAMETER(dwIndex);
    return FALSE;
}

BOOL BSPGetCardDetectIRQ(DWORD dwIndex, PDWORD pIRQ)
{
    if (dwIndex != PWSH1_SD_ALLOWED_SSP_INDEX || pIRQ == NULL)
    {
        return FALSE;
    }
    *pIRQ = PWSH1_SD_CD_IRQ;
    return TRUE;
}

BOOL BSPSDHCCardDetectThread(void *pHardwareContext)
{
    PSDHC_HARDWARE_CONTEXT pContext = (PSDHC_HARDWARE_CONTEXT)pHardwareContext;

    if (pContext == NULL ||
        pContext->runContext.dwSSPIndex != PWSH1_SD_ALLOWED_SSP_INDEX ||
        pv_HWregPINCTRL == NULL)
    {
        return FALSE;
    }

    /* Lazily start software card-presence polling thread once CD IST is active */
    if (s_hPollThread == NULL)
    {
        if (s_hPollStopEvent == NULL)
        {
            s_hPollStopEvent = CreateEvent(NULL, TRUE, FALSE, NULL);
        }
        if (s_hPollWakeEvent == NULL)
        {
            s_hPollWakeEvent = CreateEvent(NULL, FALSE, FALSE, NULL);
        }
        if (s_hPollStopEvent != NULL && s_hPollWakeEvent != NULL)
        {
            s_hPollThread = CreateThread(NULL, 0, BrainSdPollThread, pContext, 0, NULL);
        }
    }

    /* Keep unused GPIO0_20 IRQ disabled */
    HW_PINCTRL_IRQEN0_CLR(PWSH1_SD_CD_BIT);
    HW_PINCTRL_PIN2IRQ0_CLR(PWSH1_SD_CD_BIT);

    if (BSPSDHCIsCardPresent(PWSH1_SD_ALLOWED_SSP_INDEX))
    {
        RETAILMSG(1, (L"[SDHC] External microSD inserted (SSP1)\r\n"));

        s_cardRca = 0U;
        s_insertTick = GetTickCount();
        pContext->runContext.bSDBus4BitMode = FALSE;

        /* 1. Power ON external SD slot (GPIO2_21 = Low) and let rail stabilize */
        SetExternalSdPower(TRUE);
        Sleep(100);

        /* 2. Mux ONLY the 6 SSP1 4-bit pins (GPMI_D00..D03, CMD, SCK) */
        ConfigSsp1PinsForSd4Bit();

        ProcessCardInsertion(pContext);
    }
    else
    {
        RETAILMSG(1, (L"[SDHC] External microSD removed (SSP1)\r\n"));

        s_cardRca = 0U;
        ProcessCardRemoval(pContext);

        /* Drive 4-bit SSP1 pins low before powering slot OFF (prevents back-powering) */
        ConfigSsp1PinsToGpioLow();
        SetExternalSdPower(FALSE);
    }

    HW_PINCTRL_IRQSTAT0_CLR(PWSH1_SD_CD_BIT);
    return TRUE;
}

UINT32 BSPSDHCGetDMADescAddress(DWORD dwIndex, DWORD dwDescSize)
{
    if (dwIndex != PWSH1_SD_ALLOWED_SSP_INDEX)
    {
        return 0U;
    }
    if (dwDescSize == 0U || dwDescSize > (IMAGE_WINCE_SDMMC_IRAM_SIZE / 2U))
    {
        return 0U;
    }
    return IMAGE_WINCE_SDMMC_IRAM_PA_START + (dwIndex * dwDescSize);
}

BOOL BSPSDHCSupport8Bit(DWORD dwIndex)
{
    UNREFERENCED_PARAMETER(dwIndex);
    return FALSE;
}

BOOL BSPSDHCSupportDDRMode(DWORD dwIndex)
{
    UNREFERENCED_PARAMETER(dwIndex);
    return FALSE;
}

VOID BSPSDHCEnableDDRMode(void *pContext)
{
    PSDHC_HARDWARE_CONTEXT pHw = (PSDHC_HARDWARE_CONTEXT)pContext;
    if (pHw != NULL)
    {
        pHw->runContext.bMMCDDRMode = FALSE;
    }
}

VOID BSPSDHCDisableDDRMode(void *pContext)
{
    PSDHC_HARDWARE_CONTEXT pHw = (PSDHC_HARDWARE_CONTEXT)pContext;
    if (pHw != NULL)
    {
        pHw->runContext.bMMCDDRMode = FALSE;
    }
}
