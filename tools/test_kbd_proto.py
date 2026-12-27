#!/usr/bin/env python3
"""
MIT License - SHARP Brain CE 6.0 BSP (BRAINMX28)

Host-side unit test runner for the clean-room PW-SH1 keyboard protocol decoder
(PLATFORM/BRAINMX28/SRC/DRIVERS/KBD_BRAIN/brain_kbd_proto.c).
Compiles brain_kbd_proto.c + test harness in a temporary directory using the
installed Visual Studio 2005 host x86 compiler and asserts all test vectors.
"""

from __future__ import annotations

import subprocess
import sys
import tempfile
from pathlib import Path

TEST_HARNESS_C = r"""
#include <stdio.h>
#include <stdlib.h>
#include "brain_kbd_proto.h"

static int check_fail(const char *msg, int line)
{
    fprintf(stderr, "FAIL: %s (line %d)\n", msg, line);
    return 1;
}

#define CHECK(cond, msg) if (!(cond)) { return check_fail(msg, __LINE__); }

int main(void)
{
    BRAIN_KBD_STATE st;
    BRAIN_KBD_ACTION acts[4];
    unsigned int n, cnt;
    int need2 = 0;

    /* Case 1: Q press [0x01, 0x02] -> Q release [0x01, 0x42] */
    BrainKbdStateInit(&st);
    n = BrainKbdParseHeader(0x01, 0x02, &need2);
    CHECK(n == 1 && need2 == 0, "Case 1 header press");
    cnt = BrainKbdDecodeEvent(&st, 0x02, acts, 4);
    CHECK(cnt == 1 && acts[0].vk == 'Q' && acts[0].isDown == 1, "Case 1 Q down");

    n = BrainKbdParseHeader(0x01, 0x42, &need2);
    CHECK(n == 1 && need2 == 0, "Case 1 header release");
    cnt = BrainKbdDecodeEvent(&st, 0x42, acts, 4);
    CHECK(cnt == 1 && acts[0].vk == 'Q' && acts[0].isDown == 0, "Case 1 Q up");

    /* Case 2: 2-key rollover [0x02, 0x05] + [0x02, 0x00] -> LShift + Q, trailing 0 ignored */
    BrainKbdStateInit(&st);
    n = BrainKbdParseHeader(0x02, 0x05, &need2);
    CHECK(n == 2 && need2 == 1, "Case 2 rollover header");
    cnt = BrainKbdDecodeEvent(&st, 0x05, acts, 4);
    CHECK(cnt == 1 && acts[0].vk == BK_VK_LSHIFT && acts[0].isDown == 1, "Case 2 LShift down");
    cnt = BrainKbdDecodeEvent(&st, 0x02, acts, 4);
    CHECK(cnt == 1 && acts[0].vk == 'Q' && acts[0].isDown == 1, "Case 2 Q down");
    cnt = BrainKbdDecodeEvent(&st, 0x00, acts, 4);
    CHECK(cnt == 0, "Case 2 trailing 0x00 ignored");

    /* Case 3: Symbol (0x19) held + Q (0x02) -> '1', then Symbol released BEFORE Q released -> '1' up (no stuck key!) */
    BrainKbdStateInit(&st);
    cnt = BrainKbdDecodeEvent(&st, 0x19, acts, 4);
    CHECK(cnt == 0 && st.symbolHeld == 1, "Case 3 Symbol down");
    cnt = BrainKbdDecodeEvent(&st, 0x02, acts, 4);
    CHECK(cnt == 1 && acts[0].vk == '1' && acts[0].isDown == 1, "Case 3 Symbol+Q -> '1' down");
    cnt = BrainKbdDecodeEvent(&st, 0x59, acts, 4); /* 0x19 | 0x40 = release */
    CHECK(cnt == 0 && st.symbolHeld == 0, "Case 3 Symbol up");
    cnt = BrainKbdDecodeEvent(&st, 0x42, acts, 4); /* Q released after Symbol up */
    CHECK(cnt == 1 && acts[0].vk == '1' && acts[0].isDown == 0, "Case 3 '1' released cleanly (no stuck key)");

    /* Case 4: Switch bit7=1, 0 events, oversized n>3 clamped to 3 */
    BrainKbdStateInit(&st);
    cnt = BrainKbdDecodeEvent(&st, 0x86, acts, 4);
    CHECK(cnt == 0 && st.switchEvents == 1 && st.lastSwitchRaw == 0x86, "Case 4 switch isolated");
    n = BrainKbdParseHeader(0x00, 0x02, &need2);
    CHECK(n == 0 && need2 == 0, "Case 4 zero count ignored");
    n = BrainKbdParseHeader(0x01, 0x00, &need2);
    CHECK(n == 0 && need2 == 0, "Case 4 k1==0x00 ignored");
    n = BrainKbdParseHeader(0x09, 0x02, &need2);
    CHECK(n == 3 && need2 == 1, "Case 4 n>3 clamped to 3");

    /* Case 5: HOME (0x24) -> LWIN (extended), Memorization (0x2B) -> VK_KANJI (IME toggle) */
    BrainKbdStateInit(&st);
    cnt = BrainKbdDecodeEvent(&st, 0x24, acts, 4);
    CHECK(cnt == 1 && acts[0].vk == BK_VK_LWIN && acts[0].isDown == 1 && acts[0].isExtended == 1, "Case 5 HOME->LWIN");
    cnt = BrainKbdDecodeEvent(&st, 0x2B, acts, 4);
    CHECK(cnt == 1 && acts[0].vk == BK_VK_KANJI && acts[0].isDown == 1, "Case 5 Memo->VK_KANJI");

    /* Case 6: 3-key rollover [0x03, 0x05] + [0x02, 0x08] -> LShift + Q + W */
    BrainKbdStateInit(&st);
    n = BrainKbdParseHeader(0x03, 0x05, &need2);
    CHECK(n == 3 && need2 == 1, "Case 6 3-key rollover header");
    cnt = BrainKbdDecodeEvent(&st, 0x05, acts, 4);
    CHECK(cnt == 1 && acts[0].vk == BK_VK_LSHIFT && acts[0].isDown == 1, "Case 6 LShift");
    cnt = BrainKbdDecodeEvent(&st, 0x02, acts, 4);
    CHECK(cnt == 1 && acts[0].vk == 'Q' && acts[0].isDown == 1, "Case 6 Q");
    cnt = BrainKbdDecodeEvent(&st, 0x08, acts, 4);
    CHECK(cnt == 1 && acts[0].vk == 'W' && acts[0].isDown == 1, "Case 6 W");

    /* Case 7: Opposite-layer press-while-held releases prevVk before pressing targetVk */
    BrainKbdStateInit(&st);
    cnt = BrainKbdDecodeEvent(&st, 0x02, acts, 4);
    CHECK(cnt == 1 && acts[0].vk == 'Q' && acts[0].isDown == 1, "Case 7 Q down");
    cnt = BrainKbdDecodeEvent(&st, 0x19, acts, 4);
    CHECK(cnt == 0 && st.symbolHeld == 1, "Case 7 Symbol down");
    cnt = BrainKbdDecodeEvent(&st, 0x02, acts, 4);
    CHECK(cnt == 2 && acts[0].vk == 'Q' && acts[0].isDown == 0 &&
          acts[1].vk == '1' && acts[1].isDown == 1, "Case 7 prevVk Q up then '1' down");

    /* Case 8: Symbol+0x06 -> VK_KANJI and Symbol+S (0x09) -> BK_VK_OEM_102 (JIS underscore) */
    BrainKbdStateInit(&st);
    cnt = BrainKbdDecodeEvent(&st, 0x19, acts, 4);
    CHECK(cnt == 0 && st.symbolHeld == 1, "Case 8 Symbol down");
    cnt = BrainKbdDecodeEvent(&st, 0x06, acts, 4);
    CHECK(cnt == 1 && acts[0].vk == BK_VK_KANJI && acts[0].isDown == 1, "Case 8 Sym+0x06 -> VK_KANJI");
    cnt = BrainKbdDecodeEvent(&st, 0x09, acts, 4);
    CHECK(cnt == 1 && acts[0].vk == BK_VK_OEM_102 && acts[0].isDown == 1, "Case 8 Sym+S -> VK_OEM_102");

    /* Case 9: Real PW-SH1 lid close sequence (0x8E -> 0x86 -> 0x8C) releases held keys,
     * blocks presses, and opens cleanly on (0x8D -> 0x8F -> 0x87) */
    BrainKbdStateInit(&st);
    cnt = BrainKbdDecodeEvent(&st, 0x02, acts, 4); /* Q down before closing */
    CHECK(cnt == 1 && acts[0].vk == 'Q' && acts[0].isDown == 1, "Case 9 Q down");
    cnt = BrainKbdDecodeEvent(&st, 0x8E, acts, 4); /* SW_TO_CLOSED ON -> closingDir=1 */
    CHECK(cnt == 0 && st.closingDir == 1 && st.lidClosed == 0, "Case 9 approaching closed");
    cnt = BrainKbdDecodeEvent(&st, 0x86, acts, 4); /* SW_TO_TABLET ON occurs mid-close: MUST preserve closingDir=1 */
    CHECK(cnt == 0 && st.closingDir == 1 && st.lidClosed == 0, "Case 9 0x86 preserves closingDir=1");
    cnt = BrainKbdDecodeEvent(&st, 0x8C, acts, 4); /* SW_FULLY_TRANSFORMED ON -> lidClosed=1, Q auto-released */
    CHECK(st.lidClosed == 1 && st.tabletMode == 0 && cnt == 1 && acts[0].vk == 'Q' && acts[0].isDown == 0,
          "Case 9 lid closed releases held Q");
    cnt = BrainKbdDecodeEvent(&st, 0x8F, acts, 4); /* SW_TO_CLOSED OFF must NOT spuriously open lid */
    CHECK(cnt == 0 && st.lidClosed == 1, "Case 9 0x8F keeps lidClosed=1");
    cnt = BrainKbdDecodeEvent(&st, 0x03, acts, 4); /* A down while closed -> blocked */
    CHECK(cnt == 0 && st.blockedEvents == 1, "Case 9 key blocked while lid closed");
    cnt = BrainKbdDecodeEvent(&st, 0x8D, acts, 4); /* SW_FULLY_TRANSFORMED OFF -> lid open */
    CHECK(cnt == 0 && st.lidClosed == 0 && st.tabletMode == 0, "Case 9 lid opened on 0x8D");
    cnt = BrainKbdDecodeEvent(&st, 0x87, acts, 4); /* SW_TO_TABLET OFF -> clears closingDir=0 */
    CHECK(cnt == 0 && st.closingDir == 0 && st.lidClosed == 0, "Case 9 0x87 clears closingDir");
    cnt = BrainKbdDecodeEvent(&st, 0x03, acts, 4); /* A down after opening -> works */
    CHECK(cnt == 1 && acts[0].vk == 'A' && acts[0].isDown == 1, "Case 9 A works after lid open");

    /* Case 10: 360-deg Tablet mode (after 0x87 clears closingDir, 0x8C enters tabletMode=1; 0x8D resumes) */
    BrainKbdStateInit(&st);
    st.closingDir = 1; /* simulate prior close cycle */
    cnt = BrainKbdDecodeEvent(&st, 0x05, acts, 4); /* LShift held */
    CHECK(cnt == 1 && acts[0].vk == BK_VK_LSHIFT && acts[0].isDown == 1, "Case 10 LShift down");
    cnt = BrainKbdDecodeEvent(&st, 0x87, acts, 4); /* SW_TO_TABLET OFF clears closingDir */
    CHECK(cnt == 0 && st.closingDir == 0 && st.lidClosed == 0, "Case 10 0x87 clears closingDir");
    cnt = BrainKbdDecodeEvent(&st, 0x8C, acts, 4); /* SW_FULLY_TRANSFORMED ON -> tabletMode=1, LShift released */
    CHECK(st.tabletMode == 1 && st.lidClosed == 0 && cnt == 1 &&
          acts[0].vk == BK_VK_LSHIFT && acts[0].isDown == 0, "Case 10 tablet mode releases held LShift");
    cnt = BrainKbdDecodeEvent(&st, 0x02, acts, 4); /* Q blocked in tablet mode */
    CHECK(cnt == 0 && st.blockedEvents == 1, "Case 10 Q blocked in tablet mode");
    cnt = BrainKbdDecodeEvent(&st, 0x8D, acts, 4); /* Unfolded back to clamshell */
    CHECK(cnt == 0 && st.tabletMode == 0 && st.lidClosed == 0, "Case 10 tablet mode off on 0x8D");
    cnt = BrainKbdDecodeEvent(&st, 0x02, acts, 4); /* Q resumes */
    CHECK(cnt == 1 && acts[0].vk == 'Q' && acts[0].isDown == 1, "Case 10 Q resumes after tablet mode");

    /* Case 11: Power key (0x01) failsafe wakes lidClosed=1 without emitting a key */
    BrainKbdStateInit(&st);
    (void)BrainKbdDecodeEvent(&st, 0x8E, acts, 4);
    (void)BrainKbdDecodeEvent(&st, 0x8C, acts, 4);
    CHECK(st.lidClosed == 1, "Case 11 lid closed");
    cnt = BrainKbdDecodeEvent(&st, 0x01, acts, 4); /* Power key down */
    CHECK(cnt == 0 && st.lidClosed == 0, "Case 11 power key failsafe clears lidClosed");

    /* Case 12: USB VBUS switch (0x8A ON / 0x8B OFF) does not disturb lid or tablet state */
    BrainKbdStateInit(&st);
    cnt = BrainKbdDecodeEvent(&st, 0x8A, acts, 4);
    CHECK(cnt == 0 && st.usbVbusOn == 1 && st.lidClosed == 0 && st.tabletMode == 0, "Case 12 USB VBUS ON");
    cnt = BrainKbdDecodeEvent(&st, 0x8B, acts, 4);
    CHECK(cnt == 0 && st.usbVbusOn == 0 && st.lidClosed == 0 && st.tabletMode == 0, "Case 12 USB VBUS OFF");

    /* Case 13: Missed 0x8D unfolding from tablet recovers on 0x87 (OFF); bit6=1 switch bytes decoded */
    BrainKbdStateInit(&st);
    (void)BrainKbdDecodeEvent(&st, 0x8C, acts, 4); /* enter tabletMode=1 */
    CHECK(st.tabletMode == 1, "Case 13 tabletMode entered");
    cnt = BrainKbdDecodeEvent(&st, 0x87, acts, 4); /* SW_TO_TABLET OFF clears tabletMode even if 0x8D dropped */
    CHECK(cnt == 0 && st.tabletMode == 0 && st.lidClosed == 0, "Case 13 0x87 clears tabletMode");
    cnt = BrainKbdDecodeEvent(&st, 0xCE, acts, 4); /* bit6=1 variant of SW_TO_CLOSED (code 7, ON) */
    CHECK(cnt == 0 && st.closingDir == 1, "Case 13 0xCE sets closingDir=1");
    cnt = BrainKbdDecodeEvent(&st, 0xCC, acts, 4); /* bit6=1 variant of SW_FULLY_TRANSFORMED (code 6, ON) */
    CHECK(cnt == 0 && st.lidClosed == 1 && st.tabletMode == 0, "Case 13 0xCC sets lidClosed=1");
    cnt = BrainKbdDecodeEvent(&st, 0xCD, acts, 4); /* bit6=1 variant of SW_FULLY_TRANSFORMED (code 6, OFF) */
    CHECK(cnt == 0 && st.lidClosed == 0 && st.tabletMode == 0, "Case 13 0xCD clears lidClosed");

    /* Case 14: keyLockDisabled=1 (HingeControlEnable=0) tracks telemetry without blocking keys */
    BrainKbdStateInit(&st);
    st.keyLockDisabled = 1;
    (void)BrainKbdDecodeEvent(&st, 0x8E, acts, 4);
    (void)BrainKbdDecodeEvent(&st, 0x8C, acts, 4);
    CHECK(st.lidClosed == 1, "Case 14 telemetry lidClosed=1");
    cnt = BrainKbdDecodeEvent(&st, 0x02, acts, 4);
    CHECK(cnt == 1 && acts[0].vk == 'Q' && acts[0].isDown == 1 && st.blockedEvents == 0,
          "Case 14 Q not blocked when keyLockDisabled=1");

    printf("brain_kbd_proto host unit tests: ALL 14 CASES PASSED\n");
    return 0;
}
"""


def main() -> int:
    src_root = Path(__file__).resolve().parent.parent
    kbd_dir = src_root / "PLATFORM" / "BRAINMX28" / "SRC" / "DRIVERS" / "KBD_BRAIN"
    proto_c = kbd_dir / "brain_kbd_proto.c"
    vcvars = Path(r"C:\Program Files (x86)\Microsoft Visual Studio 8\VC\bin\vcvars32.bat")

    if not vcvars.exists():
        print(f"ERROR: VS2005 vcvars32.bat not found at {vcvars}", file=sys.stderr)
        return 1

    with tempfile.TemporaryDirectory(prefix="brain_kbd_test_") as td:
        tmp = Path(td)
        harness = tmp / "test_harness.c"
        exe = tmp / "test_harness.exe"
        harness.write_text(TEST_HARNESS_C, encoding="ascii")

        bat = tmp / "run_test.bat"
        bat.write_text(
            f'@echo off\r\n'
            f'call "{vcvars}" >nul\r\n'
            f'cd /d "{tmp}"\r\n'
            f'cl /nologo /W4 /WX /c /I "{kbd_dir}" "{proto_c}"\r\n'
            f'if errorlevel 1 exit /b 1\r\n'
            f'cl /nologo /W4 /WX /c /I "{kbd_dir}" test_harness.c\r\n'
            f'if errorlevel 1 exit /b 1\r\n'
            f'link /nologo /OUT:test_harness.exe brain_kbd_proto.obj test_harness.obj\r\n'
            f'if errorlevel 1 exit /b 1\r\n'
            f'test_harness.exe\r\n',
            encoding="ascii",
        )
        res = subprocess.run(["cmd.exe", "/c", str(bat)], check=False)
        return res.returncode


if __name__ == "__main__":
    sys.exit(main())
