/*
 * MIT License - SHARP Brain CE 6.0 BSP (BRAINMX28)
 *
 * Early visual boot console for PW-SH1 (800x480 RGB565 over i.MX28 LCDIF
 * 16-bit 8080 System/MPU mode). Allows full OAL/Kernel/Bringup debugging on
 * real hardware without UART or JTAG wiring.
 *
 * Hardware safety invariants:
 *   - Uses i.MX28 APBH CH13 (LCDIF, SEMA @ +0x6F0, CHANNEL_CTRL @ +0x030 bit 29).
 *     NEVER touches APBH CH0 (SSP0 / internal eMMC).
 *   - Never toggles HW_LCDIF_CTRL1.RESET (preserves stock EBOOT panel init).
 *   - Never touches 1.8V LCD pad drive/voltage registers.
 *   - Snapshots EBOOT LCDIF/APBH13/PWM/CLKCTRL/PINCTRL state before any write.
 *   - Uses real-time microsecond timeouts (150 ms via HW_DIGCTL_MICROSECONDS).
 */

#pragma warning(push)
#pragma warning(disable: 4115 4201 4204 4214)
#include <windows.h>
#include <nkglobal.h>
#include <oal.h>
#pragma warning(pop)

#include "bsp.h"
#include "pwsh1_board.h"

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
#define LCDIF_CTRL_SHIFT_DIR        (1U << 26)
#define LCDIF_CTRL_SHIFT_NUM_MASK   (0x1FU << 21)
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

#define LCDIF_CTRL2_LINE_PAT_MASK   (0x00077000U)
#define LCDIF_VDCTRL3_VSYNC_ONLY    (1U << 28)
#define LCDIF_VDCTRL4_SYNC_SIG_ON   (1U << 18)

#define LCDIF_STAT_LFIFO_FULL       (1U << 29)

/* PW-SH1 ILI9805 MIPI DCS MADCTL (0x36): MV (transpose 480x800->800x480) | BGR */
#define PWSH1_MIPI_MADCTL_VAL       ((1U << 5) | (1U << 3))
#define PWSH1_MIPI_COLMOD_RGB565    0x55U

/* i.MX28 APBH DMA register offsets - CH13 = LCDIF (NEVER touch CH0 = SSP0 eMMC!) */
#define REG_APBH_CTRL0              0x000U
#define REG_APBH_CHANNEL_CTRL       0x030U
#define REG_APBH_CHANNEL_CTRL_SET   0x034U
#define REG_APBH_CH13_SEMA          0x6F0U
#define APBH_CTRL0_SFTRST           (1U << 31)
#define APBH_CTRL0_CLKGATE          (1U << 30)
#define APBH_CTRL0_CLKGATE_CH13     (1U << 13)
#define APBH_RESET_CH13_LCDIF       (1U << 29)

/* DIGCTL microsecond counter (24 MHz XTAL -> 1 MHz counter) */
#define REG_DIGCTL_CTRL             0x000U
#define REG_DIGCTL_CTRL_CLR         0x008U
#define REG_DIGCTL_MICROSECONDS     0x0C0U
#define DIGCTL_CTRL_XTAL24M_GATE    (1U << 30)

#define REG_PWM_CTRL                0x000U

#define REG_CLKCTRL_CPU             0x050U
#define REG_CLKCTRL_HBUS            0x060U
#define REG_CLKCTRL_EMI             0x0F0U
#define REG_CLKCTRL_DIS_LCDIF       0x120U  /* HW_CLKCTRL_DIS_LCDIF_ADDR (+0x120; +0x110 is SAIF1!) */
#define REG_CLKCTRL_FRAC0           0x1B0U
#define REG_CLKCTRL_FRAC1           0x1C0U
#define REG_CLKCTRL_CLKSEQ          0x1D0U
#define CLKCTRL_DIS_LCDIF_CLKGATE   (1U << 31)

#define REG_PINCTRL_DRIVE14         0x3E0U
#define REG_PINCTRL_DRIVE15         0x3F0U

/* Console geometry: 8x16 glyphs (8x8 vertically doubled) on 800x480 => 100 cols x 30 rows */
#define CON_CHAR_W                  8U
#define CON_CHAR_H                  16U
#define CON_COLS                    (PWSH1_LCD_WIDTH / CON_CHAR_W)
#define CON_ROWS                    (PWSH1_LCD_HEIGHT / CON_CHAR_H)
#define CON_FIRST_LOG_ROW           1U

/* RGB565 colors */
#define COL_BG                      0x0000U  /* Black */
#define COL_FG                      0xE71CU  /* Light gray/white */
#define COL_HDR_BG                  0x0192U  /* Deep navy */
#define COL_HDR_FG                  0x07FFU  /* Bright cyan */
#define COL_ACCENT                  0x07E0U  /* Green */

#define LCDIF_TIMEOUT_US            150000U  /* 150 ms real-time bound */
#define LCDIF_FALLBACK_ITERS        5000000U

static volatile UINT8 *s_lcdifBase = NULL;
static volatile UINT8 *s_digctlBase = NULL;
static volatile UINT16 *s_fb = NULL;
static BOOL s_active = FALSE;
static volatile LONG s_inConsole = 0;
static UINT32 s_col = 0;
static UINT32 s_row = CON_FIRST_LOG_ROW;

/* Clean-room 8x8 ASCII bitmap font (0x20..0x7E, MSB = leftmost pixel) */
static const UINT8 s_font8x8[95][8] = {
    {0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00}, /* ' ' */
    {0x18,0x18,0x18,0x18,0x18,0x00,0x18,0x00}, /* '!' */
    {0x6C,0x6C,0x24,0x00,0x00,0x00,0x00,0x00}, /* '"' */
    {0x24,0x7E,0x24,0x24,0x7E,0x24,0x00,0x00}, /* '#' */
    {0x18,0x3E,0x60,0x3C,0x06,0x7C,0x18,0x00}, /* '$' */
    {0x62,0x64,0x08,0x10,0x26,0x46,0x00,0x00}, /* '%' */
    {0x38,0x44,0x38,0x52,0x4C,0x4C,0x36,0x00}, /* '&' */
    {0x18,0x18,0x10,0x00,0x00,0x00,0x00,0x00}, /* ''' */
    {0x0C,0x18,0x30,0x30,0x30,0x18,0x0C,0x00}, /* '(' */
    {0x30,0x18,0x0C,0x0C,0x0C,0x18,0x30,0x00}, /* ')' */
    {0x00,0x24,0x18,0x7E,0x18,0x24,0x00,0x00}, /* '*' */
    {0x00,0x18,0x18,0x7E,0x18,0x18,0x00,0x00}, /* '+' */
    {0x00,0x00,0x00,0x00,0x00,0x18,0x18,0x30}, /* ',' */
    {0x00,0x00,0x00,0x7E,0x00,0x00,0x00,0x00}, /* '-' */
    {0x00,0x00,0x00,0x00,0x00,0x18,0x18,0x00}, /* '.' */
    {0x02,0x04,0x08,0x10,0x20,0x40,0x00,0x00}, /* '/' */
    {0x3C,0x66,0x6E,0x76,0x66,0x66,0x3C,0x00}, /* '0' */
    {0x18,0x38,0x18,0x18,0x18,0x18,0x7E,0x00}, /* '1' */
    {0x3C,0x66,0x06,0x1C,0x30,0x60,0x7E,0x00}, /* '2' */
    {0x3C,0x66,0x06,0x1C,0x06,0x66,0x3C,0x00}, /* '3' */
    {0x0C,0x1C,0x3C,0x6C,0x7E,0x0C,0x0C,0x00}, /* '4' */
    {0x7E,0x60,0x7C,0x06,0x06,0x66,0x3C,0x00}, /* '5' */
    {0x3C,0x60,0x7C,0x66,0x66,0x66,0x3C,0x00}, /* '6' */
    {0x7E,0x06,0x0C,0x18,0x30,0x30,0x30,0x00}, /* '7' */
    {0x3C,0x66,0x66,0x3C,0x66,0x66,0x3C,0x00}, /* '8' */
    {0x3C,0x66,0x66,0x3E,0x06,0x0C,0x38,0x00}, /* '9' */
    {0x00,0x18,0x18,0x00,0x18,0x18,0x00,0x00}, /* ':' */
    {0x00,0x18,0x18,0x00,0x18,0x18,0x30,0x00}, /* ';' */
    {0x0C,0x18,0x30,0x60,0x30,0x18,0x0C,0x00}, /* '<' */
    {0x00,0x00,0x7E,0x00,0x7E,0x00,0x00,0x00}, /* '=' */
    {0x30,0x18,0x0C,0x06,0x0C,0x18,0x30,0x00}, /* '>' */
    {0x3C,0x66,0x0C,0x18,0x18,0x00,0x18,0x00}, /* '?' */
    {0x3C,0x66,0x6E,0x6A,0x6E,0x60,0x3C,0x00}, /* '@' */
    {0x18,0x3C,0x66,0x7E,0x66,0x66,0x66,0x00}, /* 'A' */
    {0x7C,0x66,0x66,0x7C,0x66,0x66,0x7C,0x00}, /* 'B' */
    {0x3C,0x66,0x60,0x60,0x60,0x66,0x3C,0x00}, /* 'C' */
    {0x78,0x6C,0x66,0x66,0x66,0x6C,0x78,0x00}, /* 'D' */
    {0x7E,0x60,0x60,0x78,0x60,0x60,0x7E,0x00}, /* 'E' */
    {0x7E,0x60,0x60,0x78,0x60,0x60,0x60,0x00}, /* 'F' */
    {0x3C,0x66,0x60,0x6E,0x66,0x66,0x3E,0x00}, /* 'G' */
    {0x66,0x66,0x66,0x7E,0x66,0x66,0x66,0x00}, /* 'H' */
    {0x3C,0x18,0x18,0x18,0x18,0x18,0x3C,0x00}, /* 'I' */
    {0x1E,0x0C,0x0C,0x0C,0x6C,0x6C,0x38,0x00}, /* 'J' */
    {0x66,0x6C,0x78,0x70,0x78,0x6C,0x66,0x00}, /* 'K' */
    {0x60,0x60,0x60,0x60,0x60,0x60,0x7E,0x00}, /* 'L' */
    {0x63,0x77,0x7F,0x6B,0x63,0x63,0x63,0x00}, /* 'M' */
    {0x66,0x76,0x7E,0x7E,0x6E,0x66,0x66,0x00}, /* 'N' */
    {0x3C,0x66,0x66,0x66,0x66,0x66,0x3C,0x00}, /* 'O' */
    {0x7C,0x66,0x66,0x7C,0x60,0x60,0x60,0x00}, /* 'P' */
    {0x3C,0x66,0x66,0x66,0x6A,0x6C,0x36,0x00}, /* 'Q' */
    {0x7C,0x66,0x66,0x7C,0x6C,0x66,0x66,0x00}, /* 'R' */
    {0x3C,0x66,0x60,0x3C,0x06,0x66,0x3C,0x00}, /* 'S' */
    {0x7E,0x18,0x18,0x18,0x18,0x18,0x18,0x00}, /* 'T' */
    {0x66,0x66,0x66,0x66,0x66,0x66,0x3C,0x00}, /* 'U' */
    {0x66,0x66,0x66,0x66,0x66,0x3C,0x18,0x00}, /* 'V' */
    {0x63,0x63,0x63,0x6B,0x7F,0x77,0x63,0x00}, /* 'W' */
    {0x66,0x66,0x3C,0x18,0x3C,0x66,0x66,0x00}, /* 'X' */
    {0x66,0x66,0x66,0x3C,0x18,0x18,0x18,0x00}, /* 'Y' */
    {0x7E,0x06,0x0C,0x18,0x30,0x60,0x7E,0x00}, /* 'Z' */
    {0x3C,0x30,0x30,0x30,0x30,0x30,0x3C,0x00}, /* '[' */
    {0x40,0x20,0x10,0x08,0x04,0x02,0x00,0x00}, /* '\' */
    {0x3C,0x0C,0x0C,0x0C,0x0C,0x0C,0x3C,0x00}, /* ']' */
    {0x18,0x3C,0x66,0x00,0x00,0x00,0x00,0x00}, /* '^' */
    {0x00,0x00,0x00,0x00,0x00,0x00,0x7E,0x00}, /* '_' */
    {0x30,0x18,0x0C,0x00,0x00,0x00,0x00,0x00}, /* '`' */
    {0x00,0x00,0x3C,0x06,0x3E,0x66,0x3E,0x00}, /* 'a' */
    {0x60,0x60,0x7C,0x66,0x66,0x66,0x7C,0x00}, /* 'b' */
    {0x00,0x00,0x3C,0x60,0x60,0x60,0x3C,0x00}, /* 'c' */
    {0x06,0x06,0x3E,0x66,0x66,0x66,0x3E,0x00}, /* 'd' */
    {0x00,0x00,0x3C,0x66,0x7E,0x60,0x3C,0x00}, /* 'e' */
    {0x1C,0x30,0x7C,0x30,0x30,0x30,0x30,0x00}, /* 'f' */
    {0x00,0x00,0x3E,0x66,0x66,0x3E,0x06,0x3C}, /* 'g' */
    {0x60,0x60,0x7C,0x66,0x66,0x66,0x66,0x00}, /* 'h' */
    {0x18,0x00,0x38,0x18,0x18,0x18,0x3C,0x00}, /* 'i' */
    {0x0C,0x00,0x1C,0x0C,0x0C,0x6C,0x38,0x00}, /* 'j' */
    {0x60,0x60,0x66,0x6C,0x78,0x6C,0x66,0x00}, /* 'k' */
    {0x38,0x18,0x18,0x18,0x18,0x18,0x3C,0x00}, /* 'l' */
    {0x00,0x00,0x66,0x7F,0x6B,0x63,0x63,0x00}, /* 'm' */
    {0x00,0x00,0x7C,0x66,0x66,0x66,0x66,0x00}, /* 'n' */
    {0x00,0x00,0x3C,0x66,0x66,0x66,0x3C,0x00}, /* 'o' */
    {0x00,0x00,0x7C,0x66,0x66,0x7C,0x60,0x60}, /* 'p' */
    {0x00,0x00,0x3E,0x66,0x66,0x3E,0x06,0x06}, /* 'q' */
    {0x00,0x00,0x7C,0x66,0x60,0x60,0x60,0x00}, /* 'r' */
    {0x00,0x00,0x3E,0x60,0x3C,0x06,0x7C,0x00}, /* 's' */
    {0x30,0x30,0x7C,0x30,0x30,0x30,0x1C,0x00}, /* 't' */
    {0x00,0x00,0x66,0x66,0x66,0x66,0x3E,0x00}, /* 'u' */
    {0x00,0x00,0x66,0x66,0x66,0x3C,0x18,0x00}, /* 'v' */
    {0x00,0x00,0x63,0x63,0x6B,0x7F,0x36,0x00}, /* 'w' */
    {0x00,0x00,0x66,0x3C,0x18,0x3C,0x66,0x00}, /* 'x' */
    {0x00,0x00,0x66,0x66,0x66,0x3E,0x06,0x3C}, /* 'y' */
    {0x00,0x00,0x7E,0x0C,0x18,0x30,0x7E,0x00}, /* 'z' */
    {0x0E,0x18,0x18,0x70,0x18,0x18,0x0E,0x00}, /* '{' */
    {0x18,0x18,0x18,0x18,0x18,0x18,0x18,0x00}, /* '|' */
    {0x70,0x18,0x18,0x0E,0x18,0x18,0x70,0x00}, /* '}' */
    {0x32,0x4C,0x00,0x00,0x00,0x00,0x00,0x00}  /* '~' */
};

static __inline UINT32 RegRd(volatile UINT8 *base, UINT32 off)
{
    return *(volatile UINT32 *)(base + off);
}

static __inline VOID RegWr(volatile UINT8 *base, UINT32 off, UINT32 val)
{
    *(volatile UINT32 *)(base + off) = val;
}

static BOOL SafeInterruptsEnable(BOOL enable)
{
    if (g_pNKGlobal != NULL && g_pNKGlobal->pfnINT_ENABLE != NULL)
    {
        return g_pNKGlobal->pfnINT_ENABLE(enable);
    }
    return FALSE;
}

static BOOL WaitMaskClearUs(volatile UINT8 *base, UINT32 off, UINT32 mask, UINT32 timeoutUs)
{
    UINT32 startUs = 0U;
    UINT32 iters = 0U;
    BOOL useUs = FALSE;

    if (s_digctlBase != NULL)
    {
        startUs = RegRd(s_digctlBase, REG_DIGCTL_MICROSECONDS);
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
            UINT32 elapsed = RegRd(s_digctlBase, REG_DIGCTL_MICROSECONDS) - startUs;
            if (elapsed >= timeoutUs)
            {
                return ((RegRd(base, off) & mask) == 0U) ? TRUE : FALSE;
            }
        }
    }
    return ((RegRd(base, off) & mask) == 0U) ? TRUE : FALSE;
}

static BOOL LcdifWriteByte(UINT8 payload, BOOL isData)
{
    if (!WaitMaskClearUs(s_lcdifBase, REG_LCDIF_CTRL, LCDIF_CTRL_RUN, LCDIF_TIMEOUT_US))
    {
        return FALSE;
    }

    RegWr(s_lcdifBase, REG_LCDIF_TRANSFER_COUNT, (1U << 16) | 1U);
    RegWr(s_lcdifBase, REG_LCDIF_CTRL_CLR, LCDIF_CTRL_DATA_SELECT | LCDIF_CTRL_RUN);
    if (isData)
    {
        RegWr(s_lcdifBase, REG_LCDIF_CTRL_SET, LCDIF_CTRL_DATA_SELECT);
    }
    RegWr(s_lcdifBase, REG_LCDIF_CTRL_SET, LCDIF_CTRL_RUN);

    if (!WaitMaskClearUs(s_lcdifBase, REG_LCDIF_STAT, LCDIF_STAT_LFIFO_FULL, LCDIF_TIMEOUT_US))
    {
        return FALSE;
    }
    RegWr(s_lcdifBase, REG_LCDIF_DATA, (UINT32)payload);

    return WaitMaskClearUs(s_lcdifBase, REG_LCDIF_CTRL, LCDIF_CTRL_RUN, LCDIF_TIMEOUT_US);
}

static VOID FbFillRect(UINT32 x, UINT32 y, UINT32 w, UINT32 h, UINT16 color)
{
    UINT32 yy, xx;
    if (s_fb == NULL)
    {
        return;
    }
    for (yy = y; yy < (y + h) && yy < PWSH1_LCD_HEIGHT; yy++)
    {
        volatile UINT16 *rowPtr = s_fb + (yy * PWSH1_LCD_WIDTH) + x;
        for (xx = 0; xx < w && (x + xx) < PWSH1_LCD_WIDTH; xx++)
        {
            rowPtr[xx] = color;
        }
    }
}

static VOID FbDrawCharAt(UINT32 col, UINT32 row, UINT8 ch, UINT16 fg, UINT16 bg)
{
    UINT32 idx;
    UINT32 gy, gx;
    UINT32 baseX, baseY;
    UINT8 bits;

    if (s_fb == NULL || col >= CON_COLS || row >= CON_ROWS)
    {
        return;
    }
    if (ch < 0x20U || ch > 0x7EU)
    {
        ch = (UINT8)'?';
    }
    idx = (UINT32)(ch - 0x20U);
    baseX = col * CON_CHAR_W;
    baseY = row * CON_CHAR_H;

    for (gy = 0; gy < 8U; gy++)
    {
        volatile UINT16 *line0 = s_fb + ((baseY + gy * 2U) * PWSH1_LCD_WIDTH) + baseX;
        volatile UINT16 *line1 = line0 + PWSH1_LCD_WIDTH;
        bits = s_font8x8[idx][gy];
        for (gx = 0; gx < 8U; gx++)
        {
            UINT16 px = ((bits & (0x80U >> gx)) != 0U) ? fg : bg;
            line0[gx] = px;
            line1[gx] = px;
        }
    }
}

static VOID FbDrawBanner(const char *text)
{
    UINT32 col = 1;
    FbFillRect(0, 0, PWSH1_LCD_WIDTH, CON_CHAR_H, COL_HDR_BG);
    FbFillRect(0, CON_CHAR_H - 1U, PWSH1_LCD_WIDTH, 1U, COL_ACCENT);
    while (*text != '\0' && col < (CON_COLS - 1U))
    {
        FbDrawCharAt(col, 0, (UINT8)(*text), COL_HDR_FG, COL_HDR_BG);
        col++;
        text++;
    }
}

static VOID FbScrollUp(VOID)
{
    UINT32 srcOff = (CON_FIRST_LOG_ROW + 1U) * CON_CHAR_H * PWSH1_LCD_WIDTH;
    UINT32 dstOff = CON_FIRST_LOG_ROW * CON_CHAR_H * PWSH1_LCD_WIDTH;
    UINT32 copyWords = ((CON_ROWS - CON_FIRST_LOG_ROW - 1U) * CON_CHAR_H * PWSH1_LCD_WIDTH) / 2U;
    volatile UINT32 *dst32 = (volatile UINT32 *)(s_fb + dstOff);
    volatile UINT32 *src32 = (volatile UINT32 *)(s_fb + srcOff);
    UINT32 i;

    for (i = 0; i < copyWords; i++)
    {
        dst32[i] = src32[i];
    }
    FbFillRect(0, (CON_ROWS - 1U) * CON_CHAR_H, PWSH1_LCD_WIDTH, CON_CHAR_H, COL_BG);
}

static VOID FlushInternal(VOID)
{
    if (!s_active || s_lcdifBase == NULL)
    {
        return;
    }

    if (!WaitMaskClearUs(s_lcdifBase, REG_LCDIF_CTRL, LCDIF_CTRL_RUN, LCDIF_TIMEOUT_US))
    {
        return;
    }

    RegWr(s_lcdifBase, REG_LCDIF_CUR_BUF, PWSH1_DISPLAY_FB_PA);
    RegWr(s_lcdifBase, REG_LCDIF_NEXT_BUF, PWSH1_DISPLAY_FB_PA);
    RegWr(s_lcdifBase, REG_LCDIF_TRANSFER_COUNT,
          (PWSH1_LCD_HEIGHT << 16) | PWSH1_LCD_WIDTH);
    RegWr(s_lcdifBase, REG_LCDIF_CTRL_SET,
          LCDIF_CTRL_MASTER | LCDIF_CTRL_DATA_SELECT | LCDIF_CTRL_RUN);
}

VOID BrainEarlyLcdFlush(VOID)
{
    BOOL prevIrq = SafeInterruptsEnable(FALSE);
    if (s_inConsole == 0)
    {
        s_inConsole = 1;
        FlushInternal();
        s_inConsole = 0;
    }
    SafeInterruptsEnable(prevIrq);
}

VOID BrainEarlyLcdInit(VOID)
{
    volatile BRAIN_BOOT_STATE *st;
    volatile UINT8 *apbhBase;
    volatile UINT8 *pwmBase;
    volatile UINT8 *clkBase;
    volatile UINT8 *pinctrlBase;
    UINT32 ctrl, apbhCtrl0, disClk;
    BOOL cmdOk = TRUE;

    s_lcdifBase  = (volatile UINT8 *)OALPAtoVA(CSP_BASE_REG_PA_LCDIF, FALSE);
    s_digctlBase = (volatile UINT8 *)OALPAtoVA(CSP_BASE_REG_PA_DIGCTL, FALSE);
    apbhBase     = (volatile UINT8 *)OALPAtoVA(CSP_BASE_REG_PA_APBH, FALSE);
    pwmBase      = (volatile UINT8 *)OALPAtoVA(CSP_BASE_REG_PA_PWM, FALSE);
    clkBase      = (volatile UINT8 *)OALPAtoVA(CSP_BASE_REG_PA_CLKCTRL, FALSE);
    pinctrlBase  = (volatile UINT8 *)OALPAtoVA(CSP_BASE_REG_PA_PINCTRL, FALSE);
    s_fb         = (volatile UINT16 *)OALPAtoVA(PWSH1_DISPLAY_FB_PA, FALSE);
    st           = (volatile BRAIN_BOOT_STATE *)OALPAtoVA(PWSH1_BOOT_STATE_PA, FALSE);

    if (s_digctlBase != NULL)
    {
        /* Ensure 1 MHz microsecond counter is running for real-time timeouts */
        RegWr(s_digctlBase, REG_DIGCTL_CTRL_CLR, DIGCTL_CTRL_XTAL24M_GATE);
    }

    if (s_lcdifBase == NULL || s_fb == NULL)
    {
        return;
    }

    /* Record full EBOOT hardware state BEFORE touching any LCDIF/APBH13 register */
    if (st != NULL)
    {
        st->ebootLcdifCtrl    = RegRd(s_lcdifBase, REG_LCDIF_CTRL);
        st->ebootLcdifCtrl1   = RegRd(s_lcdifBase, REG_LCDIF_CTRL1);
        st->ebootLcdifCurBuf  = RegRd(s_lcdifBase, REG_LCDIF_CUR_BUF);
        st->ebootLcdifXferCnt = RegRd(s_lcdifBase, REG_LCDIF_TRANSFER_COUNT);
        st->ebootLcdifTiming  = RegRd(s_lcdifBase, REG_LCDIF_TIMING);
        st->ebootApbhLcdifSema = 0U;
        if (apbhBase != NULL)
        {
            apbhCtrl0 = RegRd(apbhBase, REG_APBH_CTRL0);
            if ((apbhCtrl0 & (APBH_CTRL0_SFTRST | APBH_CTRL0_CLKGATE)) == 0U)
            {
                st->ebootApbhLcdifSema = RegRd(apbhBase, REG_APBH_CH13_SEMA);
            }
        }
        st->ebootPwmCtrl      = (pwmBase != NULL) ? RegRd(pwmBase, REG_PWM_CTRL) : 0U;
        if (clkBase != NULL)
        {
            st->ebootClkCpu   = RegRd(clkBase, REG_CLKCTRL_CPU);
            st->ebootClkHbus  = RegRd(clkBase, REG_CLKCTRL_HBUS);
            st->ebootClkEmi   = RegRd(clkBase, REG_CLKCTRL_EMI);
            st->ebootClkFrac0 = RegRd(clkBase, REG_CLKCTRL_FRAC0);
            st->ebootClkFrac1 = RegRd(clkBase, REG_CLKCTRL_FRAC1);
            st->ebootClkSeq   = RegRd(clkBase, REG_CLKCTRL_CLKSEQ);
        }
        if (pinctrlBase != NULL)
        {
            st->ebootPinctrlDrive14 = RegRd(pinctrlBase, REG_PINCTRL_DRIVE14);
            st->ebootPinctrlDrive15 = RegRd(pinctrlBase, REG_PINCTRL_DRIVE15);
        }
        st->earlyLcdActive = 0U;
    }

    /* Bail safely if LCDIF pixel clock or block is gated/reset */
    if (clkBase != NULL)
    {
        disClk = RegRd(clkBase, REG_CLKCTRL_DIS_LCDIF);
        if ((disClk & CLKCTRL_DIS_LCDIF_CLKGATE) != 0U)
        {
            s_active = FALSE;
            return;
        }
    }
    ctrl = RegRd(s_lcdifBase, REG_LCDIF_CTRL);
    if ((ctrl & (LCDIF_CTRL_SFTRST | LCDIF_CTRL_CLKGATE)) != 0U)
    {
        s_active = FALSE;
        return;
    }

    /* If EBOOT left an APBH CH13 (LCDIF) circular DMA chain active, reset CH13 ONLY.
     * NEVER touch APBH CH0 (SSP0 / internal eMMC)! */
    if (apbhBase != NULL)
    {
        apbhCtrl0 = RegRd(apbhBase, REG_APBH_CTRL0);
        if ((apbhCtrl0 & (APBH_CTRL0_SFTRST | APBH_CTRL0_CLKGATE | APBH_CTRL0_CLKGATE_CH13)) == 0U)
        {
            if ((RegRd(apbhBase, REG_APBH_CH13_SEMA) & 0x00FF0000U) != 0U)
            {
                RegWr(apbhBase, REG_APBH_CHANNEL_CTRL_SET, APBH_RESET_CH13_LCDIF);
                WaitMaskClearUs(apbhBase, REG_APBH_CHANNEL_CTRL, APBH_RESET_CH13_LCDIF, LCDIF_TIMEOUT_US);
            }
        }
    }

    /* Clear continuous/VSYNC wait flags BEFORE polling RUN==0 so in-flight frame terminates.
     * VDCTRL3 (+0xA0) and VDCTRL4 (+0xB0) have no hardware SCT registers -> use software RMW. */
    RegWr(s_lcdifBase, REG_LCDIF_VDCTRL3,
          RegRd(s_lcdifBase, REG_LCDIF_VDCTRL3) & ~LCDIF_VDCTRL3_VSYNC_ONLY);
    RegWr(s_lcdifBase, REG_LCDIF_VDCTRL4,
          RegRd(s_lcdifBase, REG_LCDIF_VDCTRL4) & ~LCDIF_VDCTRL4_SYNC_SIG_ON);
    RegWr(s_lcdifBase, REG_LCDIF_CTRL_CLR,
          LCDIF_CTRL_BYPASS_COUNT | LCDIF_CTRL_WAIT_VSYNC_EDGE | LCDIF_CTRL_VSYNC_MODE);

    if (!WaitMaskClearUs(s_lcdifBase, REG_LCDIF_CTRL, LCDIF_CTRL_RUN, LCDIF_TIMEOUT_US))
    {
        s_active = FALSE;
        return;
    }

    /* Clear LCDIF FIFO and non-8080 CTRL1/CTRL2 bits safely (NEVER touch CTRL1.RESET bit 0!) */
    RegWr(s_lcdifBase, REG_LCDIF_CTRL1_CLR,
          LCDIF_CTRL1_MODE86 | LCDIF_CTRL1_BUSY_ENABLE |
          LCDIF_CTRL1_INTERLACE_MASK | LCDIF_CTRL1_COMBINE_WR_STRB);
    RegWr(s_lcdifBase, REG_LCDIF_CTRL2_CLR, LCDIF_CTRL2_LINE_PAT_MASK);
    RegWr(s_lcdifBase, REG_LCDIF_CTRL1_SET, LCDIF_CTRL1_FIFO_CLEAR);
    RegWr(s_lcdifBase, REG_LCDIF_CTRL1_CLR, LCDIF_CTRL1_FIFO_CLEAR);

    /* Ensure clean 16-bit RGB565 8080 System/MPU mode (clear residual EBOOT mode/swizzle bits) */
    RegWr(s_lcdifBase, REG_LCDIF_CTRL_CLR,
          LCDIF_CTRL_MASTER | LCDIF_CTRL_DOTCLK_MODE | LCDIF_CTRL_BYPASS_COUNT |
          LCDIF_CTRL_VSYNC_MODE | LCDIF_CTRL_WAIT_VSYNC_EDGE | LCDIF_CTRL_DVI_MODE |
          LCDIF_CTRL_READ_WRITEB | LCDIF_CTRL_YCBCR422_IN | LCDIF_CTRL_RGB_TO_YCBCR |
          LCDIF_CTRL_PXP_HANDSHAKE | LCDIF_CTRL_DATA_FORMAT_16 | LCDIF_CTRL_DATA_FORMAT_18 |
          LCDIF_CTRL_DATA_FORMAT_24 | LCDIF_CTRL_WORD_LEN_MASK | LCDIF_CTRL_BUS_WIDTH_MASK |
          LCDIF_CTRL_CSC_SWIZ_MASK | LCDIF_CTRL_IN_SWIZ_MASK |
          LCDIF_CTRL_SHIFT_NUM_MASK | LCDIF_CTRL_SHIFT_DIR);

    if (RegRd(s_lcdifBase, REG_LCDIF_TIMING) == 0U)
    {
        RegWr(s_lcdifBase, REG_LCDIF_TIMING, 0x01010101U);
    }

    /* Temporarily set byte packing = 0x3 for 8-bit MIPI DCS command transfers */
    RegWr(s_lcdifBase, REG_LCDIF_CTRL1_CLR, LCDIF_CTRL1_BYTE_PACK_MASK);
    RegWr(s_lcdifBase, REG_LCDIF_CTRL1_SET, (0x3U << LCDIF_CTRL1_BYTE_PACK_SHIFT));

    /* Enforce 16-bit RGB565 pixel format (0x3A=0x55) and landscape transposed scan
     * (0x36=0x28: MV|BGR). Stock EBOOT may leave the 480x800 native panel in portrait
     * (MV=0), which causes 800x480 writes to wrap onto only the left 480px half. */
    cmdOk = cmdOk && LcdifWriteByte(0x3AU, FALSE);
    cmdOk = cmdOk && LcdifWriteByte(PWSH1_MIPI_COLMOD_RGB565, TRUE);

    cmdOk = cmdOk && LcdifWriteByte(0x36U, FALSE);
    cmdOk = cmdOk && LcdifWriteByte(PWSH1_MIPI_MADCTL_VAL, TRUE);

    /* Standard MIPI DCS CASET (0x2A: 0..799), PASET (0x2B: 0..479), RAMWR (0x2C) */
    cmdOk = cmdOk && LcdifWriteByte(0x2AU, FALSE);
    cmdOk = cmdOk && LcdifWriteByte(0x00U, TRUE);
    cmdOk = cmdOk && LcdifWriteByte(0x00U, TRUE);
    cmdOk = cmdOk && LcdifWriteByte((UINT8)(((PWSH1_LCD_WIDTH - 1U) >> 8) & 0xFFU), TRUE);
    cmdOk = cmdOk && LcdifWriteByte((UINT8)((PWSH1_LCD_WIDTH - 1U) & 0xFFU), TRUE);

    cmdOk = cmdOk && LcdifWriteByte(0x2BU, FALSE);
    cmdOk = cmdOk && LcdifWriteByte(0x00U, TRUE);
    cmdOk = cmdOk && LcdifWriteByte(0x00U, TRUE);
    cmdOk = cmdOk && LcdifWriteByte((UINT8)(((PWSH1_LCD_HEIGHT - 1U) >> 8) & 0xFFU), TRUE);
    cmdOk = cmdOk && LcdifWriteByte((UINT8)((PWSH1_LCD_HEIGHT - 1U) & 0xFFU), TRUE);

    cmdOk = cmdOk && LcdifWriteByte(0x2CU, FALSE);

    /* Restore 16-bit RGB565 packing (0xF) and enable LCDIF master + data select */
    RegWr(s_lcdifBase, REG_LCDIF_CTRL1_CLR, LCDIF_CTRL1_BYTE_PACK_MASK);
    RegWr(s_lcdifBase, REG_LCDIF_CTRL1_SET, (0xFU << LCDIF_CTRL1_BYTE_PACK_SHIFT));
    RegWr(s_lcdifBase, REG_LCDIF_CTRL_SET, LCDIF_CTRL_MASTER | LCDIF_CTRL_DATA_SELECT);

    if (!cmdOk)
    {
        s_active = FALSE;
        return;
    }

    /* Clear framebuffer and draw status banner */
    FbFillRect(0, 0, PWSH1_LCD_WIDTH, PWSH1_LCD_HEIGHT, COL_BG);
    FbDrawBanner("BRAINMX28 Windows Embedded CE 6.0 Bringup Console [PW-SH1 800x480 RGB565]");

    s_col = 0;
    s_row = CON_FIRST_LOG_ROW;
    s_active = TRUE;
    if (st != NULL)
    {
        st->earlyLcdActive = 1U;
    }

    FlushInternal();
}

static VOID PutCharInternal(UINT8 ch)
{
    if (ch == '\r')
    {
        s_col = 0;
        return;
    }
    if (ch == '\n')
    {
        s_col = 0;
        s_row++;
        if (s_row >= CON_ROWS)
        {
            FbScrollUp();
            s_row = CON_ROWS - 1U;
        }
        FlushInternal();
        return;
    }
    if (ch == '\t')
    {
        UINT32 spaces = 4U - (s_col & 3U);
        while (spaces > 0U)
        {
            PutCharInternal((UINT8)' ');
            spaces--;
        }
        return;
    }

    FbDrawCharAt(s_col, s_row, ch, COL_FG, COL_BG);
    s_col++;
    if (s_col >= CON_COLS)
    {
        s_col = 0;
        s_row++;
        if (s_row >= CON_ROWS)
        {
            FbScrollUp();
            s_row = CON_ROWS - 1U;
        }
        FlushInternal();
    }
}

VOID BrainEarlyLcdPutChar(UINT8 ch)
{
    BOOL prevIrq;

    if (!s_active || s_fb == NULL)
    {
        return;
    }

    prevIrq = SafeInterruptsEnable(FALSE);
    if (s_inConsole == 0)
    {
        s_inConsole = 1;
        PutCharInternal(ch);
        s_inConsole = 0;
    }
    SafeInterruptsEnable(prevIrq);
}

VOID BrainEarlyLcdDisable(VOID)
{
    volatile BRAIN_BOOT_STATE *st;
    BOOL prevIrq = SafeInterruptsEnable(FALSE);

    s_active = FALSE;
    if (s_lcdifBase != NULL)
    {
        RegWr(s_lcdifBase, REG_LCDIF_CTRL_CLR,
              LCDIF_CTRL_BYPASS_COUNT | LCDIF_CTRL_WAIT_VSYNC_EDGE | LCDIF_CTRL_VSYNC_MODE);
        WaitMaskClearUs(s_lcdifBase, REG_LCDIF_CTRL, LCDIF_CTRL_RUN, LCDIF_TIMEOUT_US);
    }

    st = (volatile BRAIN_BOOT_STATE *)OALPAtoVA(PWSH1_BOOT_STATE_PA, FALSE);
    if (st != NULL)
    {
        st->earlyLcdActive = 0U;
    }
    SafeInterruptsEnable(prevIrq);
}

BOOL BrainEarlyLcdIsActive(VOID)
{
    return s_active;
}
