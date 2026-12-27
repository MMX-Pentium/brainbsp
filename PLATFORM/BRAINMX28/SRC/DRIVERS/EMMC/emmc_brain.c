/*
 * MIT License - SHARP Brain CE 6.0 BSP (BRAINMX28)
 *
 * Clean-room PW-SH1 internal eMMC (i.MX28 SSP0) stream block driver.
 *
 * Design & Safety Summary:
 *   - Drives i.MX28 SSP0 (PA 0x80010000) directly in PIO mode so it never
 *     collides with PDK1_9 sdhc.dll (SSP1 external microSD) globals, APBH DMA,
 *     or CE 6.0 sdbus2.dll's >2 GiB MMC 4.x limitations.
 *   - Loads in Boot Phase 2 (Order=0x30, Index=9 -> DSK9:) strictly AFTER
 *     external microSD (DSK1:) and Hive-Based Registry are mounted.
 *   - Uses dedicated Storage Manager Profile "InternalEMMC" (MountHidden=1,
 *     MountAsBootable=0, AutoPart=0, AutoFormat=0, DisableFormat=1) so internal
 *     eMMC partitions stay hidden from casual Explorer browsing yet remain
 *     accessible by explicit path (\InternalFlash, \InternalFlash2, ...).
 *   - Leaves EBOOT's eMMC power rail (PWM3 / GPIO3_28) untouched.
 *   - Performs full R1 / HW_SSP_STATUS / HW_SSP_CTRL1 error checking, mandatory
 *     EXT_CSD read-back verification after 4-bit / 24 MHz switch, SSP0 recovery
 *     on I/O timeout/error, and refuses IOCTL_DISK_FORMAT_MEDIA.
 */

#pragma warning(push)
#pragma warning(disable: 4100 4115 4127 4201 4204 4214)
#include <windows.h>
#include <diskio.h>
#include <storemgr.h>
#include <devload.h>
#include <ceddk.h>
#include "bsp.h"
#include "image_cfg.h"
#pragma warning(pop)

/* i.MX28 SSP0 register offsets (i.MX28 RM Ch. 17) */
#define SSP_OFF_CTRL0           0x000U
#define SSP_OFF_CTRL0_SET       0x004U
#define SSP_OFF_CTRL0_CLR       0x008U
#define SSP_OFF_CMD0            0x010U
#define SSP_OFF_CMD0_SET        0x014U
#define SSP_OFF_CMD0_CLR        0x018U
#define SSP_OFF_CMD1            0x020U
#define SSP_OFF_XFER_SIZE       0x030U
#define SSP_OFF_BLOCK_SIZE      0x040U
#define SSP_OFF_TIMING          0x070U
#define SSP_OFF_CTRL1           0x080U
#define SSP_OFF_CTRL1_SET       0x084U
#define SSP_OFF_CTRL1_CLR       0x088U
#define SSP_OFF_DATA            0x090U
#define SSP_OFF_SDRESP0         0x0A0U
#define SSP_OFF_SDRESP1         0x0B0U
#define SSP_OFF_SDRESP2         0x0C0U
#define SSP_OFF_SDRESP3         0x0D0U
#define SSP_OFF_STATUS          0x100U

/* SSP_CTRL0 bits */
#define SSP_C0_SFTRST           (1UL << 31)
#define SSP_C0_CLKGATE          (1UL << 30)
#define SSP_C0_RUN              (1UL << 29)
#define SSP_C0_IGNORE_CRC       (1UL << 26)
#define SSP_C0_READ             (1UL << 25)
#define SSP_C0_DATA_XFER        (1UL << 24)
#define SSP_C0_BUS_1BIT         (0UL << 22)
#define SSP_C0_BUS_4BIT         (1UL << 22)
#define SSP_C0_WAIT_FOR_IRQ     (1UL << 21)
#define SSP_C0_LONG_RESP        (1UL << 19)
#define SSP_C0_GET_RESP         (1UL << 17)
#define SSP_C0_ENABLE           (1UL << 16)

/* SSP_CMD0 bits */
#define SSP_CMD0_CONT_CLKING    (1UL << 21)
#define SSP_CMD0_APPEND_8CYC    (1UL << 20)

/* SSP_CTRL1 bits (includes RECV_TIMEOUT_IRQ bit 17 in clear mask) */
#define SSP_C1_ALL_IRQ_MASK     0xAAAA8000UL
#define SSP_C1_CMD_ERR_MASK     (0x20000000UL | 0x08000000UL)
#define SSP_C1_ERR_MASK         (0x20000000UL | 0x08000000UL | 0x02000000UL | \
                                 0x00800000UL | 0x00200000UL | 0x00020000UL | 0x00008000UL)
#define SSP_C1_SD_MMC_PIO       (0x00000200UL | 0x00000070UL | 0x00000003UL) /* POLARITY=1, 8-bit, SD/MMC */

/* SSP_STATUS bits */
#define SSP_ST_ERR_MASK         0x0001FA10UL /* RESP_CRC|RESP_ERR|RESP_TO|DATA_CRC|TO|RECV_TO|OVR|UNDR */
#define SSP_ST_CMD_ERR_MASK     0x0001C000UL /* RESP_CRC|RESP_ERR|RESP_TO */
#define SSP_ST_FIFO_FULL        (1UL << 8)
#define SSP_ST_FIFO_EMPTY       (1UL << 5)
#define SSP_ST_CMD_BUSY         (1UL << 3)
#define SSP_ST_DATA_BUSY        (1UL << 2)
#define SSP_ST_BUSY             (1UL << 0)
#define SSP_ST_ANY_BUSY         (SSP_ST_BUSY | SSP_ST_DATA_BUSY | SSP_ST_CMD_BUSY)

/* JEDEC eMMC R1 card-status error mask (includes SWITCH_ERROR bit 7) */
#define EMMC_R1_ERR_MASK        0xFDF90080UL

/* CLKCTRL offsets */
#define CLKCTRL_OFF_SSP0        0x090U
#define CLKCTRL_OFF_FRAC0       0x1B0U

/* Timing values for SSP0_CLK = 144 MHz (REF_IO0=432 MHz / 3) */
#define EMMC_TIMING_100KHZ      0xFFFF3C17UL /* 144 / (60 * 24) = 100 kHz */
#define EMMC_TIMING_18MHZ       0xFFFF0401UL /* 144 / (4 * 2)   = 18 MHz (std MMC <= 20 MHz) */
#define EMMC_TIMING_24MHZ       0xFFFF0202UL /* 144 / (2 * 3)   = 24 MHz (HS MMC <= 26/52 MHz) */

#define EMMC_SECTOR_SIZE        512U
#define EMMC_MAX_CHUNK_SECS     32U
#define EMMC_MAX_SG_BUFS        32U
#define EMMC_RCA_SHIFTED        0x00010000UL

typedef struct _BRAIN_EMMC_CTX {
    CRITICAL_SECTION cs;
    volatile UINT8  *pSsp0;
    volatile UINT8  *pClkCtrl;
    PDDK_CLK_CONFIG  pClkCfg;
    BOOL             refIo0Held;
    volatile BOOL    initialized;
    BOOL             loggedMbrNorm;
    BOOL             sectorMode;
    UINT32           busWidthBits;
    UINT32           timingReg;
    UINT32           totalSectors;
    UINT32           bounceWords[(EMMC_MAX_CHUNK_SECS * EMMC_SECTOR_SIZE) / 4U];
} BRAIN_EMMC_CTX;

static __inline UINT32 Ssp0Rd(BRAIN_EMMC_CTX *ctx, UINT32 off)
{
    return *(volatile UINT32 *)(ctx->pSsp0 + off);
}

static __inline VOID Ssp0Wr(BRAIN_EMMC_CTX *ctx, UINT32 off, UINT32 val)
{
    *(volatile UINT32 *)(ctx->pSsp0 + off) = val;
}

static VOID Ssp0GateClock(BRAIN_EMMC_CTX *ctx, BOOL gateOff)
{
    volatile UINT32 *pSsp0Clk;
    if (ctx == NULL || ctx->pClkCtrl == NULL)
    {
        return;
    }
    pSsp0Clk = (volatile UINT32 *)(ctx->pClkCtrl + CLKCTRL_OFF_SSP0);
    DDKClockLock();
    if (gateOff)
    {
        *pSsp0Clk |= (1UL << 31);
    }
    else
    {
        *pSsp0Clk &= ~(1UL << 31);
    }
    DDKClockUnlock();
}

static BOOL ConfigSsp0Clock144MHz(BRAIN_EMMC_CTX *ctx)
{
    volatile UINT8  *pFrac0;
    volatile UINT32 *pFrac0Word;
    volatile UINT32 *pSsp0Clk;
    UINT32 prevStable, poll;

    pFrac0     = ctx->pClkCtrl + CLKCTRL_OFF_FRAC0;
    pFrac0Word = (volatile UINT32 *)(ctx->pClkCtrl + CLKCTRL_OFF_FRAC0);
    pSsp0Clk   = (volatile UINT32 *)(ctx->pClkCtrl + CLKCTRL_OFF_SSP0);

    /* Only reprogram FRAC0 hardware if REF_IO0 is gated or not 432 MHz (IO0FRAC=20);
     * never glitch an already-active REF_IO0 shared with SSP1 (external microSD). */
    DDKClockLock();
    if ((pFrac0[3] & 0x80U) != 0U || (pFrac0[3] & 0x3FU) != 20U)
    {
        pFrac0[3 + 4] = 0x80U;               /* SET CLKGATEIO0 */
        pFrac0[3]     = (UINT8)(0x80U | 20U); /* IO0FRAC=20 -> 432 MHz */
        prevStable    = (*pFrac0Word) & (1UL << 30);
        pFrac0[3 + 8] = 0x80U;               /* CLR CLKGATEIO0 */
        for (poll = 0U; poll < 100000U; poll++)
        {
            if (((*pFrac0Word) & (1UL << 30)) != prevStable)
            {
                break;
            }
        }
    }
    ctx->pClkCfg->clockFreq[DDK_CLOCK_SIGNAL_REF_IO0] = 432000000U;
    if (!ctx->refIo0Held)
    {
        ctx->pClkCfg->rootRefCount[DDK_CLOCK_BAUD_SOURCE_REF_IO0]++;
        ctx->refIo0Held = TRUE;
    }
    *pSsp0Clk &= ~(1UL << 31); /* ungate SSP0 while configuring baud */
    DDKClockUnlock();

    /* Wait for any pre-existing SSP0 divider transition to settle before DDKClockConfigBaud */
    for (poll = 0U; poll < 100000U; poll++)
    {
        if (((*pSsp0Clk) & (1UL << 29)) == 0U)
        {
            break;
        }
    }

    if (!DDKClockConfigBaud(DDK_CLOCK_SIGNAL_SSP0, DDK_CLOCK_BAUD_SOURCE_REF_IO0, 3U))
    {
        RETAILMSG(1, (L"[EMMC] ERROR: DDKClockConfigBaud(SSP0, REF_IO0, 3) failed\r\n"));
        return FALSE;
    }

    for (poll = 0U; poll < 100000U; poll++)
    {
        if (((*pSsp0Clk) & (1UL << 29)) == 0U)
        {
            break;
        }
    }

    return TRUE;
}

static VOID ConfigSsp0Pins4Bit(VOID)
{
    static const DDK_IOMUX_PIN pins[6] = {
        DDK_IOMUX_SSP0_SCK,
        DDK_IOMUX_SSP0_CMD,
        DDK_IOMUX_SSP0_D0,
        DDK_IOMUX_SSP0_D1,
        DDK_IOMUX_SSP0_D2,
        DDK_IOMUX_SSP0_D3
    };
    UINT32 i;

    for (i = 0U; i < 6U; i++)
    {
        DDK_IOMUX_PAD_DRIVE drive = (i == 0U) ? DDK_IOMUX_PAD_DRIVE_12MA : DDK_IOMUX_PAD_DRIVE_8MA;
        DDK_IOMUX_PAD_PULL  pull  = (i == 0U) ? DDK_IOMUX_PAD_PULL_DISABLE : DDK_IOMUX_PAD_PULL_ENABLE;

        DDKIomuxSetPinMux(pins[i], DDK_IOMUX_MODE_00);
        DDKIomuxSetPadConfig(pins[i], drive, pull, DDK_IOMUX_PAD_VOLTAGE_3V3);
    }
}

static BOOL SoftResetSsp0(BRAIN_EMMC_CTX *ctx, UINT32 timingVal)
{
    DWORD t0 = GetTickCount();

    Ssp0Wr(ctx, SSP_OFF_CTRL0_CLR, SSP_C0_SFTRST);
    while ((Ssp0Rd(ctx, SSP_OFF_CTRL0) & SSP_C0_SFTRST) != 0U)
    {
        if ((GetTickCount() - t0) > 100U) return FALSE;
    }

    Ssp0Wr(ctx, SSP_OFF_CTRL0_CLR, SSP_C0_CLKGATE);
    while ((Ssp0Rd(ctx, SSP_OFF_CTRL0) & SSP_C0_CLKGATE) != 0U)
    {
        if ((GetTickCount() - t0) > 100U) return FALSE;
    }

    Ssp0Wr(ctx, SSP_OFF_CTRL0_SET, SSP_C0_SFTRST);
    while ((Ssp0Rd(ctx, SSP_OFF_CTRL0) & SSP_C0_CLKGATE) == 0U)
    {
        if ((GetTickCount() - t0) > 100U) return FALSE;
    }

    Ssp0Wr(ctx, SSP_OFF_CTRL0_CLR, SSP_C0_SFTRST);
    while ((Ssp0Rd(ctx, SSP_OFF_CTRL0) & SSP_C0_SFTRST) != 0U)
    {
        if ((GetTickCount() - t0) > 100U) return FALSE;
    }

    Ssp0Wr(ctx, SSP_OFF_CTRL0_CLR, SSP_C0_CLKGATE);
    while ((Ssp0Rd(ctx, SSP_OFF_CTRL0) & SSP_C0_CLKGATE) != 0U)
    {
        if ((GetTickCount() - t0) > 100U) return FALSE;
    }

    Ssp0Wr(ctx, SSP_OFF_CTRL1, SSP_C1_SD_MMC_PIO);
    Ssp0Wr(ctx, SSP_OFF_CTRL1_CLR, SSP_C1_ALL_IRQ_MASK);
    Ssp0Wr(ctx, SSP_OFF_TIMING, timingVal);
    return TRUE;
}

static BOOL WaitSsp0Idle(BRAIN_EMMC_CTX *ctx, DWORD timeoutMs)
{
    DWORD t0 = GetTickCount();
    while (((Ssp0Rd(ctx, SSP_OFF_CTRL0) & SSP_C0_RUN) != 0U) ||
           ((Ssp0Rd(ctx, SSP_OFF_STATUS) & SSP_ST_ANY_BUSY) != 0U))
    {
        if ((GetTickCount() - t0) >= timeoutMs)
        {
            return FALSE;
        }
    }
    return TRUE;
}

static BOOL Ssp0SendCmd(BRAIN_EMMC_CTX *ctx, UINT8 cmd, UINT32 arg,
                        BOOL getResp, BOOL longResp, BOOL ignoreCrc,
                        UINT32 *pResp0, UINT32 *pResp1, UINT32 *pResp2, UINT32 *pResp3)
{
    UINT32 ctrl0, c1, st;
    DWORD t0;

    if (!WaitSsp0Idle(ctx, 250U))
    {
        return FALSE;
    }

    Ssp0Wr(ctx, SSP_OFF_CTRL0_CLR, 0x3FFFFFFFU);
    Ssp0Wr(ctx, SSP_OFF_CMD0, (UINT32)cmd | SSP_CMD0_APPEND_8CYC);
    Ssp0Wr(ctx, SSP_OFF_CMD1, arg);
    Ssp0Wr(ctx, SSP_OFF_XFER_SIZE, 0U);
    Ssp0Wr(ctx, SSP_OFF_BLOCK_SIZE, 0U);
    Ssp0Wr(ctx, SSP_OFF_CTRL1_CLR, SSP_C1_ALL_IRQ_MASK);

    ctrl0 = SSP_C0_ENABLE | SSP_C0_WAIT_FOR_IRQ | ctx->busWidthBits;
    if (getResp)   ctrl0 |= SSP_C0_GET_RESP;
    if (longResp)  ctrl0 |= SSP_C0_LONG_RESP;
    if (ignoreCrc) ctrl0 |= SSP_C0_IGNORE_CRC;

    Ssp0Wr(ctx, SSP_OFF_CTRL0, ctrl0);
    Ssp0Wr(ctx, SSP_OFF_CTRL0_SET, SSP_C0_RUN);

    t0 = GetTickCount();
    while ((Ssp0Rd(ctx, SSP_OFF_CTRL0) & SSP_C0_RUN) != 0U)
    {
        if ((GetTickCount() - t0) >= 250U)
        {
            (void)SoftResetSsp0(ctx, ctx->timingReg);
            return FALSE;
        }
    }

    c1 = Ssp0Rd(ctx, SSP_OFF_CTRL1);
    st = Ssp0Rd(ctx, SSP_OFF_STATUS);
    Ssp0Wr(ctx, SSP_OFF_CTRL1_CLR, SSP_C1_ALL_IRQ_MASK);

    if (getResp)
    {
        UINT32 stErrMask = ignoreCrc ? (SSP_ST_CMD_ERR_MASK & ~0x00010000UL) : SSP_ST_CMD_ERR_MASK;
        if ((c1 & SSP_C1_CMD_ERR_MASK) != 0U || (st & stErrMask) != 0U)
        {
            return FALSE;
        }
    }

    if (pResp0 != NULL) *pResp0 = Ssp0Rd(ctx, SSP_OFF_SDRESP0);
    if (pResp1 != NULL) *pResp1 = Ssp0Rd(ctx, SSP_OFF_SDRESP1);
    if (pResp2 != NULL) *pResp2 = Ssp0Rd(ctx, SSP_OFF_SDRESP2);
    if (pResp3 != NULL) *pResp3 = Ssp0Rd(ctx, SSP_OFF_SDRESP3);
    return TRUE;
}

static BOOL Ssp0WaitCardReady(BRAIN_EMMC_CTX *ctx, DWORD timeoutMs, UINT32 *pAccumStatus)
{
    DWORD t0 = GetTickCount();
    UINT32 accumErr = 0U;
    UINT32 lastResp = 0U;

    for (;;)
    {
        UINT32 r0 = 0U;
        if (Ssp0SendCmd(ctx, 13U, EMMC_RCA_SHIFTED, TRUE, FALSE, FALSE,
                        &r0, NULL, NULL, NULL))
        {
            UINT32 state = (r0 >> 9) & 0xFU;
            lastResp = r0;
            /* Preserve clear-on-read R1 error bits across polling iterations */
            accumErr |= (r0 & EMMC_R1_ERR_MASK);
            if ((r0 & (1UL << 8)) != 0U && state == 4U)
            {
                if (pAccumStatus != NULL)
                {
                    *pAccumStatus = (lastResp | accumErr);
                }
                return (accumErr == 0U) ? TRUE : FALSE;
            }
        }
        if ((GetTickCount() - t0) >= timeoutMs)
        {
            if (pAccumStatus != NULL)
            {
                *pAccumStatus = (lastResp | accumErr);
            }
            return FALSE;
        }
        Sleep(1);
    }
}

static VOID RecoverSsp0AfterError(BRAIN_EMMC_CTX *ctx)
{
    UINT32 r0 = 0U;
    (void)SoftResetSsp0(ctx, ctx->timingReg);
    (void)Ssp0SendCmd(ctx, 12U, 0U, TRUE, FALSE, FALSE, &r0, NULL, NULL, NULL);
    (void)Ssp0WaitCardReady(ctx, 500U, NULL);
}

static BOOL Ssp0ReadBlocksPio(BRAIN_EMMC_CTX *ctx, UINT8 cmd, UINT32 arg,
                              UINT32 numBlocks, UINT32 *dstWords)
{
    UINT32 totalWords = numBlocks * (EMMC_SECTOR_SIZE / 4U);
    UINT32 wordsRead = 0U;
    UINT32 ctrl0, blockReg, c1, st, r0 = 0U, stopResp = 0U;
    DWORD t0;
    BOOL ok = TRUE;

    if (!WaitSsp0Idle(ctx, 250U))
    {
        RecoverSsp0AfterError(ctx);
        return FALSE;
    }

    blockReg = ((numBlocks - 1U) << 4) | 9U;

    Ssp0Wr(ctx, SSP_OFF_CTRL0_CLR, 0x3FFFFFFFU);
    /* Do NOT set APPEND_8CYC on block data transfers */
    Ssp0Wr(ctx, SSP_OFF_CMD0, (UINT32)cmd);
    Ssp0Wr(ctx, SSP_OFF_CMD1, arg);
    Ssp0Wr(ctx, SSP_OFF_XFER_SIZE, numBlocks * EMMC_SECTOR_SIZE);
    Ssp0Wr(ctx, SSP_OFF_BLOCK_SIZE, blockReg);
    Ssp0Wr(ctx, SSP_OFF_CTRL1_CLR, SSP_C1_ALL_IRQ_MASK);

    ctrl0 = SSP_C0_ENABLE | SSP_C0_GET_RESP | SSP_C0_DATA_XFER |
            SSP_C0_READ | SSP_C0_WAIT_FOR_IRQ | ctx->busWidthBits;
    Ssp0Wr(ctx, SSP_OFF_CTRL0, ctrl0);
    Ssp0Wr(ctx, SSP_OFF_CTRL0_SET, SSP_C0_RUN);

    t0 = GetTickCount();
    while (wordsRead < totalWords)
    {
        st = Ssp0Rd(ctx, SSP_OFF_STATUS);
        if ((st & SSP_ST_FIFO_EMPTY) == 0U)
        {
            dstWords[wordsRead++] = Ssp0Rd(ctx, SSP_OFF_DATA);
            continue;
        }
        if ((Ssp0Rd(ctx, SSP_OFF_CTRL1) & SSP_C1_ERR_MASK) != 0U ||
            (st & SSP_ST_ERR_MASK) != 0U)
        {
            break;
        }
        if ((GetTickCount() - t0) >= 1000U)
        {
            break;
        }
    }

    t0 = GetTickCount();
    while (((Ssp0Rd(ctx, SSP_OFF_CTRL0) & SSP_C0_RUN) != 0U) ||
           ((Ssp0Rd(ctx, SSP_OFF_STATUS) & SSP_ST_ANY_BUSY) != 0U))
    {
        if ((GetTickCount() - t0) >= 250U)
        {
            ok = FALSE;
            break;
        }
    }

    c1 = Ssp0Rd(ctx, SSP_OFF_CTRL1);
    st = Ssp0Rd(ctx, SSP_OFF_STATUS);
    r0 = Ssp0Rd(ctx, SSP_OFF_SDRESP0);
    Ssp0Wr(ctx, SSP_OFF_CTRL1_CLR, SSP_C1_ALL_IRQ_MASK);

    if (!ok || wordsRead != totalWords ||
        (c1 & SSP_C1_ERR_MASK) != 0U ||
        (st & SSP_ST_ERR_MASK) != 0U ||
        (r0 & EMMC_R1_ERR_MASK) != 0U)
    {
        RETAILMSG(1, (L"[EMMC] READ ERR cmd=%u arg=0x%08X n=%u rd=%u/%u C1=%08X ST=%08X R1=%08X\r\n",
                      (UINT32)cmd, arg, numBlocks, wordsRead, totalWords, c1, st, r0));
        RecoverSsp0AfterError(ctx);
        return FALSE;
    }

    if (numBlocks > 1U)
    {
        if (!Ssp0SendCmd(ctx, 12U, 0U, TRUE, FALSE, FALSE, &stopResp, NULL, NULL, NULL) ||
            (stopResp & EMMC_R1_ERR_MASK) != 0U)
        {
            RETAILMSG(1, (L"[EMMC] READ CMD12 ERR R1=%08X\r\n", stopResp));
            RecoverSsp0AfterError(ctx);
            return FALSE;
        }
    }

    return TRUE;
}

static BOOL Ssp0WriteBlocksPio(BRAIN_EMMC_CTX *ctx, UINT8 cmd, UINT32 arg,
                               UINT32 numBlocks, const UINT32 *srcWords)
{
    UINT32 totalWords = numBlocks * (EMMC_SECTOR_SIZE / 4U);
    UINT32 wordsWritten = 0U;
    UINT32 ctrl0, blockReg, c1, st, r0 = 0U, stopResp = 0U, readyResp = 0U;
    DWORD t0;
    BOOL ok = TRUE;

    if (!WaitSsp0Idle(ctx, 500U))
    {
        RecoverSsp0AfterError(ctx);
        return FALSE;
    }

    blockReg = ((numBlocks - 1U) << 4) | 9U;

    Ssp0Wr(ctx, SSP_OFF_CTRL0_CLR, 0x3FFFFFFFU);
    /* Do NOT set APPEND_8CYC on block data transfers */
    Ssp0Wr(ctx, SSP_OFF_CMD0, (UINT32)cmd);
    Ssp0Wr(ctx, SSP_OFF_CMD1, arg);
    Ssp0Wr(ctx, SSP_OFF_XFER_SIZE, numBlocks * EMMC_SECTOR_SIZE);
    Ssp0Wr(ctx, SSP_OFF_BLOCK_SIZE, blockReg);
    Ssp0Wr(ctx, SSP_OFF_CTRL1_CLR, SSP_C1_ALL_IRQ_MASK);

    ctrl0 = SSP_C0_ENABLE | SSP_C0_GET_RESP | SSP_C0_DATA_XFER |
            SSP_C0_WAIT_FOR_IRQ | ctx->busWidthBits;
    Ssp0Wr(ctx, SSP_OFF_CTRL0, ctrl0);
    Ssp0Wr(ctx, SSP_OFF_CTRL0_SET, SSP_C0_RUN);

    /* Wait for command phase to finish and validate R1 before pumping FIFO */
    t0 = GetTickCount();
    while ((Ssp0Rd(ctx, SSP_OFF_STATUS) & SSP_ST_CMD_BUSY) != 0U)
    {
        if ((Ssp0Rd(ctx, SSP_OFF_CTRL1) & SSP_C1_CMD_ERR_MASK) != 0U ||
            (GetTickCount() - t0) >= 250U)
        {
            ok = FALSE;
            break;
        }
    }
    if (ok)
    {
        c1 = Ssp0Rd(ctx, SSP_OFF_CTRL1);
        st = Ssp0Rd(ctx, SSP_OFF_STATUS);
        r0 = Ssp0Rd(ctx, SSP_OFF_SDRESP0);
        if ((c1 & SSP_C1_CMD_ERR_MASK) != 0U ||
            (st & SSP_ST_CMD_ERR_MASK) != 0U ||
            (r0 & EMMC_R1_ERR_MASK) != 0U)
        {
            RETAILMSG(1, (L"[EMMC] WRITE CMD ERR cmd=%u arg=0x%08X C1=%08X ST=%08X R1=%08X\r\n",
                          (UINT32)cmd, arg, c1, st, r0));
            RecoverSsp0AfterError(ctx);
            return FALSE;
        }
    }

    t0 = GetTickCount();
    while (ok && wordsWritten < totalWords)
    {
        st = Ssp0Rd(ctx, SSP_OFF_STATUS);
        if ((st & SSP_ST_FIFO_FULL) == 0U)
        {
            Ssp0Wr(ctx, SSP_OFF_DATA, srcWords[wordsWritten++]);
            continue;
        }
        if ((Ssp0Rd(ctx, SSP_OFF_CTRL1) & SSP_C1_ERR_MASK) != 0U ||
            (st & SSP_ST_ERR_MASK) != 0U)
        {
            break;
        }
        if ((GetTickCount() - t0) >= 2000U)
        {
            break;
        }
    }

    t0 = GetTickCount();
    while (((Ssp0Rd(ctx, SSP_OFF_CTRL0) & SSP_C0_RUN) != 0U) ||
           ((Ssp0Rd(ctx, SSP_OFF_STATUS) & SSP_ST_ANY_BUSY) != 0U))
    {
        if ((GetTickCount() - t0) >= 1000U)
        {
            ok = FALSE;
            break;
        }
    }

    c1 = Ssp0Rd(ctx, SSP_OFF_CTRL1);
    st = Ssp0Rd(ctx, SSP_OFF_STATUS);
    r0 = Ssp0Rd(ctx, SSP_OFF_SDRESP0);
    Ssp0Wr(ctx, SSP_OFF_CTRL1_CLR, SSP_C1_ALL_IRQ_MASK);

    if (!ok || wordsWritten != totalWords ||
        (c1 & SSP_C1_ERR_MASK) != 0U ||
        (st & SSP_ST_ERR_MASK) != 0U ||
        (r0 & EMMC_R1_ERR_MASK) != 0U)
    {
        RETAILMSG(1, (L"[EMMC] WRITE ERR cmd=%u arg=0x%08X n=%u wr=%u/%u C1=%08X ST=%08X R1=%08X\r\n",
                      (UINT32)cmd, arg, numBlocks, wordsWritten, totalWords, c1, st, r0));
        RecoverSsp0AfterError(ctx);
        return FALSE;
    }

    if (numBlocks > 1U)
    {
        if (!Ssp0SendCmd(ctx, 12U, 0U, TRUE, FALSE, FALSE, &stopResp, NULL, NULL, NULL) ||
            (stopResp & EMMC_R1_ERR_MASK) != 0U)
        {
            RETAILMSG(1, (L"[EMMC] WRITE CMD12 ERR R1=%08X\r\n", stopResp));
            RecoverSsp0AfterError(ctx);
            return FALSE;
        }
    }

    if (!Ssp0WaitCardReady(ctx, 2000U, &readyResp))
    {
        RETAILMSG(1, (L"[EMMC] WRITE READY ERR arg=0x%08X n=%u R1=%08X\r\n",
                      arg, numBlocks, readyResp));
        RecoverSsp0AfterError(ctx);
        return FALSE;
    }

    return TRUE;
}

static BOOL InitEmmcCard(BRAIN_EMMC_CTX *ctx)
{
    UINT32 r0 = 0U, r1 = 0U, r2 = 0U, r3 = 0U;
    DWORD t0;
    BOOL ready = FALSE;
    UINT32 specVers = 0U;
    UINT32 extSecCount = 0U;
    UINT32 verifySecCount = 0U;
    UINT8 cardType = 0U;
    UINT8 partCfg = 0U;
    BOOL hsEnabled = FALSE;
    UINT8 *extBytes = (UINT8 *)ctx->bounceWords;

    ctx->busWidthBits = SSP_C0_BUS_1BIT;
    ctx->timingReg    = EMMC_TIMING_100KHZ;
    ctx->sectorMode   = FALSE;
    ctx->totalSectors = 0U;

    ConfigSsp0Pins4Bit();
    if (!ConfigSsp0Clock144MHz(ctx))
    {
        return FALSE;
    }
    if (!SoftResetSsp0(ctx, ctx->timingReg))
    {
        RETAILMSG(1, (L"[EMMC] ERROR: SSP0 soft reset failed\r\n"));
        return FALSE;
    }

    /* 74+ initialization clocks at 100 kHz */
    Ssp0Wr(ctx, SSP_OFF_CMD0_SET, SSP_CMD0_CONT_CLKING);
    Sleep(4);
    Ssp0Wr(ctx, SSP_OFF_CMD0_CLR, SSP_CMD0_CONT_CLKING);

    /* CMD0: GO_IDLE_STATE */
    if (!Ssp0SendCmd(ctx, 0U, 0U, FALSE, FALSE, FALSE, NULL, NULL, NULL, NULL))
    {
        RETAILMSG(1, (L"[EMMC] ERROR: CMD0 failed\r\n"));
        return FALSE;
    }
    Sleep(2);

    /* CMD1: SEND_OP_COND with sector-mode HCS bit 30 */
    t0 = GetTickCount();
    while ((GetTickCount() - t0) < 1500U)
    {
        if (Ssp0SendCmd(ctx, 1U, 0x40FF8000UL, TRUE, FALSE, TRUE, &r0, NULL, NULL, NULL))
        {
            if ((r0 & 0x80000000UL) != 0U)
            {
                ready = TRUE;
                break;
            }
        }
        Sleep(5);
    }
    if (!ready)
    {
        RETAILMSG(1, (L"[EMMC] ERROR: CMD1 timeout (OCR=0x%08X)\r\n", r0));
        return FALSE;
    }
    ctx->sectorMode = ((r0 & 0x40000000UL) != 0U) ? TRUE : FALSE;

    /* CMD2: ALL_SEND_CID */
    if (!Ssp0SendCmd(ctx, 2U, 0U, TRUE, TRUE, TRUE, &r0, &r1, &r2, &r3))
    {
        RETAILMSG(1, (L"[EMMC] ERROR: CMD2 failed\r\n"));
        return FALSE;
    }

    /* CMD3: SET_RELATIVE_ADDR */
    if (!Ssp0SendCmd(ctx, 3U, EMMC_RCA_SHIFTED, TRUE, FALSE, FALSE, &r0, NULL, NULL, NULL))
    {
        RETAILMSG(1, (L"[EMMC] ERROR: CMD3 failed\r\n"));
        return FALSE;
    }

    /* CMD9: SEND_CSD (i.MX28 SDRESP3..0 hold bits [127:0] of R2 with CRC7+stop in [7:0]) */
    if (!Ssp0SendCmd(ctx, 9U, EMMC_RCA_SHIFTED, TRUE, TRUE, TRUE, &r0, &r1, &r2, &r3))
    {
        RETAILMSG(1, (L"[EMMC] ERROR: CMD9 failed\r\n"));
        return FALSE;
    }
    {
        UINT32 readBlLen = (r2 >> 16) & 0xFU;
        UINT32 cSize     = ((r2 & 0x3FFU) << 2) | ((r1 >> 30) & 0x3U);
        UINT32 cSizeMult = (r1 >> 15) & 0x7U;
        specVers         = (r3 >> 26) & 0xFU; /* CSD[125:122] SPEC_VERS */
        if (!ctx->sectorMode && readBlLen >= 9U && readBlLen <= 11U)
        {
            ULONGLONG bytes = (ULONGLONG)(cSize + 1U) *
                              (1ULL << (cSizeMult + 2U)) *
                              (1ULL << readBlLen);
            ctx->totalSectors = (UINT32)(bytes / EMMC_SECTOR_SIZE);
        }
    }

    /* CMD7: SELECT_CARD */
    if (!Ssp0SendCmd(ctx, 7U, EMMC_RCA_SHIFTED, TRUE, FALSE, FALSE, &r0, NULL, NULL, NULL) ||
        (r0 & EMMC_R1_ERR_MASK) != 0U)
    {
        RETAILMSG(1, (L"[EMMC] ERROR: CMD7 failed (R1=%08X)\r\n", r0));
        return FALSE;
    }

    /* CMD16: SET_BLOCKLEN = 512 */
    if (!Ssp0SendCmd(ctx, 16U, EMMC_SECTOR_SIZE, TRUE, FALSE, FALSE, &r0, NULL, NULL, NULL) ||
        (r0 & EMMC_R1_ERR_MASK) != 0U)
    {
        RETAILMSG(1, (L"[EMMC] ERROR: CMD16 failed (R1=%08X)\r\n", r0));
        return FALSE;
    }

    /* Raise clock to safe 18 MHz (<= 20 MHz std MMC) before reading EXT_CSD */
    ctx->timingReg = EMMC_TIMING_18MHZ;
    Ssp0Wr(ctx, SSP_OFF_TIMING, ctx->timingReg);

    if (specVers >= 4U)
    {
        /* CMD8: SEND_EXT_CSD (512-byte read in 1-bit mode) */
        memset(extBytes, 0, EMMC_SECTOR_SIZE);
        if (!Ssp0ReadBlocksPio(ctx, 8U, 0U, 1U, ctx->bounceWords))
        {
            if (ctx->sectorMode)
            {
                RETAILMSG(1, (L"[EMMC] ERROR: CMD8 SEND_EXT_CSD failed on high-capacity eMMC\r\n"));
                return FALSE;
            }
        }
        else
        {
            extSecCount = (UINT32)extBytes[212] |
                          ((UINT32)extBytes[213] << 8) |
                          ((UINT32)extBytes[214] << 16) |
                          ((UINT32)extBytes[215] << 24);
            cardType = extBytes[196];
            partCfg  = extBytes[179];

            /* Verify User Data Area (PARTITION_ACCESS == 0) is active, not Boot Partition */
            if ((partCfg & 0x07U) != 0U)
            {
                RETAILMSG(1, (L"[EMMC] ERROR: Active eMMC partition is not User Data Area (EXT_CSD[179]=0x%02X)\r\n",
                              (UINT32)partCfg));
                return FALSE;
            }

            if (extSecCount != 0U)
            {
                ctx->totalSectors = extSecCount;
            }
        }
    }

    if (ctx->totalSectors == 0U || (ctx->sectorMode && extSecCount == 0U))
    {
        RETAILMSG(1, (L"[EMMC] ERROR: Unable to determine valid eMMC sector count\r\n"));
        return FALSE;
    }

    if (specVers >= 4U)
    {
        UINT32 switchStatus = 0U;

        /* CMD6: Switch to 4-bit bus width (EXT_CSD[183] BUS_WIDTH = 1) */
        if (!Ssp0SendCmd(ctx, 6U, 0x03B70100UL, TRUE, FALSE, FALSE, &r0, NULL, NULL, NULL) ||
            (r0 & EMMC_R1_ERR_MASK) != 0U ||
            !Ssp0WaitCardReady(ctx, 500U, &switchStatus))
        {
            RETAILMSG(1, (L"[EMMC] ERROR: CMD6 4-bit switch failed (R1=%08X ST=%08X)\r\n",
                          r0, switchStatus));
            return FALSE;
        }
        ctx->busWidthBits = SSP_C0_BUS_4BIT;

        /* CMD6: Enable High-Speed timing (EXT_CSD[185] HS_TIMING = 1) for 24 MHz */
        if ((cardType & 0x03U) != 0U)
        {
            switchStatus = 0U;
            if (!Ssp0SendCmd(ctx, 6U, 0x03B90100UL, TRUE, FALSE, FALSE, &r0, NULL, NULL, NULL) ||
                (r0 & EMMC_R1_ERR_MASK) != 0U ||
                !Ssp0WaitCardReady(ctx, 500U, &switchStatus))
            {
                RETAILMSG(1, (L"[EMMC] ERROR: CMD6 HS switch failed (R1=%08X ST=%08X)\r\n",
                              r0, switchStatus));
                return FALSE;
            }
            ctx->timingReg = EMMC_TIMING_24MHZ;
            Ssp0Wr(ctx, SSP_OFF_TIMING, ctx->timingReg);
            hsEnabled = TRUE;
        }

        /* Mandatory read-back verification in 4-bit / final timing mode.
         * Note: JEDEC EXT_CSD[183] (BUS_WIDTH) is write-only and always reads 0x00,
         * so verify SEC_COUNT, DEVICE_TYPE, and HS_TIMING[3:0] instead. */
        memset(extBytes, 0, EMMC_SECTOR_SIZE);
        if (!Ssp0ReadBlocksPio(ctx, 8U, 0U, 1U, ctx->bounceWords))
        {
            RETAILMSG(1, (L"[EMMC] ERROR: Post-switch EXT_CSD verification read failed\r\n"));
            return FALSE;
        }
        verifySecCount = (UINT32)extBytes[212] |
                         ((UINT32)extBytes[213] << 8) |
                         ((UINT32)extBytes[214] << 16) |
                         ((UINT32)extBytes[215] << 24);
        if ((extSecCount != 0U && verifySecCount != extSecCount) ||
            (extBytes[196] != cardType) ||
            (hsEnabled && (extBytes[185] & 0x0FU) != 1U))
        {
            RETAILMSG(1, (L"[EMMC] ERROR: Post-switch EXT_CSD mismatch (sec=%lu/%lu type=%02X/%02X hs=%02X)\r\n",
                          verifySecCount, extSecCount,
                          (UINT32)extBytes[196], (UINT32)cardType,
                          (UINT32)extBytes[185]));
            return FALSE;
        }
    }

    RETAILMSG(1, (L"[EMMC] PW-SH1 internal eMMC ready (SSP0/DSK9): %lu sectors (%lu MiB), %s, %u-bit, %u MHz\r\n",
                  ctx->totalSectors,
                  (ctx->totalSectors / 2048U),
                  ctx->sectorMode ? L"sector-mode" : L"byte-mode",
                  (ctx->busWidthBits == SSP_C0_BUS_4BIT) ? 4U : 1U,
                  hsEnabled ? 24U : 18U));

    ctx->initialized = TRUE;
    return TRUE;
}

static BOOL SafeCopyFromCaller(UINT8 *dst, const UINT8 *src, DWORD len)
{
    __try
    {
        memcpy(dst, src, len);
        return TRUE;
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        return FALSE;
    }
}

static BOOL SafeCopyToCaller(UINT8 *dst, const UINT8 *src, DWORD len)
{
    __try
    {
        memcpy(dst, src, len);
        return TRUE;
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        return FALSE;
    }
}

static VOID SanitizeSharpMbrInRam(UINT8 *mbr, BOOL *pLogged)
{
    UINT8 entries[4][16];
    UINT32 lbas[4];
    UINT32 count = 0U, i, j;
    BOOL modified = FALSE;

    if (mbr[510] != 0x55U || mbr[511] != 0xAAU)
    {
        return;
    }

    for (i = 0U; i < 4U; i++)
    {
        const UINT8 *src = mbr + 446U + i * 16U;
        UINT32 lba = (UINT32)src[8] | ((UINT32)src[9] << 8) |
                     ((UINT32)src[10] << 16) | ((UINT32)src[11] << 24);
        UINT32 cnt = (UINT32)src[12] | ((UINT32)src[13] << 8) |
                     ((UINT32)src[14] << 16) | ((UINT32)src[15] << 24);
        if (src[4] != 0U || lba != 0U || cnt != 0U)
        {
            memcpy(entries[count], src, 16U);
            if (entries[count][0] != 0x00U && entries[count][0] != 0x80U)
            {
                entries[count][0] = 0x00U;
                modified = TRUE;
            }
            lbas[count] = lba;
            count++;
        }
    }

    /* Sort non-empty MBR entries by ascending LBA so CE 6.0 mspart.dll accepts them */
    for (i = 0U; i < count; i++)
    {
        for (j = i + 1U; j < count; j++)
        {
            if (lbas[j] < lbas[i])
            {
                UINT8 tmp[16];
                UINT32 tl = lbas[i];
                lbas[i] = lbas[j];
                lbas[j] = tl;
                memcpy(tmp, entries[i], 16U);
                memcpy(entries[i], entries[j], 16U);
                memcpy(entries[j], tmp, 16U);
                modified = TRUE;
            }
        }
    }

    if (modified)
    {
        memset(mbr + 446U, 0, 64U);
        for (i = 0U; i < count; i++)
        {
            memcpy(mbr + 446U + i * 16U, entries[i], 16U);
        }
        if (pLogged != NULL && !(*pLogged))
        {
            *pLogged = TRUE;
            RETAILMSG(1, (L"[EMMC] Normalized SHARP MBR in RAM for mspart (Sector 0 protected)\r\n"));
        }
    }
}

static BOOL HandleDiskRw(BRAIN_EMMC_CTX *ctx, PBYTE pBufIn, DWORD dwLenIn,
                         PDWORD pdwActualOut, BOOL isWrite)
{
    PSG_REQ pSgCaller;
    SG_BUF localSg[EMMC_MAX_SG_BUFS];
    PVOID mappedPtrs[EMMC_MAX_SG_BUFS];
    DWORD mappedLens[EMMC_MAX_SG_BUFS];
    DWORD numSg = 0U, startSec = 0U, numSec = 0U;
    DWORD i, totalBytes = 0U, expectedBytes;
    DWORD remSec, curSec;
    DWORD sgIdx = 0U, sgOff = 0U;
    DWORD srStatus = ERROR_SUCCESS;
    BOOL ok = TRUE;

    if (pBufIn == NULL || dwLenIn < sizeof(SG_REQ))
    {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }

    pSgCaller = (PSG_REQ)pBufIn;

    /* Copy SG_REQ header & descriptor list into sterile kernel stack buffers (TOCTOU safe) */
    __try
    {
        startSec = pSgCaller->sr_start;
        numSec   = pSgCaller->sr_num_sec;
        numSg    = pSgCaller->sr_num_sg;
        if (numSg == 0U || numSg > EMMC_MAX_SG_BUFS || numSec == 0U ||
            dwLenIn < (sizeof(SG_REQ) + (numSg - 1U) * sizeof(SG_BUF)))
        {
            ok = FALSE;
        }
        else
        {
            memcpy(localSg, pSgCaller->sr_sglist, numSg * sizeof(SG_BUF));
        }
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }

    if (!ok)
    {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }

    if (startSec >= ctx->totalSectors || numSec > (ctx->totalSectors - startSec))
    {
        __try { pSgCaller->sr_status = ERROR_SECTOR_NOT_FOUND; } __except (EXCEPTION_EXECUTE_HANDLER) {}
        SetLastError(ERROR_SECTOR_NOT_FOUND);
        return FALSE;
    }

    /* Protect physical Sector 0 (SHARP MBR with boot=0x02) from accidental overwrite */
    if (isWrite && startSec == 0U)
    {
        __try { pSgCaller->sr_status = ERROR_WRITE_PROTECT; } __except (EXCEPTION_EXECUTE_HANDLER) {}
        SetLastError(ERROR_WRITE_PROTECT);
        return FALSE;
    }

    if (numSec > (0xFFFFFFFFUL / EMMC_SECTOR_SIZE))
    {
        __try { pSgCaller->sr_status = ERROR_INVALID_PARAMETER; } __except (EXCEPTION_EXECUTE_HANDLER) {}
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    expectedBytes = numSec * EMMC_SECTOR_SIZE;

    memset(mappedPtrs, 0, sizeof(mappedPtrs));
    memset(mappedLens, 0, sizeof(mappedLens));

    for (i = 0U; i < numSg; i++)
    {
        DWORD len = localSg[i].sb_len;
        if (len > (0xFFFFFFFFUL - totalBytes))
        {
            ok = FALSE;
            break;
        }
        totalBytes += len;
        if (len > 0U)
        {
            HRESULT hr = CeOpenCallerBuffer(&mappedPtrs[i],
                                            localSg[i].sb_buf,
                                            len,
                                            isWrite ? ARG_I_PTR : ARG_O_PTR,
                                            FALSE);
            if (FAILED(hr) || mappedPtrs[i] == NULL)
            {
                ok = FALSE;
                break;
            }
            mappedLens[i] = len;
        }
    }

    /* Accept totalBytes >= expectedBytes (standard CE block driver convention) */
    if (!ok || totalBytes < expectedBytes)
    {
        for (i = 0U; i < numSg; i++)
        {
            if (mappedPtrs[i] != NULL)
            {
                CeCloseCallerBuffer(mappedPtrs[i], localSg[i].sb_buf,
                                    mappedLens[i], isWrite ? ARG_I_PTR : ARG_O_PTR);
            }
        }
        __try { pSgCaller->sr_status = ERROR_INVALID_PARAMETER; } __except (EXCEPTION_EXECUTE_HANDLER) {}
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }

    EnterCriticalSection(&ctx->cs);
    if (!ctx->initialized)
    {
        ok = FALSE;
        srStatus = ERROR_NOT_READY;
    }
    else
    {
        Ssp0GateClock(ctx, FALSE);

        curSec = startSec;
        remSec = numSec;
        while (remSec > 0U && ok)
        {
            DWORD chunkSecs = (remSec > EMMC_MAX_CHUNK_SECS) ? EMMC_MAX_CHUNK_SECS : remSec;
            DWORD chunkBytes = chunkSecs * EMMC_SECTOR_SIZE;
            UINT32 cardArg = ctx->sectorMode ? curSec : (curSec * EMMC_SECTOR_SIZE);
            UINT8 *bounce = (UINT8 *)ctx->bounceWords;

            if (isWrite)
            {
                DWORD copied = 0U;
                while (copied < chunkBytes && sgIdx < numSg)
                {
                    DWORD avail = mappedLens[sgIdx] - sgOff;
                    DWORD take = ((chunkBytes - copied) < avail) ? (chunkBytes - copied) : avail;
                    if (take > 0U)
                    {
                        if (!SafeCopyFromCaller(bounce + copied,
                                                (const UINT8 *)mappedPtrs[sgIdx] + sgOff, take))
                        {
                            ok = FALSE;
                            srStatus = ERROR_INVALID_PARAMETER;
                            break;
                        }
                        copied += take;
                        sgOff  += take;
                    }
                    if (sgOff >= mappedLens[sgIdx])
                    {
                        sgIdx++;
                        sgOff = 0U;
                    }
                }

                if (ok)
                {
                    ok = Ssp0WriteBlocksPio(ctx, (chunkSecs > 1U) ? 25U : 24U,
                                            cardArg, chunkSecs, ctx->bounceWords);
                    if (!ok)
                    {
                        srStatus = ERROR_GEN_FAILURE;
                    }
                }
            }
            else
            {
                ok = Ssp0ReadBlocksPio(ctx, (chunkSecs > 1U) ? 18U : 17U,
                                       cardArg, chunkSecs, ctx->bounceWords);
                if (!ok)
                {
                    srStatus = ERROR_GEN_FAILURE;
                }
                else
                {
                    if (curSec == 0U)
                    {
                        SanitizeSharpMbrInRam(bounce, &ctx->loggedMbrNorm);
                    }
                    {
                        DWORD copied = 0U;
                        while (copied < chunkBytes && sgIdx < numSg)
                        {
                            DWORD avail = mappedLens[sgIdx] - sgOff;
                            DWORD take = ((chunkBytes - copied) < avail) ? (chunkBytes - copied) : avail;
                            if (take > 0U)
                            {
                                if (!SafeCopyToCaller((UINT8 *)mappedPtrs[sgIdx] + sgOff,
                                                      bounce + copied, take))
                                {
                                    ok = FALSE;
                                    srStatus = ERROR_INVALID_PARAMETER;
                                    break;
                                }
                                copied += take;
                                sgOff  += take;
                            }
                            if (sgOff >= mappedLens[sgIdx])
                            {
                                sgIdx++;
                                sgOff = 0U;
                            }
                        }
                    }
                }
            }

            curSec += chunkSecs;
            remSec -= chunkSecs;
        }

        Ssp0GateClock(ctx, TRUE);
    }
    LeaveCriticalSection(&ctx->cs);

    for (i = 0U; i < numSg; i++)
    {
        if (mappedPtrs[i] != NULL)
        {
            CeCloseCallerBuffer(mappedPtrs[i], localSg[i].sb_buf,
                                mappedLens[i], isWrite ? ARG_I_PTR : ARG_O_PTR);
        }
    }

    __try
    {
        pSgCaller->sr_status = ok ? ERROR_SUCCESS : srStatus;
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        ok = FALSE;
        srStatus = ERROR_INVALID_PARAMETER;
    }

    if (ok)
    {
        if (pdwActualOut != NULL)
        {
            *pdwActualOut = expectedBytes;
        }
    }
    else
    {
        RETAILMSG(1, (L"[EMMC] RW FAIL wr=%u sec=%lu n=%lu sg=%lu err=%lu\r\n",
                      isWrite ? 1U : 0U, startSec, numSec, numSg, srStatus));
        SetLastError(srStatus);
    }
    return ok;
}

BOOL WINAPI DllMain(HANDLE hInst, DWORD dwReason, LPVOID lpReserved)
{
    UNREFERENCED_PARAMETER(hInst);
    UNREFERENCED_PARAMETER(lpReserved);
    if (dwReason == DLL_PROCESS_ATTACH)
    {
        DisableThreadLibraryCalls((HMODULE)hInst);
    }
    return TRUE;
}

DWORD DSK_Init(DWORD dwContext)
{
    BRAIN_EMMC_CTX *ctx;
    PHYSICAL_ADDRESS pa;

    UNREFERENCED_PARAMETER(dwContext);

    ctx = (BRAIN_EMMC_CTX *)LocalAlloc(LPTR, sizeof(BRAIN_EMMC_CTX));
    if (ctx == NULL)
    {
        return 0;
    }
    InitializeCriticalSection(&ctx->cs);

    pa.QuadPart = CSP_BASE_REG_PA_SSP0;
    ctx->pSsp0 = (volatile UINT8 *)MmMapIoSpace(pa, 0x1000, FALSE);
    pa.QuadPart = CSP_BASE_REG_PA_CLKCTRL;
    ctx->pClkCtrl = (volatile UINT8 *)MmMapIoSpace(pa, 0x1000, FALSE);
    pa.QuadPart = IMAGE_WINCE_DDKCLK_RAM_PA_START;
    ctx->pClkCfg = (PDDK_CLK_CONFIG)MmMapIoSpace(pa, IMAGE_WINCE_DDKCLK_RAM_SIZE, FALSE);

    if (ctx->pSsp0 == NULL || ctx->pClkCtrl == NULL || ctx->pClkCfg == NULL)
    {
        RETAILMSG(1, (L"[EMMC] ERROR: MmMapIoSpace failed\r\n"));
        goto fail;
    }

    if (!InitEmmcCard(ctx))
    {
        goto fail;
    }

    /* Gate SSP0 clock cleanly when idle between I/O transactions */
    Ssp0GateClock(ctx, TRUE);
    return (DWORD)ctx;

fail:
    if (ctx->pClkCtrl != NULL)
    {
        Ssp0GateClock(ctx, TRUE);
    }
    if (ctx->refIo0Held && ctx->pClkCfg != NULL)
    {
        DDKClockLock();
        if (ctx->pClkCfg->rootRefCount[DDK_CLOCK_BAUD_SOURCE_REF_IO0] > 0U)
        {
            ctx->pClkCfg->rootRefCount[DDK_CLOCK_BAUD_SOURCE_REF_IO0]--;
        }
        DDKClockUnlock();
    }
    if (ctx->pClkCfg  != NULL) MmUnmapIoSpace((PVOID)ctx->pClkCfg, IMAGE_WINCE_DDKCLK_RAM_SIZE);
    if (ctx->pClkCtrl != NULL) MmUnmapIoSpace((PVOID)ctx->pClkCtrl, 0x1000);
    if (ctx->pSsp0    != NULL) MmUnmapIoSpace((PVOID)ctx->pSsp0, 0x1000);
    DeleteCriticalSection(&ctx->cs);
    LocalFree(ctx);
    return 0;
}

BOOL DSK_Deinit(DWORD hDeviceContext)
{
    BRAIN_EMMC_CTX *ctx = (BRAIN_EMMC_CTX *)hDeviceContext;
    if (ctx == NULL)
    {
        return FALSE;
    }

    EnterCriticalSection(&ctx->cs);
    ctx->initialized = FALSE;
    Ssp0GateClock(ctx, TRUE);
    if (ctx->refIo0Held && ctx->pClkCfg != NULL)
    {
        DDKClockLock();
        if (ctx->pClkCfg->rootRefCount[DDK_CLOCK_BAUD_SOURCE_REF_IO0] > 0U)
        {
            ctx->pClkCfg->rootRefCount[DDK_CLOCK_BAUD_SOURCE_REF_IO0]--;
        }
        DDKClockUnlock();
        ctx->refIo0Held = FALSE;
    }
    LeaveCriticalSection(&ctx->cs);

    if (ctx->pClkCfg  != NULL) MmUnmapIoSpace((PVOID)ctx->pClkCfg, IMAGE_WINCE_DDKCLK_RAM_SIZE);
    if (ctx->pClkCtrl != NULL) MmUnmapIoSpace((PVOID)ctx->pClkCtrl, 0x1000);
    if (ctx->pSsp0    != NULL) MmUnmapIoSpace((PVOID)ctx->pSsp0, 0x1000);
    DeleteCriticalSection(&ctx->cs);
    LocalFree(ctx);
    return TRUE;
}

DWORD DSK_Open(DWORD hDeviceContext, DWORD AccessCode, DWORD ShareMode)
{
    UNREFERENCED_PARAMETER(AccessCode);
    UNREFERENCED_PARAMETER(ShareMode);
    return hDeviceContext;
}

BOOL DSK_Close(DWORD hOpenContext)
{
    UNREFERENCED_PARAMETER(hOpenContext);
    return TRUE;
}

VOID DSK_PowerUp(DWORD hDeviceContext)
{
    UNREFERENCED_PARAMETER(hDeviceContext);
}

VOID DSK_PowerDown(DWORD hDeviceContext)
{
    UNREFERENCED_PARAMETER(hDeviceContext);
}

BOOL DSK_IOControl(DWORD hOpenContext, DWORD dwCode,
                   PBYTE pBufIn, DWORD dwLenIn,
                   PBYTE pBufOut, DWORD dwLenOut, PDWORD pdwActualOut)
{
    BRAIN_EMMC_CTX *ctx = (BRAIN_EMMC_CTX *)hOpenContext;
    if (ctx == NULL || !ctx->initialized)
    {
        SetLastError(ERROR_INVALID_HANDLE);
        return FALSE;
    }

    if (pdwActualOut != NULL)
    {
        *pdwActualOut = 0;
    }

    switch (dwCode)
    {
        case IOCTL_DISK_GETINFO:
        case DISK_IOCTL_GETINFO:
        {
            DISK_INFO di;
            PBYTE dst = (pBufOut != NULL && dwLenOut >= sizeof(DISK_INFO)) ? pBufOut :
                        ((pBufIn != NULL && dwLenIn >= sizeof(DISK_INFO)) ? pBufIn : NULL);
            if (dst == NULL)
            {
                SetLastError(ERROR_INVALID_PARAMETER);
                return FALSE;
            }
            memset(&di, 0, sizeof(di));
            di.di_total_sectors  = ctx->totalSectors;
            di.di_bytes_per_sect = EMMC_SECTOR_SIZE;
            di.di_flags          = DISK_INFO_FLAG_CHS_UNCERTAIN |
                                   DISK_INFO_FLAG_MBR |
                                   DISK_INFO_FLAG_PAGEABLE;
            if (!SafeCopyToCaller(dst, (const UINT8 *)&di, sizeof(DISK_INFO)))
            {
                SetLastError(ERROR_INVALID_PARAMETER);
                return FALSE;
            }
            if (pdwActualOut != NULL) *pdwActualOut = sizeof(DISK_INFO);
            return TRUE;
        }

        case IOCTL_DISK_SETINFO:
        case DISK_IOCTL_SETINFO:
        case IOCTL_DISK_INITIALIZED:
        case DISK_IOCTL_INITIALIZED:
        case IOCTL_DISK_FLUSH_CACHE:
            return TRUE;

        case IOCTL_DISK_DEVICE_INFO:
        {
            STORAGEDEVICEINFO sdi;
            PBYTE dst = (pBufIn != NULL && dwLenIn >= sizeof(STORAGEDEVICEINFO)) ? pBufIn :
                        ((pBufOut != NULL && dwLenOut >= sizeof(STORAGEDEVICEINFO)) ? pBufOut : NULL);
            if (dst == NULL)
            {
                SetLastError(ERROR_INVALID_PARAMETER);
                return FALSE;
            }
            memset(&sdi, 0, sizeof(sdi));
            sdi.cbSize        = sizeof(STORAGEDEVICEINFO);
            wcscpy(sdi.szProfile, L"InternalEMMC");
            sdi.dwDeviceClass = STORAGE_DEVICE_CLASS_BLOCK;
            sdi.dwDeviceType  = STORAGE_DEVICE_TYPE_FLASH;
            sdi.dwDeviceFlags = STORAGE_DEVICE_FLAG_READWRITE;
            if (!SafeCopyToCaller(dst, (const UINT8 *)&sdi, sizeof(STORAGEDEVICEINFO)))
            {
                SetLastError(ERROR_INVALID_PARAMETER);
                return FALSE;
            }
            if (pdwActualOut != NULL) *pdwActualOut = sizeof(STORAGEDEVICEINFO);
            return TRUE;
        }

        case IOCTL_DISK_GETNAME:
        case DISK_IOCTL_GETNAME:
        {
            static const WCHAR szName[] = L"InternalFlash";
            DWORD cb = sizeof(szName);
            if (pBufOut == NULL || dwLenOut < cb)
            {
                SetLastError(ERROR_INSUFFICIENT_BUFFER);
                return FALSE;
            }
            if (!SafeCopyToCaller(pBufOut, (const UINT8 *)szName, cb))
            {
                SetLastError(ERROR_INVALID_PARAMETER);
                return FALSE;
            }
            if (pdwActualOut != NULL) *pdwActualOut = cb;
            return TRUE;
        }

        case IOCTL_DISK_READ:
        case DISK_IOCTL_READ:
            return HandleDiskRw(ctx, pBufIn, dwLenIn, pdwActualOut, FALSE);

        case IOCTL_DISK_WRITE:
        case DISK_IOCTL_WRITE:
            return HandleDiskRw(ctx, pBufIn, dwLenIn, pdwActualOut, TRUE);

        case IOCTL_DISK_FORMAT_MEDIA:
        case DISK_IOCTL_FORMAT_MEDIA:
            SetLastError(ERROR_WRITE_PROTECT);
            return FALSE;

        default:
            SetLastError(ERROR_NOT_SUPPORTED);
            return FALSE;
    }
}
