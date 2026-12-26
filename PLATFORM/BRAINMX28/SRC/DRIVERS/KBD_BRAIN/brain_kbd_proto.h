/*
 * MIT License - SHARP Brain CE 6.0 BSP (BRAINMX28)
 *
 * Clean-room PW-SH1 I2C keyboard event decoder and Win32 VK keymap.
 * Portable C89 so the exact same code runs in kbd_brain.dll and host unit tests.
 */

#ifndef __BRAIN_KBD_PROTO_H__
#define __BRAIN_KBD_PROTO_H__

#ifdef __cplusplus
extern "C" {
#endif

#define BRAIN_KBD_MAX_KEYCODE       64U
#define BRAIN_KBD_MAX_ROLLOVER      3U
#define BRAIN_KBD_SYMBOL_KEY        0x19U

/* Win32 virtual key codes used by the portable decoder (matches winuser.h) */
#define BK_VK_NONE                  0x00U
#define BK_VK_BACK                  0x08U
#define BK_VK_TAB                   0x09U
#define BK_VK_RETURN                0x0DU
#define BK_VK_KANJI                 0x19U
#define BK_VK_ESCAPE                0x1BU
#define BK_VK_SPACE                 0x20U
#define BK_VK_PRIOR                 0x21U
#define BK_VK_NEXT                  0x22U
#define BK_VK_LEFT                  0x25U
#define BK_VK_UP                    0x26U
#define BK_VK_RIGHT                 0x27U
#define BK_VK_DOWN                  0x28U
#define BK_VK_INSERT                0x2DU
#define BK_VK_DELETE                0x2EU
#define BK_VK_LWIN                  0x5BU
#define BK_VK_LSHIFT                0xA0U
#define BK_VK_LCONTROL              0xA2U
#define BK_VK_LMENU                 0xA4U
/* JIS 106/109 (IL_00000411) OEM virtual key codes */
#define BK_VK_OEM_1                 0xBAU  /* : * */
#define BK_VK_OEM_PLUS              0xBBU  /* ; + */
#define BK_VK_OEM_COMMA             0xBCU  /* , < */
#define BK_VK_OEM_MINUS             0xBDU  /* - = */
#define BK_VK_OEM_PERIOD            0xBEU  /* . > */
#define BK_VK_OEM_2                 0xBFU  /* / ? */
#define BK_VK_OEM_3                 0xC0U  /* @ ` */
#define BK_VK_OEM_4                 0xDBU  /* [ { */
#define BK_VK_OEM_5                 0xDCU  /* \ | */
#define BK_VK_OEM_6                 0xDDU  /* ] } */
#define BK_VK_OEM_7                 0xDEU  /* ^ ~ */
#define BK_VK_OEM_102               0xE2U  /* \ _ (JIS underscore key) */

typedef struct _BRAIN_KBD_ACTION {
    unsigned char vk;
    unsigned char isDown;
    unsigned char isExtended;
    unsigned char reserved;
} BRAIN_KBD_ACTION;

typedef struct _BRAIN_KBD_STATE {
    unsigned char symbolHeld;
    unsigned char lastSwitchRaw;
    unsigned char activeVk[BRAIN_KBD_MAX_KEYCODE];
    unsigned int  totalEvents;
    unsigned int  switchEvents;
    unsigned int  ignoredEvents;
} BRAIN_KBD_STATE;

void BrainKbdStateInit(BRAIN_KBD_STATE *st);

/* Decode a single raw event byte (0x00, switch bit7=1, or key press/release).
 * Returns number of Win32 key actions written to outActions (0..2). */
unsigned int BrainKbdDecodeEvent(BRAIN_KBD_STATE *st,
                                 unsigned char rawEvent,
                                 BRAIN_KBD_ACTION *outActions,
                                 unsigned int maxActions);

/* Helper to classify first 2-byte read [byte0=n, byte1=k1].
 * Returns clamped event count (0..3); sets *needSecondRead=1 if n >= 2. */
unsigned int BrainKbdParseHeader(unsigned char byte0Count,
                                 unsigned char byte1First,
                                 int *needSecondRead);

#ifdef __cplusplus
}
#endif

#endif /* __BRAIN_KBD_PROTO_H__ */
