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

    printf("brain_kbd_proto host unit tests: ALL 8 CASES PASSED\n");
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
