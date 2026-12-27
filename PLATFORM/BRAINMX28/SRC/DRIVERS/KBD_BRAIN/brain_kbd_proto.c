/*
 * MIT License - SHARP Brain CE 6.0 BSP (BRAINMX28)
 *
 * Clean-room PW-SH1 I2C keyboard, hinge/lid, and tablet-mode protocol decoder.
 * Maps PW-SH1 physical scan indices (0x01..0x31) to Win32 VK codes across
 * Normal and Symbol (0x19) layers, tracks hinge lid-closed and 360-degree
 * tablet-mode state from bit7=1 switch events, suppresses accidental physical
 * key presses while closed or in tablet mode, and tracks the active VK per
 * physical key so layer/hinge transitions never leave stuck keys.
 */

#include <string.h>
#include "brain_kbd_proto.h"

typedef struct _KEY_PAIR {
    unsigned char normalVk;
    unsigned char symbolVk;
} KEY_PAIR;

static const KEY_PAIR s_pwsh1Keymap[BRAIN_KBD_MAX_KEYCODE] = {
    /* 0x00 */ { BK_VK_NONE,      BK_VK_NONE       },
    /* 0x01 */ { BK_VK_NONE,      BK_VK_NONE       }, /* Power (failsafe lid wake) */
    /* 0x02 */ { 'Q',             '1'              },
    /* 0x03 */ { 'A',             BK_VK_NONE       },
    /* 0x04 */ { 'Z',             BK_VK_NONE       },
    /* 0x05 */ { BK_VK_LSHIFT,    BK_VK_LSHIFT     },
    /* 0x06 */ { BK_VK_LMENU,     BK_VK_KANJI      }, /* Switch chars: Alt / Symbol+Alt=IME */
    /* 0x07 */ { BK_VK_ESCAPE,    BK_VK_ESCAPE     }, /* Search -> Esc */
    /* 0x08 */ { 'W',             '2'              },
    /* 0x09 */ { 'S',             BK_VK_OEM_102    }, /* JIS \ / _ (Shift+Sym+S -> _) */
    /* 0x0A */ { 'X',             BK_VK_NONE       },
    /* 0x0B */ { BK_VK_LCONTROL,  BK_VK_LCONTROL   }, /* Page Up -> Ctrl */
    /* 0x0C */ { BK_VK_NEXT,      BK_VK_NEXT       }, /* Page Down */
    /* 0x0D */ { BK_VK_TAB,       BK_VK_TAB        }, /* Kokugo -> Tab */
    /* 0x0E */ { 'E',             '3'              },
    /* 0x0F */ { 'D',             BK_VK_OEM_3      }, /* JIS @ / ` */
    /* 0x10 */ { 'C',             BK_VK_NONE       },
    /* 0x11 */ { BK_VK_PRIOR,     BK_VK_PRIOR      }, /* Eiwa -> PageUp */
    /* 0x12 */ { 'R',             '4'              },
    /* 0x13 */ { 'F',             BK_VK_OEM_7      }, /* JIS ^ / ~ */
    /* 0x14 */ { 'V',             BK_VK_NONE       },
    /* 0x15 */ { BK_VK_NEXT,      BK_VK_NEXT       }, /* My Dict -> PageDown */
    /* 0x16 */ { 'T',             '5'              },
    /* 0x17 */ { 'G',             BK_VK_OEM_5      }, /* \ / | */
    /* 0x18 */ { 'B',             BK_VK_NONE       },
    /* 0x19 */ { BK_VK_NONE,      BK_VK_NONE       }, /* Symbol modifier */
    /* 0x1A */ { BK_VK_LEFT,      BK_VK_LEFT       },
    /* 0x1B */ { BK_VK_ESCAPE,    BK_VK_ESCAPE     }, /* Go Back -> Esc */
    /* 0x1C */ { BK_VK_SPACE,     BK_VK_SPACE      },
    /* 0x1D */ { BK_VK_DELETE,    BK_VK_DELETE     }, /* Marker test -> Del */
    /* 0x1E */ { 'Y',             '6'              },
    /* 0x1F */ { 'H',             BK_VK_OEM_PLUS   }, /* JIS ; / + */
    /* 0x20 */ { 'J',             BK_VK_OEM_1      }, /* JIS : / * */
    /* 0x21 */ { 'N',             BK_VK_OEM_COMMA  }, /* , / < */
    /* 0x22 */ { BK_VK_UP,        BK_VK_UP         },
    /* 0x23 */ { BK_VK_RETURN,    BK_VK_RETURN     },
    /* 0x24 */ { BK_VK_LWIN,      BK_VK_LWIN       }, /* HOME -> Start menu */
    /* 0x25 */ { BK_VK_INSERT,    BK_VK_INSERT     }, /* History -> Insert */
    /* 0x26 */ { 'U',             '7'              },
    /* 0x27 */ { 'O',             '9'              },
    /* 0x28 */ { 'K',             BK_VK_OEM_4      }, /* [ / { */
    /* 0x29 */ { 'M',             BK_VK_OEM_PERIOD }, /* . / > */
    /* 0x2A */ { BK_VK_DOWN,      BK_VK_DOWN       },
    /* 0x2B */ { BK_VK_KANJI,     BK_VK_KANJI      }, /* Memorization tool -> IME ON/OFF */
    /* 0x2C */ { 'I',             '8'              },
    /* 0x2D */ { 'P',             '0'              },
    /* 0x2E */ { 'L',             BK_VK_OEM_6      }, /* ] / } */
    /* 0x2F */ { BK_VK_OEM_MINUS, BK_VK_OEM_2      }, /* - / slash */
    /* 0x30 */ { BK_VK_RIGHT,     BK_VK_RIGHT      },
    /* 0x31 */ { BK_VK_BACK,      BK_VK_BACK       },
    /* 0x32..0x3F unused (zero-initialized) */
};

static unsigned char IsExtendedVk(unsigned char vk)
{
    switch (vk)
    {
    case BK_VK_LEFT:
    case BK_VK_UP:
    case BK_VK_RIGHT:
    case BK_VK_DOWN:
    case BK_VK_PRIOR:
    case BK_VK_NEXT:
    case BK_VK_INSERT:
    case BK_VK_DELETE:
    case BK_VK_LWIN:
        return 1U;
    default:
        return 0U;
    }
}

void BrainKbdStateInit(BRAIN_KBD_STATE *st)
{
    if (st != NULL)
    {
        memset(st, 0, sizeof(BRAIN_KBD_STATE));
    }
}

unsigned int BrainKbdReleaseAllKeys(BRAIN_KBD_STATE *st,
                                    BRAIN_KBD_ACTION *outActions,
                                    unsigned int maxActions)
{
    unsigned int i;
    unsigned int emitted = 0U;

    if (st == NULL)
    {
        return 0U;
    }

    st->symbolHeld = 0U;
    for (i = 0U; i < BRAIN_KBD_MAX_KEYCODE; i++)
    {
        unsigned char vk = st->activeVk[i];
        if (vk != BK_VK_NONE)
        {
            st->activeVk[i] = BK_VK_NONE;
            if (outActions != NULL && emitted < maxActions)
            {
                outActions[emitted].vk         = vk;
                outActions[emitted].isDown     = 0U;
                outActions[emitted].isExtended = IsExtendedVk(vk);
                outActions[emitted].reserved   = 0U;
                emitted++;
            }
        }
    }
    return emitted;
}

unsigned int BrainKbdParseHeader(unsigned char byte0Count,
                                 unsigned char byte1First,
                                 int *needSecondRead)
{
    unsigned int n;

    if (needSecondRead != NULL)
    {
        *needSecondRead = 0;
    }
    if (byte1First == 0x00U || byte0Count == 0U)
    {
        return 0U;
    }

    n = (unsigned int)byte0Count;
    if (n > BRAIN_KBD_MAX_ROLLOVER)
    {
        n = BRAIN_KBD_MAX_ROLLOVER;
    }
    if (n >= 2U && needSecondRead != NULL)
    {
        *needSecondRead = 1;
    }
    return n;
}

static unsigned int HandleSwitchEvent(BRAIN_KBD_STATE *st,
                                      unsigned char rawEvent,
                                      BRAIN_KBD_ACTION *outActions,
                                      unsigned int maxActions)
{
    /* PW-SH1 MCU switch codes occupy bits [5:1] (bit 6 is masked per HW protocol). */
    unsigned char swCode = (unsigned char)((rawEvent >> 1) & 0x1FU);
    unsigned char swOn   = ((rawEvent & 0x01U) == 0U) ? 1U : 0U;
    unsigned char wasLocked = (st->lidClosed || st->tabletMode) ? 1U : 0U;
    unsigned char nowLocked;

    st->lastSwitchRaw = rawEvent;
    st->switchEvents++;

    switch (swCode)
    {
    case BRAIN_SW_TO_TABLET:
        /* Real PW-SH1 hardware emits 0x8E -> 0x86 (ON) -> 0x8C while closing the lid,
         * and 0x8D -> 0x8F -> 0x87 (OFF) while opening. ONLY the OFF edge (0x87, !swOn)
         * clears closingDir/latched states; 0x86 (ON) MUST preserve closingDir=1. */
        if (!swOn)
        {
            st->closingDir = 0U;
            st->lidClosed  = 0U;
            st->tabletMode = 0U;
        }
        break;

    case BRAIN_SW_TO_CLOSED:
        /* Only mark closing direction on ON edge; do NOT clear lidClosed on OFF
         * because mechanical travel can de-assert the approach sensor while shut. */
        if (swOn)
        {
            st->closingDir = 1U;
            st->tabletMode = 0U;
        }
        break;

    case BRAIN_SW_FULLY_TRANSFORMED:
        if (swOn)
        {
            if (st->closingDir)
            {
                st->lidClosed  = 1U;
                st->tabletMode = 0U;
            }
            else
            {
                st->tabletMode = 1U;
                st->lidClosed  = 0U;
            }
        }
        else
        {
            st->lidClosed  = 0U;
            st->tabletMode = 0U;
        }
        break;

    case BRAIN_SW_USB_VBUS:
        st->usbVbusOn = swOn;
        break;

    default:
        break;
    }

    nowLocked = (st->lidClosed || st->tabletMode) ? 1U : 0U;
    if (!st->keyLockDisabled && !wasLocked && nowLocked)
    {
        return BrainKbdReleaseAllKeys(st, outActions, maxActions);
    }
    return 0U;
}

unsigned int BrainKbdDecodeEvent(BRAIN_KBD_STATE *st,
                                 unsigned char rawEvent,
                                 BRAIN_KBD_ACTION *outActions,
                                 unsigned int maxActions)
{
    unsigned char keyId;
    unsigned char isDown;
    unsigned char targetVk;
    unsigned char prevVk;
    unsigned int emitted = 0U;

    if (st == NULL || rawEvent == 0x00U)
    {
        if (st != NULL)
        {
            st->ignoredEvents++;
        }
        return 0U;
    }

    st->totalEvents++;

    /* Bit 7 == 1 indicates lid / tablet-mode / USB VBUS switch notification */
    if ((rawEvent & 0x80U) != 0U)
    {
        return HandleSwitchEvent(st, rawEvent, outActions, maxActions);
    }

    keyId  = (unsigned char)(rawEvent & 0x3FU);
    isDown = ((rawEvent & 0x40U) == 0U) ? 1U : 0U;

    /* Failsafe: Power key press clears latched lidClosed/tabletMode if an open edge was missed */
    if (keyId == BRAIN_KBD_POWER_KEY && isDown && (st->lidClosed || st->tabletMode))
    {
        st->lidClosed  = 0U;
        st->tabletMode = 0U;
        st->ignoredEvents++;
        return 0U;
    }

    /* Suppress physical keyboard presses while lid is closed or in 360-deg tablet mode */
    if (!st->keyLockDisabled && (st->lidClosed || st->tabletMode))
    {
        if (!isDown && keyId < BRAIN_KBD_MAX_KEYCODE && st->activeVk[keyId] != BK_VK_NONE)
        {
            /* Allow clean release if any key somehow remained active */
            targetVk = st->activeVk[keyId];
            st->activeVk[keyId] = BK_VK_NONE;
            if (outActions != NULL && maxActions > 0U)
            {
                outActions[0].vk         = targetVk;
                outActions[0].isDown     = 0U;
                outActions[0].isExtended = IsExtendedVk(targetVk);
                outActions[0].reserved   = 0U;
                return 1U;
            }
        }
        if (keyId == BRAIN_KBD_SYMBOL_KEY)
        {
            st->symbolHeld = 0U;
        }
        st->blockedEvents++;
        return 0U;
    }

    /* Symbol key (0x19) switches active layer without emitting a Win32 key */
    if (keyId == BRAIN_KBD_SYMBOL_KEY)
    {
        st->symbolHeld = isDown;
        return 0U;
    }

    if (keyId >= BRAIN_KBD_MAX_KEYCODE)
    {
        st->ignoredEvents++;
        return 0U;
    }

    prevVk = st->activeVk[keyId];

    if (isDown)
    {
        targetVk = st->symbolHeld ? s_pwsh1Keymap[keyId].symbolVk
                                  : s_pwsh1Keymap[keyId].normalVk;
        if (targetVk == BK_VK_NONE)
        {
            st->ignoredEvents++;
            return 0U;
        }

        /* Release previously active opposite-layer VK if still held */
        if (prevVk != BK_VK_NONE && prevVk != targetVk &&
            outActions != NULL && emitted < maxActions)
        {
            outActions[emitted].vk         = prevVk;
            outActions[emitted].isDown     = 0U;
            outActions[emitted].isExtended = IsExtendedVk(prevVk);
            outActions[emitted].reserved   = 0U;
            emitted++;
        }

        st->activeVk[keyId] = targetVk;
        if (outActions != NULL && emitted < maxActions)
        {
            outActions[emitted].vk         = targetVk;
            outActions[emitted].isDown     = 1U;
            outActions[emitted].isExtended = IsExtendedVk(targetVk);
            outActions[emitted].reserved   = 0U;
            emitted++;
        }
        return emitted;
    }
    else
    {
        /* Release whichever VK was actually pressed on key-down (prevents stuck keys) */
        targetVk = (prevVk != BK_VK_NONE)
                       ? prevVk
                       : (st->symbolHeld ? s_pwsh1Keymap[keyId].symbolVk
                                         : s_pwsh1Keymap[keyId].normalVk);
        st->activeVk[keyId] = BK_VK_NONE;

        if (targetVk == BK_VK_NONE)
        {
            st->ignoredEvents++;
            return 0U;
        }

        if (outActions != NULL && emitted < maxActions)
        {
            outActions[emitted].vk         = targetVk;
            outActions[emitted].isDown     = 0U;
            outActions[emitted].isExtended = IsExtendedVk(targetVk);
            outActions[emitted].reserved   = 0U;
            emitted++;
        }
        return emitted;
    }
}
