/*
 * MIT License - SHARP Brain CE 6.0 BSP (BRAINMX28)
 *
 * PW-SH1 board profile and early boot telemetry structures.
 * Clean-room hardware constants verified against NXP i.MX28 RM and PW-SH1 specs.
 */

#ifndef __PWSH1_BOARD_H__
#define __PWSH1_BOARD_H__

#ifdef __cplusplus
extern "C" {
#endif

/* Physical memory map (128 MiB LPDDR + 128 KiB OCRAM) */
#define PWSH1_DRAM_PA_BASE              0x40000000UL
#define PWSH1_DRAM_SIZE                 0x08000000UL
#define PWSH1_OCRAM_PA_BASE             0x00000000UL
#define PWSH1_OCRAM_SIZE                0x00020000UL

/* Reserved shared regions (must match FILES/config.bib and SRC/INC/image_cfg.h) */
#define PWSH1_DDKCLK_PA_START           0x400F3000UL
#define PWSH1_DDKCLK_SIZE               0x00004000UL
#define PWSH1_ARGS_PA_START             0x400F7000UL
#define PWSH1_ARGS_SIZE                 0x00001000UL
#define PWSH1_BOOT_STATE_PA             0x400F8000UL
#define PWSH1_BOOT_STATE_SIZE           0x00001000UL
#define PWSH1_RINGLOG_PA                0x400F9000UL
#define PWSH1_RINGLOG_SIZE              0x00007000UL
#define PWSH1_DISPLAY_FB_PA             0x47E00000UL
#define PWSH1_DISPLAY_FB_SIZE           0x00200000UL

/* PW-SH1 main LCD geometry (ILI9805 16-bit 8080 System/MPU, RGB565, transposed) */
#define PWSH1_LCD_WIDTH                 800U
#define PWSH1_LCD_HEIGHT                480U
#define PWSH1_LCD_BPP                   16U
#define PWSH1_LCD_STRIDE_BYTES          (PWSH1_LCD_WIDTH * 2U)
#define PWSH1_LCD_FRAME_BYTES           (PWSH1_LCD_STRIDE_BYTES * PWSH1_LCD_HEIGHT)

/* Boot telemetry magic ("BRN1") */
#define BRAIN_BOOT_STATE_MAGIC          0x42524E31UL
#define BRAIN_RINGLOG_MAGIC             0x424C4F47UL

/* Cross-driver hinge/lid state events (signaled by kbd_brain.dll, observed by LCD & touch).
 * BRAIN_LID_CLOSED_EVENT_NAME: manual-reset state event (multi-consumer safe).
 * BRAIN_LID_WAKE_EVENT_NAME  : auto-reset pulse event (single-consumer: LCD refresh thread only). */
#define BRAIN_LID_CLOSED_EVENT_NAME     L"BrainLidClosedEvent"
#define BRAIN_LID_WAKE_EVENT_NAME       L"BrainLidWakeEvent"

/* Shared OAL/User-mode early boot diagnostic snapshot (stored at PWSH1_BOOT_STATE_PA) */
typedef struct _BRAIN_BOOT_STATE {
    UINT32 magic;               /* +0x00: BRAIN_BOOT_STATE_MAGIC */
    UINT32 entryPc;             /* +0x04: PC near StartUp entry */
    UINT32 entryCpsr;           /* +0x08: CPSR at StartUp entry */
    UINT32 entrySp;             /* +0x0C: SP at StartUp entry */
    UINT32 entryCp15Ctrl;       /* +0x10: CP15 c1,c0,0 at StartUp entry */
    UINT32 entryCp15Ttb;        /* +0x14: CP15 c2,c0,0 at StartUp entry */
    UINT32 entryCp15Fcse;       /* +0x18: CP15 c13,c0,0 at StartUp entry */
    UINT32 mmuWasOn;            /* +0x1C: 1 if MMU was ON at StartUp entry */
    /* Populated by BrainEarlyLcdInit() before touching LCDIF */
    UINT32 ebootLcdifCtrl;      /* +0x20 */
    UINT32 ebootLcdifCtrl1;     /* +0x24 */
    UINT32 ebootLcdifCurBuf;    /* +0x28 */
    UINT32 ebootLcdifXferCnt;   /* +0x2C */
    UINT32 ebootLcdifTiming;    /* +0x30 */
    UINT32 ebootApbhLcdifSema;  /* +0x34: APBH CH13 (LCDIF) semaphore */
    UINT32 ebootPwmCtrl;        /* +0x38 */
    UINT32 ebootClkCpu;         /* +0x3C */
    UINT32 ebootClkHbus;        /* +0x40 */
    UINT32 ebootClkEmi;         /* +0x44 */
    UINT32 ebootClkFrac0;       /* +0x48 */
    UINT32 ebootClkFrac1;       /* +0x4C */
    UINT32 ebootClkSeq;         /* +0x50 */
    UINT32 ebootPinctrlDrive14; /* +0x54: Bank 3 pins 16..23 (PWM0/PWM1=I2C1) */
    UINT32 ebootPinctrlDrive15; /* +0x58: Bank 3 pins 24..31 (LCD_RESET) */
    UINT32 earlyLcdActive;      /* +0x5C: 1 if early LCD console took over */
    UINT32 timerIrqCount;       /* +0x60: incremented in TIMROT0 ISR */
    UINT32 reserved[7];
} BRAIN_BOOT_STATE;

typedef struct _BRAIN_RINGLOG_HEADER {
    UINT32 magic;
    UINT32 writePos;
    UINT32 totalBytes;
    UINT32 capacity;
} BRAIN_RINGLOG_HEADER;

/* Early LCD console OAL helpers (implemented in SRC/COMMON/BSPCMN/lcd_early.c) */
VOID BrainEarlyLcdInit(VOID);
VOID BrainEarlyLcdPutChar(UINT8 ch);
VOID BrainEarlyLcdFlush(VOID);
VOID BrainEarlyLcdDisable(VOID);
BOOL BrainEarlyLcdIsActive(VOID);

#ifdef __cplusplus
}
#endif

#endif /* __PWSH1_BOARD_H__ */
