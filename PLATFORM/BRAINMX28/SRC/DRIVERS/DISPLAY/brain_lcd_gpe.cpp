/*
 * MIT License - SHARP Brain CE 6.0 BSP (BRAINMX28)
 *
 * Clean-room GPE display driver for SHARP Brain PW-SH1 (i.MX28 LCDIF 16-bit
 * 8080 System/MPU mode, 800x480 RGB565 on ILI9805).
 *
 * Architecture & Hardware Safety Invariants:
 *   - Calls IOCTL_BRAIN_LCD_HANDOFF before touching LCDIF so OAL early console
 *     quiesces cleanly.
 *   - Never toggles HW_LCDIF_CTRL1.RESET (bit 0), never touches 1.8V LCD pads,
 *     never touches APBH CH0 (SSP0 / internal eMMC), never mutates clocks/PWM.
 *   - Uses verified PW-SH1 register offsets: HW_CLKCTRL_DIS_LCDIF (+0x120),
 *     HW_DIGCTL_MICROSECONDS (+0x0C0), HW_APBH_CH13_SEMA (+0x6F0), and software
 *     RMW on HW_LCDIF_VDCTRL3 (+0xA0) / HW_LCDIF_VDCTRL4 (+0xB0) (no HW SCT).
 *   - Renders GDI into a cached 800x480 RGB565 back buffer serialized via m_cs,
 *     then coalesces dirty row spans into a cached DMA buffer at 0x47E00000
 *     flushed with CacheRangeFlush(CACHE_SYNC_WRITEBACK) via a yielding thread.
 */

#define DDI 1
#pragma warning(push)
#pragma warning(disable: 4100 4115 4127 4201 4204 4214)
#include <windows.h>
#include <ceddk.h>
#include <pkfuncs.h>
#include <pwingdi.h>
#include <winioctl.h>
#include <winddi.h>
#include <gpe.h>
#pragma warning(pop)

#include "pwsh1_board.h"
#include "ioctl_cfg.h"

/* i.MX28 physical register bases (MCIMX28RM) */
#define MX28_PA_APBH                0x80004000UL
#define MX28_PA_DIGCTL              0x8001C000UL
#define MX28_PA_LCDIF               0x80030000UL
#define MX28_PA_CLKCTRL             0x80040000UL
#define MX28_REG_MAP_SIZE           0x00001000UL

/* i.MX28 LCDIF register offsets (verified against mx28_regslcdif.h) */
#define REG_LCDIF_CTRL              0x000U
#define REG_LCDIF_CTRL_SET          0x004U
#define REG_LCDIF_CTRL_CLR          0x008U
#define REG_LCDIF_CTRL1             0x010U
#define REG_LCDIF_CTRL1_SET         0x014U
#define REG_LCDIF_CTRL1_CLR         0x018U
#define REG_LCDIF_CTRL2_CLR         0x028U
#define REG_LCDIF_TRANSFER_COUNT    0x030U
#define REG_LCDIF_CUR_BUF           0x040U
#define REG_LCDIF_NEXT_BUF          0x050U
#define REG_LCDIF_TIMING            0x060U
/* VDCTRL3 (+0xA0) and VDCTRL4 (+0xB0) have NO hardware SCT registers on i.MX28 */
#define REG_LCDIF_VDCTRL3           0x0A0U
#define REG_LCDIF_VDCTRL4           0x0B0U
#define REG_LCDIF_DATA              0x180U
#define REG_LCDIF_STAT              0x1B0U

#define LCDIF_CTRL_RUN              (1U << 0)
#define LCDIF_CTRL_DATA_FORMAT_24   (1U << 1)
#define LCDIF_CTRL_DATA_FORMAT_18   (1U << 2)
#define LCDIF_CTRL_DATA_FORMAT_16   (1U << 3)
#define LCDIF_CTRL_MASTER           (1U << 5)
#define LCDIF_CTRL_PXP_HANDSHAKE    (1U << 6)
#define LCDIF_CTRL_RGB_TO_YCBCR     (1U << 7)
#define LCDIF_CTRL_WORD_LEN_MASK    (3U << 8)
#define LCDIF_CTRL_BUS_WIDTH_MASK   (3U << 10)
#define LCDIF_CTRL_CSC_SWIZ_MASK    (3U << 12)
#define LCDIF_CTRL_IN_SWIZ_MASK     (3U << 14)
#define LCDIF_CTRL_DATA_SELECT      (1U << 16)
#define LCDIF_CTRL_DOTCLK_MODE      (1U << 17)
#define LCDIF_CTRL_VSYNC_MODE       (1U << 18)
#define LCDIF_CTRL_BYPASS_COUNT     (1U << 19)
#define LCDIF_CTRL_DVI_MODE         (1U << 20)
#define LCDIF_CTRL_SHIFT_NUM_MASK   (0x1FU << 21)
#define LCDIF_CTRL_SHIFT_DIR        (1U << 26)
#define LCDIF_CTRL_WAIT_VSYNC_EDGE  (1U << 27)
#define LCDIF_CTRL_READ_WRITEB      (1U << 28)
#define LCDIF_CTRL_YCBCR422_IN      (1U << 29)
#define LCDIF_CTRL_CLKGATE          (1U << 30)
#define LCDIF_CTRL_SFTRST           (1U << 31)

#define LCDIF_CTRL1_MODE86          (1U << 1)
#define LCDIF_CTRL1_BUSY_ENABLE     (1U << 2)
#define LCDIF_CTRL1_BYTE_PACK_SHIFT 16U
#define LCDIF_CTRL1_BYTE_PACK_MASK  (0xFU << LCDIF_CTRL1_BYTE_PACK_SHIFT)
#define LCDIF_CTRL1_FIFO_CLEAR      (1U << 21)
#define LCDIF_CTRL1_INTERLACE_MASK  ((1U << 22) | (1U << 23))
#define LCDIF_CTRL1_COMBINE_WR_STRB (1U << 27)

#define LCDIF_CTRL2_LINE_PAT_MASK   0x00077000U
#define LCDIF_VDCTRL3_VSYNC_ONLY    (1U << 28)
#define LCDIF_VDCTRL4_SYNC_SIG_ON   (1U << 18)
#define LCDIF_STAT_LFIFO_FULL       (1U << 29)

/* APBH CH13 = LCDIF ONLY (NEVER touch CH0 = SSP0 / internal eMMC!) */
#define REG_APBH_CTRL0              0x000U
#define REG_APBH_CHANNEL_CTRL       0x030U
#define REG_APBH_CHANNEL_CTRL_SET   0x034U
#define REG_APBH_CH13_SEMA          0x6F0U
#define APBH_CTRL0_SFTRST           (1U << 31)
#define APBH_CTRL0_CLKGATE          (1U << 30)
#define APBH_CTRL0_CLKGATE_CH13     (1U << 13)
#define APBH_RESET_CH13_LCDIF       (1U << 29)

#define REG_CLKCTRL_DIS_LCDIF       0x120U
#define CLKCTRL_DIS_LCDIF_CLKGATE   (1U << 31)

#define REG_DIGCTL_CTRL_CLR         0x008U
#define REG_DIGCTL_MICROSECONDS     0x0C0U
#define DIGCTL_CTRL_XTAL24M_GATE    (1U << 30)

/* PW-SH1 ILI9805 MIPI DCS configuration */
#define PWSH1_MIPI_COLMOD_RGB565    0x55U
#define PWSH1_MIPI_MADCTL_VAL       ((1U << 5) | (1U << 3)) /* MV | BGR */

#define LCDIF_TIMEOUT_US            150000U
#define LCDIF_TIMEOUT_MS            150U
#define LCDIF_FALLBACK_ITERS        4000000U
#define REFRESH_WAKE_POLL_MS        250U
#define MAX_CURSOR_DIM              64

INSTANTIATE_GPE_ZONES(0x0003, "BrainLCD", "MPU", "Flush")

BOOL APIENTRY GPEEnableDriver(
    ULONG version,
    ULONG cj,
    DRVENABLEDATA *pData,
    ENGCALLBACKS *pCallbacks
);

static ULONG s_rgb565Masks[3] = { 0xF800UL, 0x07E0UL, 0x001FUL };

class BrainGPE : public GPE
{
private:
    GPEMode             m_modeInfo;
    CRITICAL_SECTION    m_cs;
    CRITICAL_SECTION    m_hwCs; /* Serializes LCDIF HW access vs DrvEscape(SETPOWERMANAGEMENT); NEVER acquired in PowerHandler() */
    volatile UINT8     *m_lcdifBase;
    volatile UINT8     *m_clkBase;
    volatile UINT8     *m_digctlBase;
    volatile UINT8     *m_apbhBase;
    UINT16             *m_dmaBufVa;
    BOOL                m_dmaBufCached;
    UINT16             *m_drawBuf;
    BOOL                m_hwReady;
    BOOL                m_handoffDone;
    BOOL                m_earlyWasActive;
    BOOL                m_loggedFirstBlt;
    volatile BOOL       m_poweredOff;
    volatile LONG       m_dirty;
    volatile LONG       m_forceFullDirty;
    int                 m_dirtyYMin;
    int                 m_dirtyYMax;
    UINT32              m_timeoutLogCount;

    HANDLE              m_hFlushEvent;
    HANDLE              m_hStopEvent;
    HANDLE              m_hLidClosedEvent;
    HANDLE              m_hLidWakeEvent;
    HANDLE              m_hRefreshThread;

    /* Software cursor state (strictly guarded by m_cs) */
    BOOL                m_cursorEnabled;
    BOOL                m_cursorDrawn;
    int                 m_cursorX;
    int                 m_cursorY;
    int                 m_cursorHotX;
    int                 m_cursorHotY;
    int                 m_cursorW;
    int                 m_cursorH;
    RECTL               m_cursorRect;
    UINT16              m_cursorAnd[MAX_CURSOR_DIM * MAX_CURSOR_DIM];
    UINT16              m_cursorXor[MAX_CURSOR_DIM * MAX_CURSOR_DIM];
    UINT16              m_cursorSave[MAX_CURSOR_DIM * MAX_CURSOR_DIM];

    static __inline UINT32 RegRd(volatile UINT8 *base, UINT32 off)
    {
        return *(volatile UINT32 *)(base + off);
    }

    static __inline VOID RegWr(volatile UINT8 *base, UINT32 off, UINT32 val)
    {
        *(volatile UINT32 *)(base + off) = val;
    }

    BOOL WaitMaskClearUs(volatile UINT8 *base, UINT32 off, UINT32 mask, UINT32 timeoutUs);
    BOOL WaitRunIdleYielding(UINT32 timeoutMs);
    BOOL IsLidClosed(VOID) const;
    BOOL LcdifWriteByte(UINT8 payload, BOOL isData);
    BOOL InitLcdifMpu(VOID);
    BOOL EnsureHardwareOwned(VOID);
    VOID AddDirtyRowsLocked(int yTop, int yBottom);
    VOID MarkDirty(VOID);
    VOID FlushFrameToLcd(VOID);

    VOID CursorEraseLocked(VOID);
    VOID CursorDrawLocked(VOID);
    BOOL RectIntersectsCursorLocked(const RECTL *prc) const;

    SCODE WrappedEmulatedBlt(GPEBltParms *pParms);
    SCODE WrappedEmulatedLine(GPELineParms *pParms);

    static DWORD WINAPI RefreshThreadProc(LPVOID lpParam);
    VOID RefreshLoop(VOID);

public:
    BrainGPE();
    virtual ~BrainGPE();

    BOOL Initialize(VOID);

    virtual int NumModes();
    virtual SCODE GetModeInfo(GPEMode *pMode, int modeNo);
    virtual SCODE SetMode(int modeId, HPALETTE *pPaletteHandle);
    virtual SCODE AllocSurface(GPESurf **ppSurf, int width, int height,
                               EGPEFormat format, int surfaceFlags);
    virtual SCODE BltPrepare(GPEBltParms *pBltParms);
    virtual SCODE BltComplete(GPEBltParms *pBltParms);
    virtual SCODE Line(GPELineParms *pLineParms, EGPEPhase phase = gpeSingle);
    virtual SCODE SetPointerShape(GPESurf *pMask, GPESurf *pColorSurf,
                                  int xHot, int yHot, int cx, int cy);
    virtual SCODE MovePointer(int x, int y);
    virtual SCODE SetPalette(const PALETTEENTRY *src,
                             unsigned short firstEntry,
                             unsigned short numEntries);
    virtual int InVBlank();
    virtual int IsBusy();
    virtual void WaitForNotBusy();
    virtual VOID PowerHandler(BOOL bOff);
    virtual ULONG GetGraphicsCaps();
    virtual ULONG DrvEscape(SURFOBJ *pso, ULONG iEsc,
                            ULONG cjIn, PVOID pvIn,
                            ULONG cjOut, PVOID pvOut);
};

static BrainGPE *s_pBrainGpe = NULL;

BrainGPE::BrainGPE()
    : m_lcdifBase(NULL),
      m_clkBase(NULL),
      m_digctlBase(NULL),
      m_apbhBase(NULL),
      m_dmaBufVa(NULL),
      m_dmaBufCached(FALSE),
      m_drawBuf(NULL),
      m_hwReady(FALSE),
      m_handoffDone(FALSE),
      m_earlyWasActive(FALSE),
      m_loggedFirstBlt(FALSE),
      m_poweredOff(FALSE),
      m_dirty(0),
      m_forceFullDirty(0),
      m_dirtyYMin(0),
      m_dirtyYMax((int)PWSH1_LCD_HEIGHT),
      m_timeoutLogCount(0U),
      m_hFlushEvent(NULL),
      m_hStopEvent(NULL),
      m_hLidClosedEvent(NULL),
      m_hLidWakeEvent(NULL),
      m_hRefreshThread(NULL),
      m_cursorEnabled(FALSE),
      m_cursorDrawn(FALSE),
      m_cursorX(-1),
      m_cursorY(-1),
      m_cursorHotX(0),
      m_cursorHotY(0),
      m_cursorW(0),
      m_cursorH(0)
{
    InitializeCriticalSection(&m_cs);
    InitializeCriticalSection(&m_hwCs);
    memset(&m_cursorRect, 0, sizeof(m_cursorRect));

    m_modeInfo.modeId    = 0;
    m_modeInfo.width     = (int)PWSH1_LCD_WIDTH;
    m_modeInfo.height    = (int)PWSH1_LCD_HEIGHT;
    m_modeInfo.Bpp       = (int)PWSH1_LCD_BPP;
    m_modeInfo.frequency = 30;
    m_modeInfo.format    = gpe16Bpp;

    m_pMode = &m_modeInfo;
    m_nScreenWidth = m_modeInfo.width;
    m_nScreenHeight = m_modeInfo.height;
    m_nScreenWidthSave = m_nScreenWidth;
    m_nScreenHeightSave = m_nScreenHeight;
    m_iRotate = DMDO_0;
}

BrainGPE::~BrainGPE()
{
    BOOL workerStopped = TRUE;

    m_poweredOff = TRUE;
    if (s_pBrainGpe == this)
    {
        s_pBrainGpe = NULL;
    }
    if (m_hStopEvent != NULL)
    {
        SetEvent(m_hStopEvent);
    }
    if (m_hFlushEvent != NULL)
    {
        SetEvent(m_hFlushEvent);
    }
    if (m_hRefreshThread != NULL)
    {
        workerStopped = (WaitForSingleObject(m_hRefreshThread, 2000) == WAIT_OBJECT_0);
        CloseHandle(m_hRefreshThread);
        m_hRefreshThread = NULL;
    }
    if (!workerStopped)
    {
        RETAILMSG(1, (L"[LCDGPE] WARN: RefreshThread did not exit in time; skipping unsafe unmap\r\n"));
        return;
    }
    if (m_hFlushEvent != NULL)
    {
        CloseHandle(m_hFlushEvent);
        m_hFlushEvent = NULL;
    }
    if (m_hStopEvent != NULL)
    {
        CloseHandle(m_hStopEvent);
        m_hStopEvent = NULL;
    }
    if (m_hLidClosedEvent != NULL)
    {
        CloseHandle(m_hLidClosedEvent);
        m_hLidClosedEvent = NULL;
    }
    if (m_hLidWakeEvent != NULL)
    {
        CloseHandle(m_hLidWakeEvent);
        m_hLidWakeEvent = NULL;
    }
    if (m_pPrimarySurface != NULL)
    {
        delete m_pPrimarySurface;
        m_pPrimarySurface = NULL;
    }
    if (m_drawBuf != NULL)
    {
        VirtualFree(m_drawBuf, 0, MEM_RELEASE);
        m_drawBuf = NULL;
    }
    if (m_dmaBufVa != NULL)
    {
        MmUnmapIoSpace(m_dmaBufVa, (PWSH1_LCD_FRAME_BYTES + 0xFFFU) & ~0xFFFU);
        m_dmaBufVa = NULL;
    }
    if (m_lcdifBase != NULL)
    {
        MmUnmapIoSpace((PVOID)m_lcdifBase, MX28_REG_MAP_SIZE);
        m_lcdifBase = NULL;
    }
    if (m_clkBase != NULL)
    {
        MmUnmapIoSpace((PVOID)m_clkBase, MX28_REG_MAP_SIZE);
        m_clkBase = NULL;
    }
    if (m_digctlBase != NULL)
    {
        MmUnmapIoSpace((PVOID)m_digctlBase, MX28_REG_MAP_SIZE);
        m_digctlBase = NULL;
    }
    if (m_apbhBase != NULL)
    {
        MmUnmapIoSpace((PVOID)m_apbhBase, MX28_REG_MAP_SIZE);
        m_apbhBase = NULL;
    }
    DeleteCriticalSection(&m_hwCs);
    DeleteCriticalSection(&m_cs);
}

BOOL BrainGPE::IsLidClosed(VOID) const
{
    return (m_hLidClosedEvent != NULL &&
            WaitForSingleObject(m_hLidClosedEvent, 0) == WAIT_OBJECT_0) ? TRUE : FALSE;
}

BOOL BrainGPE::WaitMaskClearUs(volatile UINT8 *base, UINT32 off, UINT32 mask, UINT32 timeoutUs)
{
    UINT32 startUs = 0U;
    UINT32 iters;
    BOOL useUs = FALSE;

    if (m_digctlBase != NULL)
    {
        startUs = RegRd(m_digctlBase, REG_DIGCTL_MICROSECONDS);
        useUs = TRUE;
    }

    for (iters = 0U; iters < LCDIF_FALLBACK_ITERS; iters++)
    {
        if ((RegRd(base, off) & mask) == 0U)
        {
            return TRUE;
        }
        if (useUs && ((iters & 0x3FU) == 0U))
        {
            UINT32 elapsed = RegRd(m_digctlBase, REG_DIGCTL_MICROSECONDS) - startUs;
            if (elapsed >= timeoutUs)
            {
                return ((RegRd(base, off) & mask) == 0U) ? TRUE : FALSE;
            }
        }
    }
    return ((RegRd(base, off) & mask) == 0U) ? TRUE : FALSE;
}

BOOL BrainGPE::WaitRunIdleYielding(UINT32 timeoutMs)
{
    DWORD startTick;

    if ((RegRd(m_lcdifBase, REG_LCDIF_CTRL) & LCDIF_CTRL_RUN) == 0U)
    {
        return TRUE;
    }

    startTick = GetTickCount();
    while ((RegRd(m_lcdifBase, REG_LCDIF_CTRL) & LCDIF_CTRL_RUN) != 0U)
    {
        if (m_poweredOff)
        {
            return FALSE;
        }
        if ((GetTickCount() - startTick) >= timeoutMs)
        {
            return ((RegRd(m_lcdifBase, REG_LCDIF_CTRL) & LCDIF_CTRL_RUN) == 0U) ? TRUE : FALSE;
        }
        Sleep(1);
    }
    return TRUE;
}

BOOL BrainGPE::LcdifWriteByte(UINT8 payload, BOOL isData)
{
    if (!WaitMaskClearUs(m_lcdifBase, REG_LCDIF_CTRL, LCDIF_CTRL_RUN, LCDIF_TIMEOUT_US))
    {
        return FALSE;
    }

    RegWr(m_lcdifBase, REG_LCDIF_TRANSFER_COUNT, (1U << 16) | 1U);
    RegWr(m_lcdifBase, REG_LCDIF_CTRL_CLR, LCDIF_CTRL_DATA_SELECT | LCDIF_CTRL_RUN);
    if (isData)
    {
        RegWr(m_lcdifBase, REG_LCDIF_CTRL_SET, LCDIF_CTRL_DATA_SELECT);
    }
    RegWr(m_lcdifBase, REG_LCDIF_CTRL_SET, LCDIF_CTRL_RUN);

    if (!WaitMaskClearUs(m_lcdifBase, REG_LCDIF_STAT, LCDIF_STAT_LFIFO_FULL, LCDIF_TIMEOUT_US))
    {
        return FALSE;
    }
    RegWr(m_lcdifBase, REG_LCDIF_DATA, (UINT32)payload);

    return WaitMaskClearUs(m_lcdifBase, REG_LCDIF_CTRL, LCDIF_CTRL_RUN, LCDIF_TIMEOUT_US);
}

BOOL BrainGPE::InitLcdifMpu(VOID)
{
    UINT32 disClk, ctrl, apbhCtrl0;
    BOOL ok = TRUE;

    if (m_digctlBase != NULL)
    {
        RegWr(m_digctlBase, REG_DIGCTL_CTRL_CLR, DIGCTL_CTRL_XTAL24M_GATE);
    }

    disClk = RegRd(m_clkBase, REG_CLKCTRL_DIS_LCDIF);
    if ((disClk & CLKCTRL_DIS_LCDIF_CLKGATE) != 0U)
    {
        RETAILMSG(1, (L"[LCDGPE] ERROR: HW_CLKCTRL_DIS_LCDIF gated (0x%08X)\r\n", disClk));
        return FALSE;
    }

    ctrl = RegRd(m_lcdifBase, REG_LCDIF_CTRL);
    if ((ctrl & (LCDIF_CTRL_SFTRST | LCDIF_CTRL_CLKGATE)) != 0U)
    {
        RETAILMSG(1, (L"[LCDGPE] ERROR: HW_LCDIF_CTRL gated/reset (0x%08X)\r\n", ctrl));
        return FALSE;
    }

    /* Fallback: if built without early LCD and EBOOT left APBH CH13 (LCDIF) active,
     * reset CH13 ONLY. NEVER touch APBH CH0 (SSP0 / internal eMMC)! */
    if (m_apbhBase != NULL)
    {
        apbhCtrl0 = RegRd(m_apbhBase, REG_APBH_CTRL0);
        if ((apbhCtrl0 & (APBH_CTRL0_SFTRST | APBH_CTRL0_CLKGATE | APBH_CTRL0_CLKGATE_CH13)) == 0U)
        {
            if ((RegRd(m_apbhBase, REG_APBH_CH13_SEMA) & 0x00FF0000U) != 0U)
            {
                RegWr(m_apbhBase, REG_APBH_CHANNEL_CTRL_SET, APBH_RESET_CH13_LCDIF);
                WaitMaskClearUs(m_apbhBase, REG_APBH_CHANNEL_CTRL,
                                APBH_RESET_CH13_LCDIF, LCDIF_TIMEOUT_US);
            }
        }
    }

    /* Software RMW on VDCTRL3 (+0xA0) and VDCTRL4 (+0xB0): no hardware SCT on i.MX28 */
    RegWr(m_lcdifBase, REG_LCDIF_VDCTRL3,
          RegRd(m_lcdifBase, REG_LCDIF_VDCTRL3) & ~LCDIF_VDCTRL3_VSYNC_ONLY);
    RegWr(m_lcdifBase, REG_LCDIF_VDCTRL4,
          RegRd(m_lcdifBase, REG_LCDIF_VDCTRL4) & ~LCDIF_VDCTRL4_SYNC_SIG_ON);
    RegWr(m_lcdifBase, REG_LCDIF_CTRL_CLR,
          LCDIF_CTRL_BYPASS_COUNT | LCDIF_CTRL_WAIT_VSYNC_EDGE | LCDIF_CTRL_VSYNC_MODE);

    if (!WaitMaskClearUs(m_lcdifBase, REG_LCDIF_CTRL, LCDIF_CTRL_RUN, LCDIF_TIMEOUT_US))
    {
        RETAILMSG(1, (L"[LCDGPE] ERROR: Timeout waiting for LCDIF RUN==0\r\n"));
        return FALSE;
    }

    /* Clear non-8080 CTRL1/CTRL2 bits while strictly preserving CTRL1.RESET (bit 0) */
    RegWr(m_lcdifBase, REG_LCDIF_CTRL1_CLR,
          LCDIF_CTRL1_MODE86 | LCDIF_CTRL1_BUSY_ENABLE |
          LCDIF_CTRL1_INTERLACE_MASK | LCDIF_CTRL1_COMBINE_WR_STRB);
    RegWr(m_lcdifBase, REG_LCDIF_CTRL2_CLR, LCDIF_CTRL2_LINE_PAT_MASK);
    RegWr(m_lcdifBase, REG_LCDIF_CTRL1_SET, LCDIF_CTRL1_FIFO_CLEAR);
    RegWr(m_lcdifBase, REG_LCDIF_CTRL1_CLR, LCDIF_CTRL1_FIFO_CLEAR);

    RegWr(m_lcdifBase, REG_LCDIF_CTRL_CLR,
          LCDIF_CTRL_MASTER | LCDIF_CTRL_DOTCLK_MODE | LCDIF_CTRL_BYPASS_COUNT |
          LCDIF_CTRL_VSYNC_MODE | LCDIF_CTRL_WAIT_VSYNC_EDGE | LCDIF_CTRL_DVI_MODE |
          LCDIF_CTRL_READ_WRITEB | LCDIF_CTRL_YCBCR422_IN | LCDIF_CTRL_RGB_TO_YCBCR |
          LCDIF_CTRL_PXP_HANDSHAKE | LCDIF_CTRL_DATA_FORMAT_16 | LCDIF_CTRL_DATA_FORMAT_18 |
          LCDIF_CTRL_DATA_FORMAT_24 | LCDIF_CTRL_WORD_LEN_MASK | LCDIF_CTRL_BUS_WIDTH_MASK |
          LCDIF_CTRL_CSC_SWIZ_MASK | LCDIF_CTRL_IN_SWIZ_MASK |
          LCDIF_CTRL_SHIFT_NUM_MASK | LCDIF_CTRL_SHIFT_DIR);

    if (RegRd(m_lcdifBase, REG_LCDIF_TIMING) == 0U)
    {
        RegWr(m_lcdifBase, REG_LCDIF_TIMING, 0x01010101U);
    }

    /* 8-bit MIPI DCS command phase */
    RegWr(m_lcdifBase, REG_LCDIF_CTRL1_CLR, LCDIF_CTRL1_BYTE_PACK_MASK);
    RegWr(m_lcdifBase, REG_LCDIF_CTRL1_SET, (0x3U << LCDIF_CTRL1_BYTE_PACK_SHIFT));

    ok = ok && LcdifWriteByte(0x3AU, FALSE);
    ok = ok && LcdifWriteByte(PWSH1_MIPI_COLMOD_RGB565, TRUE);

    ok = ok && LcdifWriteByte(0x36U, FALSE);
    ok = ok && LcdifWriteByte(PWSH1_MIPI_MADCTL_VAL, TRUE);

    ok = ok && LcdifWriteByte(0x2AU, FALSE);
    ok = ok && LcdifWriteByte(0x00U, TRUE);
    ok = ok && LcdifWriteByte(0x00U, TRUE);
    ok = ok && LcdifWriteByte((UINT8)(((PWSH1_LCD_WIDTH - 1U) >> 8) & 0xFFU), TRUE);
    ok = ok && LcdifWriteByte((UINT8)((PWSH1_LCD_WIDTH - 1U) & 0xFFU), TRUE);

    ok = ok && LcdifWriteByte(0x2BU, FALSE);
    ok = ok && LcdifWriteByte(0x00U, TRUE);
    ok = ok && LcdifWriteByte(0x00U, TRUE);
    ok = ok && LcdifWriteByte((UINT8)(((PWSH1_LCD_HEIGHT - 1U) >> 8) & 0xFFU), TRUE);
    ok = ok && LcdifWriteByte((UINT8)((PWSH1_LCD_HEIGHT - 1U) & 0xFFU), TRUE);

    ok = ok && LcdifWriteByte(0x2CU, FALSE);

    /* Restore 16-bit RGB565 master DMA phase */
    RegWr(m_lcdifBase, REG_LCDIF_CTRL1_CLR, LCDIF_CTRL1_BYTE_PACK_MASK);
    RegWr(m_lcdifBase, REG_LCDIF_CTRL1_SET, (0xFU << LCDIF_CTRL1_BYTE_PACK_SHIFT));
    RegWr(m_lcdifBase, REG_LCDIF_CTRL_SET, LCDIF_CTRL_MASTER | LCDIF_CTRL_DATA_SELECT);

    return ok;
}

BOOL BrainGPE::EnsureHardwareOwned(VOID)
{
    if (m_handoffDone)
    {
        return m_hwReady;
    }

    RETAILMSG(1, (L"[LCDGPE] Taking over LCDIF (early=%u)...\r\n",
                  m_earlyWasActive ? 1U : 0U));

    if (!KernelIoControl(IOCTL_BRAIN_LCD_HANDOFF, NULL, 0, NULL, 0, NULL))
    {
        RETAILMSG(1, (L"[LCDGPE] WARNING: IOCTL_BRAIN_LCD_HANDOFF failed (err=%lu)\r\n",
                      GetLastError()));
    }

    if (m_earlyWasActive)
    {
        /* OAL early console already configured LCDIF + ILI9805 for 800x480 RGB565
         * 16-bit 8080-MPU mode and left the GRAM cursor at (0,0). Keep that proven
         * hardware state untouched and just verify clocks/mode bits. */
        UINT32 disClk = RegRd(m_clkBase, REG_CLKCTRL_DIS_LCDIF);
        UINT32 ctrl   = RegRd(m_lcdifBase, REG_LCDIF_CTRL);
        if ((disClk & CLKCTRL_DIS_LCDIF_CLKGATE) == 0U &&
            (ctrl & (LCDIF_CTRL_SFTRST | LCDIF_CTRL_CLKGATE)) == 0U &&
            WaitRunIdleYielding(LCDIF_TIMEOUT_MS))
        {
            RegWr(m_lcdifBase, REG_LCDIF_CTRL1_CLR, LCDIF_CTRL1_BYTE_PACK_MASK);
            RegWr(m_lcdifBase, REG_LCDIF_CTRL1_SET, (0xFU << LCDIF_CTRL1_BYTE_PACK_SHIFT));
            RegWr(m_lcdifBase, REG_LCDIF_CTRL_SET, LCDIF_CTRL_MASTER | LCDIF_CTRL_DATA_SELECT);
            m_hwReady = TRUE;
        }
        else
        {
            m_hwReady = InitLcdifMpu();
        }
    }
    else
    {
        m_hwReady = InitLcdifMpu();
    }

    m_handoffDone = TRUE;
    return m_hwReady;
}

BOOL BrainGPE::Initialize(VOID)
{
    PHYSICAL_ADDRESS pa;
    DWORD dmaMapBytes = (PWSH1_LCD_FRAME_BYTES + 0xFFFU) & ~0xFFFU;
    BRAIN_BOOT_STATE bootSt;
    DWORD cbOut = 0;

    RETAILMSG(1, (L"[LCDGPE] Initializing PW-SH1 800x480 8080-MPU GPE...\r\n"));

    memset(&bootSt, 0, sizeof(bootSt));
    if (KernelIoControl(IOCTL_BRAIN_GET_BOOT_STATE, NULL, 0,
                        &bootSt, sizeof(bootSt), &cbOut) &&
        bootSt.magic == BRAIN_BOOT_STATE_MAGIC &&
        bootSt.earlyLcdActive != 0U)
    {
        m_earlyWasActive = TRUE;
    }

    pa.HighPart = 0;
    pa.LowPart = MX28_PA_LCDIF;
    m_lcdifBase = (volatile UINT8 *)MmMapIoSpace(pa, MX28_REG_MAP_SIZE, FALSE);

    pa.LowPart = MX28_PA_CLKCTRL;
    m_clkBase = (volatile UINT8 *)MmMapIoSpace(pa, MX28_REG_MAP_SIZE, FALSE);

    pa.LowPart = MX28_PA_DIGCTL;
    m_digctlBase = (volatile UINT8 *)MmMapIoSpace(pa, MX28_REG_MAP_SIZE, FALSE);

    pa.LowPart = MX28_PA_APBH;
    m_apbhBase = (volatile UINT8 *)MmMapIoSpace(pa, MX28_REG_MAP_SIZE, FALSE);

    pa.LowPart = PWSH1_DISPLAY_FB_PA;
    m_dmaBufVa = (UINT16 *)MmMapIoSpace(pa, dmaMapBytes, TRUE);
    if (m_dmaBufVa != NULL)
    {
        m_dmaBufCached = TRUE;
    }
    else
    {
        m_dmaBufVa = (UINT16 *)MmMapIoSpace(pa, dmaMapBytes, FALSE);
        m_dmaBufCached = FALSE;
    }

    m_drawBuf = (UINT16 *)VirtualAlloc(NULL, PWSH1_LCD_FRAME_BYTES,
                                       MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);

    RETAILMSG(1, (L"[LCDGPE] Map lcdif=0x%08X clk=0x%08X dma=0x%08X(c=%u) draw=0x%08X early=%u\r\n",
                  (DWORD)m_lcdifBase, (DWORD)m_clkBase,
                  (DWORD)m_dmaBufVa, m_dmaBufCached ? 1U : 0U,
                  (DWORD)m_drawBuf, m_earlyWasActive ? 1U : 0U));

    if (m_lcdifBase == NULL || m_clkBase == NULL ||
        m_dmaBufVa == NULL || m_drawBuf == NULL)
    {
        RETAILMSG(1, (L"[LCDGPE] ERROR: Resource mapping failed\r\n"));
        return FALSE;
    }

    memset(m_drawBuf, 0, PWSH1_LCD_FRAME_BYTES);

    m_pPrimarySurface = new GPESurf((int)PWSH1_LCD_WIDTH,
                                    (int)PWSH1_LCD_HEIGHT,
                                    (void *)m_drawBuf,
                                    (int)PWSH1_LCD_STRIDE_BYTES,
                                    gpe16Bpp);
    if (m_pPrimarySurface == NULL)
    {
        RETAILMSG(1, (L"[LCDGPE] ERROR: GPESurf allocation failed\r\n"));
        return FALSE;
    }

    m_hFlushEvent     = CreateEvent(NULL, FALSE, FALSE, NULL);
    m_hStopEvent      = CreateEvent(NULL, TRUE, FALSE, NULL);
    m_hLidClosedEvent = CreateEventW(NULL, TRUE, FALSE, BRAIN_LID_CLOSED_EVENT_NAME);
    m_hLidWakeEvent   = CreateEventW(NULL, FALSE, FALSE, BRAIN_LID_WAKE_EVENT_NAME);
    if (m_hFlushEvent == NULL || m_hStopEvent == NULL)
    {
        RETAILMSG(1, (L"[LCDGPE] ERROR: Event creation failed\r\n"));
        return FALSE;
    }

    m_hRefreshThread = CreateThread(NULL, 0, RefreshThreadProc, this, 0, NULL);
    if (m_hRefreshThread == NULL)
    {
        RETAILMSG(1, (L"[LCDGPE] ERROR: CreateThread failed\r\n"));
        return FALSE;
    }
    CeSetThreadPriority(m_hRefreshThread, 249);

    RETAILMSG(1, (L"[LCDGPE] Initialize OK -> waiting for GWES SetMode/Blt\r\n"));
    return TRUE;
}

VOID BrainGPE::AddDirtyRowsLocked(int yTop, int yBottom)
{
    if (yTop > yBottom)
    {
        int tmp = yTop;
        yTop = yBottom;
        yBottom = tmp;
    }
    if (yTop < 0)
    {
        yTop = 0;
    }
    if (yBottom > (int)PWSH1_LCD_HEIGHT)
    {
        yBottom = (int)PWSH1_LCD_HEIGHT;
    }
    if (yTop >= yBottom)
    {
        return;
    }
    if (yTop < m_dirtyYMin)
    {
        m_dirtyYMin = yTop;
    }
    if (yBottom > m_dirtyYMax)
    {
        m_dirtyYMax = yBottom;
    }
}

VOID BrainGPE::MarkDirty(VOID)
{
    if (InterlockedExchange(&m_dirty, 1) == 0 && m_hFlushEvent != NULL)
    {
        SetEvent(m_hFlushEvent);
    }
}

VOID BrainGPE::FlushFrameToLcd(VOID)
{
    int yMin, yMax;
    size_t rowOff = 0;
    size_t copyBytes = 0;

    if (m_poweredOff || IsLidClosed() || m_lcdifBase == NULL ||
        m_dmaBufVa == NULL || m_drawBuf == NULL)
    {
        if (m_poweredOff || IsLidClosed())
        {
            InterlockedExchange(&m_forceFullDirty, 1);
        }
        return;
    }

    EnterCriticalSection(&m_hwCs);
    if (m_poweredOff || IsLidClosed())
    {
        InterlockedExchange(&m_forceFullDirty, 1);
        LeaveCriticalSection(&m_hwCs);
        return;
    }

    if (!EnsureHardwareOwned())
    {
        LeaveCriticalSection(&m_hwCs);
        return;
    }

    /* Yield CPU while waiting for previous DMA frame to complete */
    if (!WaitRunIdleYielding(LCDIF_TIMEOUT_MS))
    {
        if (!m_poweredOff && !IsLidClosed())
        {
            if (m_timeoutLogCount < 8U || (m_timeoutLogCount & 0x3FU) == 0U)
            {
                RETAILMSG(1, (L"[LCDGPE] WARNING: LCDIF DMA RUN timeout (#%u)\r\n",
                              m_timeoutLogCount + 1U));
            }
            m_timeoutLogCount++;
            /* Re-arm dirty flag so unflushed rows are retried on the next wake */
            MarkDirty();
        }
        LeaveCriticalSection(&m_hwCs);
        return;
    }

    EnterCriticalSection(&m_cs);
    if (InterlockedExchange(&m_forceFullDirty, 0) != 0)
    {
        m_dirtyYMin = 0;
        m_dirtyYMax = (int)PWSH1_LCD_HEIGHT;
    }
    yMin = m_dirtyYMin;
    yMax = m_dirtyYMax;
    m_dirtyYMin = (int)PWSH1_LCD_HEIGHT;
    m_dirtyYMax = 0;

    if (yMin < yMax)
    {
        if (yMin < 0) yMin = 0;
        if (yMax > (int)PWSH1_LCD_HEIGHT) yMax = (int)PWSH1_LCD_HEIGHT;
        rowOff = (size_t)yMin * (size_t)PWSH1_LCD_WIDTH;
        copyBytes = (size_t)(yMax - yMin) * (size_t)PWSH1_LCD_STRIDE_BYTES;
        memcpy(m_dmaBufVa + rowOff, m_drawBuf + rowOff, copyBytes);
    }
    LeaveCriticalSection(&m_cs);

    if (copyBytes == 0)
    {
        LeaveCriticalSection(&m_hwCs);
        return;
    }

    /* Write back dirty cached DMA rows to LPDDR outside m_cs before kicking LCDIF */
    if (m_dmaBufCached)
    {
        CacheRangeFlush(m_dmaBufVa + rowOff, (DWORD)copyBytes, CACHE_SYNC_WRITEBACK);
    }

    /* Re-check power/lid state immediately before kicking hardware DMA */
    if (m_poweredOff || IsLidClosed())
    {
        InterlockedExchange(&m_forceFullDirty, 1);
        LeaveCriticalSection(&m_hwCs);
        return;
    }

    /* Program ILI9805 partial page window (0x2B PASET = yMin..yMax-1, 0x2C RAMWR)
     * so small/medium UI updates transfer only dirty rows instead of all 480 rows.
     * Always preserves CTRL1.RESET (bit 0) and 24 MHz PIX / 0x01010101 timing. */
    {
        UINT32 dirtyRows = (UINT32)(yMax - yMin);
        UINT32 rowPhys   = PWSH1_DISPLAY_FB_PA + ((UINT32)yMin * PWSH1_LCD_STRIDE_BYTES);
        UINT32 yEnd      = (UINT32)(yMax - 1);
        BOOL cmdOk       = TRUE;

        RegWr(m_lcdifBase, REG_LCDIF_CTRL_CLR, LCDIF_CTRL_MASTER | LCDIF_CTRL_DATA_SELECT);
        RegWr(m_lcdifBase, REG_LCDIF_CTRL1_CLR, LCDIF_CTRL1_BYTE_PACK_MASK);
        RegWr(m_lcdifBase, REG_LCDIF_CTRL1_SET, (0x3U << LCDIF_CTRL1_BYTE_PACK_SHIFT));

        cmdOk = cmdOk && LcdifWriteByte(0x2BU, FALSE);
        cmdOk = cmdOk && LcdifWriteByte((UINT8)(((UINT32)yMin >> 8) & 0xFFU), TRUE);
        cmdOk = cmdOk && LcdifWriteByte((UINT8)((UINT32)yMin & 0xFFU), TRUE);
        cmdOk = cmdOk && LcdifWriteByte((UINT8)((yEnd >> 8) & 0xFFU), TRUE);
        cmdOk = cmdOk && LcdifWriteByte((UINT8)(yEnd & 0xFFU), TRUE);
        cmdOk = cmdOk && LcdifWriteByte(0x2CU, FALSE);

        RegWr(m_lcdifBase, REG_LCDIF_CTRL1_CLR, LCDIF_CTRL1_BYTE_PACK_MASK);
        RegWr(m_lcdifBase, REG_LCDIF_CTRL1_SET, (0xFU << LCDIF_CTRL1_BYTE_PACK_SHIFT));
        RegWr(m_lcdifBase, REG_LCDIF_CTRL_SET, LCDIF_CTRL_MASTER | LCDIF_CTRL_DATA_SELECT);

        if (!cmdOk || m_poweredOff || IsLidClosed())
        {
            if (!cmdOk && !m_poweredOff && !IsLidClosed())
            {
                /* Restore lost dirty span and schedule retry */
                EnterCriticalSection(&m_cs);
                AddDirtyRowsLocked(yMin, yMax);
                LeaveCriticalSection(&m_cs);
                MarkDirty();
            }
            else
            {
                InterlockedExchange(&m_forceFullDirty, 1);
            }
            LeaveCriticalSection(&m_hwCs);
            return;
        }

        RegWr(m_lcdifBase, REG_LCDIF_CUR_BUF, rowPhys);
        RegWr(m_lcdifBase, REG_LCDIF_NEXT_BUF, rowPhys);
        RegWr(m_lcdifBase, REG_LCDIF_TRANSFER_COUNT,
              (dirtyRows << 16) | PWSH1_LCD_WIDTH);
        RegWr(m_lcdifBase, REG_LCDIF_CTRL_SET,
              LCDIF_CTRL_MASTER | LCDIF_CTRL_DATA_SELECT | LCDIF_CTRL_RUN);
    }

    LeaveCriticalSection(&m_hwCs);
}

DWORD WINAPI BrainGPE::RefreshThreadProc(LPVOID lpParam)
{
    BrainGPE *self = (BrainGPE *)lpParam;
    if (self != NULL)
    {
        self->RefreshLoop();
    }
    return 0;
}

VOID BrainGPE::RefreshLoop(VOID)
{
    HANDLE handles[3];
    DWORD handleCount = 2U;
    BOOL wasLidClosed = FALSE;

    handles[0] = m_hStopEvent;
    handles[1] = m_hFlushEvent;
    if (m_hLidWakeEvent != NULL)
    {
        handles[2] = m_hLidWakeEvent;
        handleCount = 3U;
    }

    for (;;)
    {
        DWORD waitRes = WaitForMultipleObjects(handleCount, handles, FALSE, REFRESH_WAKE_POLL_MS);
        BOOL lidClosed;

        if (waitRes == WAIT_OBJECT_0)
        {
            break;
        }
        if (waitRes == WAIT_FAILED)
        {
            Sleep(50);
            continue;
        }

        lidClosed = IsLidClosed();

        if (m_poweredOff || lidClosed)
        {
            if (lidClosed && !wasLidClosed)
            {
                wasLidClosed = TRUE;
                EnterCriticalSection(&m_hwCs);
                WaitForNotBusy();
                LeaveCriticalSection(&m_hwCs);
            }
            continue;
        }

        if (wasLidClosed)
        {
            wasLidClosed = FALSE;
            InterlockedExchange(&m_forceFullDirty, 1);
            InterlockedExchange(&m_dirty, 1);
        }

        if (InterlockedExchange(&m_dirty, 0) != 0)
        {
            /* Coalesce full window WM_PAINT bursts (12 ms) so widgets appear
             * cleanly in one frame instead of piece-by-piece mid-paint flushes. */
            Sleep(12);
            InterlockedExchange(&m_dirty, 0);
            FlushFrameToLcd();
        }
    }
}

/* Software cursor helpers (caller MUST hold m_cs) */
VOID BrainGPE::CursorEraseLocked(VOID)
{
    if (!m_cursorDrawn || m_drawBuf == NULL)
    {
        return;
    }
    int y, x;
    int dstW = m_cursorRect.right - m_cursorRect.left;
    int dstH = m_cursorRect.bottom - m_cursorRect.top;
    for (y = 0; y < dstH; y++)
    {
        UINT16 *dst = m_drawBuf + ((m_cursorRect.top + y) * (int)PWSH1_LCD_WIDTH) + m_cursorRect.left;
        const UINT16 *src = m_cursorSave + (y * MAX_CURSOR_DIM);
        for (x = 0; x < dstW; x++)
        {
            dst[x] = src[x];
        }
    }
    m_cursorDrawn = FALSE;
}

VOID BrainGPE::CursorDrawLocked(VOID)
{
    if (!m_cursorEnabled || m_cursorDrawn || m_drawBuf == NULL)
    {
        return;
    }
    if (m_cursorX < 0 || m_cursorY < 0 || m_cursorW <= 0 || m_cursorH <= 0)
    {
        return;
    }

    int left = m_cursorX - m_cursorHotX;
    int top  = m_cursorY - m_cursorHotY;
    int clipL = (left < 0) ? 0 : left;
    int clipT = (top < 0) ? 0 : top;
    int clipR = left + m_cursorW;
    int clipB = top + m_cursorH;
    if (clipR > (int)PWSH1_LCD_WIDTH)  clipR = (int)PWSH1_LCD_WIDTH;
    if (clipB > (int)PWSH1_LCD_HEIGHT) clipB = (int)PWSH1_LCD_HEIGHT;
    if (clipL >= clipR || clipT >= clipB)
    {
        return;
    }

    m_cursorRect.left   = clipL;
    m_cursorRect.top    = clipT;
    m_cursorRect.right  = clipR;
    m_cursorRect.bottom = clipB;

    int y, x;
    for (y = clipT; y < clipB; y++)
    {
        int cy = y - top;
        int sy = y - clipT;
        UINT16 *dst = m_drawBuf + (y * (int)PWSH1_LCD_WIDTH) + clipL;
        UINT16 *sav = m_cursorSave + (sy * MAX_CURSOR_DIM);
        for (x = clipL; x < clipR; x++)
        {
            int cx = x - left;
            int sx = x - clipL;
            UINT16 orig = dst[sx];
            sav[sx] = orig;
            dst[sx] = (UINT16)((orig & m_cursorAnd[cy * MAX_CURSOR_DIM + cx]) ^
                               m_cursorXor[cy * MAX_CURSOR_DIM + cx]);
        }
    }
    m_cursorDrawn = TRUE;
}

BOOL BrainGPE::RectIntersectsCursorLocked(const RECTL *prc) const
{
    if (!m_cursorDrawn)
    {
        return FALSE;
    }
    if (prc == NULL)
    {
        return TRUE;
    }
    int l = (prc->left <= prc->right) ? prc->left : prc->right;
    int r = (prc->left <= prc->right) ? prc->right : prc->left;
    int t = (prc->top <= prc->bottom) ? prc->top : prc->bottom;
    int b = (prc->top <= prc->bottom) ? prc->bottom : prc->top;
    return !(r <= m_cursorRect.left || l >= m_cursorRect.right ||
             b <= m_cursorRect.top  || t >= m_cursorRect.bottom);
}

SCODE BrainGPE::WrappedEmulatedBlt(GPEBltParms *pParms)
{
    BOOL hitPrimaryDst = (pParms->pDst == m_pPrimarySurface);
    BOOL hitPrimarySrc = (pParms->pSrc == m_pPrimarySurface);
    SCODE sc;

    if (!hitPrimaryDst && !hitPrimarySrc)
    {
        return EmulatedBlt(pParms);
    }

    EnterCriticalSection(&m_cs);
    BOOL hidCursor = FALSE;
    if (m_cursorDrawn)
    {
        BOOL hitDst = hitPrimaryDst && RectIntersectsCursorLocked(pParms->prclDst);
        BOOL hitSrc = hitPrimarySrc && RectIntersectsCursorLocked(pParms->prclSrc);
        if (hitDst || hitSrc)
        {
            CursorEraseLocked();
            hidCursor = TRUE;
        }
    }

    sc = EmulatedBlt(pParms);

    if (hidCursor)
    {
        CursorDrawLocked();
    }
    if (hitPrimaryDst)
    {
        if (pParms->prclDst != NULL)
        {
            AddDirtyRowsLocked(pParms->prclDst->top, pParms->prclDst->bottom);
        }
        else
        {
            AddDirtyRowsLocked(0, (int)PWSH1_LCD_HEIGHT);
        }
        if (hidCursor && m_cursorDrawn)
        {
            AddDirtyRowsLocked(m_cursorRect.top, m_cursorRect.bottom);
        }
    }
    LeaveCriticalSection(&m_cs);

    if (hitPrimaryDst)
    {
        if (!m_loggedFirstBlt)
        {
            m_loggedFirstBlt = TRUE;
            RETAILMSG(1, (L"[LCDGPE] First GWES primary Blt!\r\n"));
        }
        MarkDirty();
    }
    return sc;
}

SCODE BrainGPE::WrappedEmulatedLine(GPELineParms *pParms)
{
    SCODE sc;

    if (pParms->pDst != m_pPrimarySurface)
    {
        return EmulatedLine(pParms);
    }

    EnterCriticalSection(&m_cs);
    BOOL hidCursor = FALSE;
    if (m_cursorDrawn)
    {
        CursorEraseLocked();
        hidCursor = TRUE;
    }

    sc = EmulatedLine(pParms);

    if (hidCursor)
    {
        CursorDrawLocked();
    }
    {
        int dy;
        /* Octants 0, 3, 4, 7 are X-major (horizontal lines have dN == 0 -> ~4 rows) */
        if (pParms->iDir == 0 || pParms->iDir == 3 ||
            pParms->iDir == 4 || pParms->iDir == 7)
        {
            dy = (pParms->dM > 0)
                 ? (int)(((LONGLONG)pParms->cPels * (LONGLONG)pParms->dN) / (LONGLONG)pParms->dM) + 2
                 : 2;
        }
        else
        {
            dy = (int)pParms->cPels + 2;
        }
        AddDirtyRowsLocked(pParms->yStart - dy, pParms->yStart + dy);
    }
    LeaveCriticalSection(&m_cs);

    MarkDirty();
    return sc;
}

int BrainGPE::NumModes()
{
    return 1;
}

SCODE BrainGPE::GetModeInfo(GPEMode *pMode, int modeNo)
{
    if (pMode == NULL || modeNo != 0)
    {
        return E_INVALIDARG;
    }
    *pMode = m_modeInfo;
    return S_OK;
}

SCODE BrainGPE::SetMode(int modeId, HPALETTE *pPaletteHandle)
{
    RETAILMSG(1, (L"[LCDGPE] SetMode(modeId=%d)\r\n", modeId));
    if (modeId != 0)
    {
        return E_INVALIDARG;
    }

    m_pMode = &m_modeInfo;
    m_nScreenWidth = m_modeInfo.width;
    m_nScreenHeight = m_modeInfo.height;

    /* Recreate primary surface if previously torn down by GPE::DisablePrimary() */
    if (m_pPrimarySurface == NULL && m_drawBuf != NULL)
    {
        m_pPrimarySurface = new GPESurf((int)PWSH1_LCD_WIDTH,
                                        (int)PWSH1_LCD_HEIGHT,
                                        (void *)m_drawBuf,
                                        (int)PWSH1_LCD_STRIDE_BYTES,
                                        gpe16Bpp);
        if (m_pPrimarySurface == NULL)
        {
            return E_OUTOFMEMORY;
        }
    }

    if (pPaletteHandle != NULL)
    {
        *pPaletteHandle = EngCreatePalette(PAL_BITFIELDS, 0, NULL,
                                           s_rgb565Masks[0],
                                           s_rgb565Masks[1],
                                           s_rgb565Masks[2]);
        if (*pPaletteHandle == NULL)
        {
            RETAILMSG(1, (L"[LCDGPE] ERROR: EngCreatePalette failed\r\n"));
            return E_OUTOFMEMORY;
        }
    }

    EnterCriticalSection(&m_cs);
    CursorEraseLocked();
    if (m_drawBuf != NULL)
    {
        memset(m_drawBuf, 0, PWSH1_LCD_FRAME_BYTES);
    }
    AddDirtyRowsLocked(0, (int)PWSH1_LCD_HEIGHT);
    LeaveCriticalSection(&m_cs);

    RETAILMSG(1, (L"[LCDGPE] SetMode OK -> waiting for first GWES Blt\r\n"));
    return S_OK;
}

SCODE BrainGPE::AllocSurface(GPESurf **ppSurf, int width, int height,
                             EGPEFormat format, int surfaceFlags)
{
    if (ppSurf == NULL)
    {
        return E_INVALIDARG;
    }
    if ((surfaceFlags & GPE_REQUIRE_VIDEO_MEMORY) != 0)
    {
        *ppSurf = NULL;
        return E_OUTOFMEMORY;
    }

    *ppSurf = new GPESurf(width, height, format);
    if (*ppSurf == NULL || (*ppSurf)->Buffer() == NULL)
    {
        delete *ppSurf;
        *ppSurf = NULL;
        return E_OUTOFMEMORY;
    }
    return S_OK;
}

SCODE BrainGPE::BltPrepare(GPEBltParms *pBltParms)
{
    if (pBltParms->pDst == m_pPrimarySurface || pBltParms->pSrc == m_pPrimarySurface)
    {
        pBltParms->pBlt = (SCODE (GPE::*)(GPEBltParms *))(&BrainGPE::WrappedEmulatedBlt);
    }
    else
    {
        pBltParms->pBlt = &GPE::EmulatedBlt;
    }
    return S_OK;
}

SCODE BrainGPE::BltComplete(GPEBltParms *pBltParms)
{
    UNREFERENCED_PARAMETER(pBltParms);
    return S_OK;
}

SCODE BrainGPE::Line(GPELineParms *pLineParms, EGPEPhase phase)
{
    if (phase == gpeSingle || phase == gpePrepare)
    {
        if (pLineParms->pDst == m_pPrimarySurface)
        {
            pLineParms->pLine = (SCODE (GPE::*)(GPELineParms *))(&BrainGPE::WrappedEmulatedLine);
        }
        else
        {
            pLineParms->pLine = &GPE::EmulatedLine;
        }
    }
    return S_OK;
}

SCODE BrainGPE::SetPointerShape(GPESurf *pMask, GPESurf *pColorSurf,
                                int xHot, int yHot, int cx, int cy)
{
    if (pColorSurf != NULL)
    {
        return E_NOTIMPL;
    }
    if (pMask != NULL && (cx <= 0 || cy <= 0 || cx > MAX_CURSOR_DIM || cy > MAX_CURSOR_DIM))
    {
        return E_FAIL;
    }

    EnterCriticalSection(&m_cs);
    {
        BOOL hadCursor = m_cursorDrawn;
        RECTL oldRect = m_cursorRect;
        CursorEraseLocked();
        if (hadCursor)
        {
            AddDirtyRowsLocked(oldRect.top, oldRect.bottom);
        }
    }
    m_cursorEnabled = FALSE;

    if (pMask != NULL && pMask->Buffer() != NULL)
    {
        const UINT8 *maskBase = (const UINT8 *)pMask->Buffer();
        int stride = pMask->Stride();
        int row, col;

        m_cursorW = cx;
        m_cursorH = cy;
        m_cursorHotX = xHot;
        m_cursorHotY = yHot;

        for (row = 0; row < cy; row++)
        {
            const UINT8 *andRow = maskBase + (row * stride);
            const UINT8 *xorRow = maskBase + ((row + cy) * stride);
            for (col = 0; col < cx; col++)
            {
                UINT8 bit = (UINT8)(0x80U >> (col & 7));
                BOOL andBit = ((andRow[col >> 3] & bit) != 0U);
                BOOL xorBit = ((xorRow[col >> 3] & bit) != 0U);
                m_cursorAnd[row * MAX_CURSOR_DIM + col] = andBit ? 0xFFFFU : 0x0000U;
                m_cursorXor[row * MAX_CURSOR_DIM + col] = xorBit ? 0xFFFFU : 0x0000U;
            }
        }
        m_cursorEnabled = TRUE;
        CursorDrawLocked();
        if (m_cursorDrawn)
        {
            AddDirtyRowsLocked(m_cursorRect.top, m_cursorRect.bottom);
        }
    }
    LeaveCriticalSection(&m_cs);

    MarkDirty();
    return S_OK;
}

SCODE BrainGPE::MovePointer(int x, int y)
{
    EnterCriticalSection(&m_cs);
    {
        BOOL hadCursor = m_cursorDrawn;
        RECTL oldRect = m_cursorRect;
        CursorEraseLocked();
        if (hadCursor)
        {
            AddDirtyRowsLocked(oldRect.top, oldRect.bottom);
        }
    }
    m_cursorX = x;
    m_cursorY = y;
    if (x >= 0 && y >= 0)
    {
        CursorDrawLocked();
        if (m_cursorDrawn)
        {
            AddDirtyRowsLocked(m_cursorRect.top, m_cursorRect.bottom);
        }
    }
    LeaveCriticalSection(&m_cs);

    MarkDirty();
    return S_OK;
}

SCODE BrainGPE::SetPalette(const PALETTEENTRY *src,
                           unsigned short firstEntry,
                           unsigned short numEntries)
{
    UNREFERENCED_PARAMETER(src);
    UNREFERENCED_PARAMETER(firstEntry);
    UNREFERENCED_PARAMETER(numEntries);
    return S_OK;
}

int BrainGPE::InVBlank()
{
    return 0;
}

int BrainGPE::IsBusy()
{
    if (!m_hwReady || m_lcdifBase == NULL)
    {
        return 0;
    }
    return ((RegRd(m_lcdifBase, REG_LCDIF_CTRL) & LCDIF_CTRL_RUN) != 0U) ? 1 : 0;
}

void BrainGPE::WaitForNotBusy()
{
    if (m_hwReady && m_lcdifBase != NULL)
    {
        WaitMaskClearUs(m_lcdifBase, REG_LCDIF_CTRL, LCDIF_CTRL_RUN, LCDIF_TIMEOUT_US);
    }
}

VOID BrainGPE::PowerHandler(BOOL bOff)
{
    /* Called in non-preemptible kernel power context: NEVER call Win32 sync APIs */
    m_poweredOff = bOff;
    if (bOff)
    {
        WaitForNotBusy();
    }
    else
    {
        InterlockedExchange(&m_forceFullDirty, 1);
        InterlockedExchange(&m_dirty, 1);
    }
}

ULONG BrainGPE::GetGraphicsCaps()
{
    return 0;
}

ULONG BrainGPE::DrvEscape(SURFOBJ *pso, ULONG iEsc,
                          ULONG cjIn, PVOID pvIn,
                          ULONG cjOut, PVOID pvOut)
{
    if (iEsc == QUERYESCSUPPORT && cjIn >= sizeof(ULONG) && pvIn != NULL)
    {
        ULONG queryEsc = *(ULONG *)pvIn;
#ifdef DRVESC_GETSCREENROTATION
        if (queryEsc == DRVESC_GETSCREENROTATION)
        {
            return 1;
        }
#endif
#ifdef SETPOWERMANAGEMENT
        if (queryEsc == SETPOWERMANAGEMENT)
        {
            return 1;
        }
#endif
        return GPE::DrvEscape(pso, iEsc, cjIn, pvIn, cjOut, pvOut);
    }

#ifdef SETPOWERMANAGEMENT
    if (iEsc == SETPOWERMANAGEMENT)
    {
        PVIDEO_POWER_MANAGEMENT pVpm;
        if (pvIn == NULL || cjIn < sizeof(VIDEO_POWER_MANAGEMENT))
        {
            SetLastError(ERROR_INVALID_PARAMETER);
            return (ULONG)-1;
        }
        pVpm = (PVIDEO_POWER_MANAGEMENT)pvIn;
        if (pVpm->Length < sizeof(VIDEO_POWER_MANAGEMENT))
        {
            SetLastError(ERROR_INVALID_PARAMETER);
            return (ULONG)-1;
        }
        switch (pVpm->PowerState)
        {
        case VideoPowerOn:
            EnterCriticalSection(&m_hwCs);
            m_poweredOff = FALSE;
            LeaveCriticalSection(&m_hwCs);
            InterlockedExchange(&m_forceFullDirty, 1);
            MarkDirty();
            return 1;

        case VideoPowerStandBy:
        case VideoPowerSuspend:
        case VideoPowerOff:
            EnterCriticalSection(&m_hwCs);
            m_poweredOff = TRUE;
            WaitForNotBusy();
            LeaveCriticalSection(&m_hwCs);
            return 1;

        default:
            SetLastError(ERROR_INVALID_PARAMETER);
            return (ULONG)-1;
        }
    }
#endif

#ifdef DRVESC_GETSCREENROTATION
    if (iEsc == DRVESC_GETSCREENROTATION && cjOut >= sizeof(int) && pvOut != NULL)
    {
        *(int *)pvOut = DMDO_0;
        return DISP_CHANGE_SUCCESSFUL;
    }
#endif

    return GPE::DrvEscape(pso, iEsc, cjIn, pvIn, cjOut, pvOut);
}

/* --- Required CE 6.0 GPE Entry Points --- */

extern "C" BOOL APIENTRY DisplayInit(LPCTSTR pszInstance, DWORD monitors)
{
    UNREFERENCED_PARAMETER(pszInstance);
    UNREFERENCED_PARAMETER(monitors);

    if (s_pBrainGpe != NULL)
    {
        return TRUE;
    }

    s_pBrainGpe = new BrainGPE();
    if (s_pBrainGpe == NULL)
    {
        return FALSE;
    }

    if (!s_pBrainGpe->Initialize())
    {
        delete s_pBrainGpe;
        s_pBrainGpe = NULL;
        return FALSE;
    }
    return TRUE;
}

extern "C" BOOL APIENTRY DrvEnableDriver(
    ULONG version,
    ULONG cj,
    DRVENABLEDATA *pData,
    ENGCALLBACKS *pCallbacks)
{
    return GPEEnableDriver(version, cj, pData, pCallbacks);
}

extern "C" ULONG *APIENTRY DrvGetMasks(DHPDEV dhpdev)
{
    UNREFERENCED_PARAMETER(dhpdev);
    return s_rgb565Masks;
}

VOID RegisterDDHALAPI(VOID)
{
}

GPE *GetGPE()
{
    /* When GWES loads via HKLM\System\GDI\Drivers\Display, it calls DrvEnableDriver()
     * -> GetGPE() directly without invoking DisplayInit(). Instantiate lazily here. */
    if (s_pBrainGpe == NULL)
    {
        if (!DisplayInit(NULL, 1))
        {
            return NULL;
        }
    }
    return s_pBrainGpe;
}
