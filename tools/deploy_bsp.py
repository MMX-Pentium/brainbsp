#!/usr/bin/env python3
"""
MIT License — SHARP Brain CE 6.0 BSP (BRAINMX28)

Deploys BRAINMX28 into a local Windows Embedded CE 6.0 Platform Builder tree:
  1. Verifies local C:\\WINCE600 and NXP iMX28-EVK-PDK1_9 installation.
  2. Copies an explicit safe allowlist of reusable boilerplate/driver files from
     the user's local iMX28-EVK-PDK1_9 into PLATFORM\\BRAINMX28 (so this MIT
     repository never redistributes NXP or Microsoft source files).
  3. Overlays all original MIT source/config/catalog files from src/PLATFORM/BRAINMX28.
  4. Copies OSDesigns definitions (without erasing Wince600 build caches unless --clean).
  5. Runs strict post-deploy hardware & IP safety assertions.
"""

from __future__ import annotations

import argparse
import re
import shutil
import sys
from pathlib import Path
from typing import List, Tuple

# Explicit allowlist of files copied from local C:\WINCE600\PLATFORM\iMX28-EVK-PDK1_9
# before applying our MIT overlay. Dangerous EVK files (BOOTLOADER, NANDFMD, KEYPAD,
# ENET, CANBUS, EVK OAL, EVK DISPLAY, EVK BACKLIGHT, EVK SDHC reg/cpp, EVK PostMakeImg,
# EVK debugserial.c, EVK bspargs.c, EVK ioctl.c, EVK catalog/bat) are intentionally excluded.
EVK_ALLOWLIST_FILES: List[str] = [
    # Standard CE 6.0 platform cesysgen makefile
    "CESYSGEN/makefile",
    # Base BSP headers (image_cfg.h, oemaddrtab_cfg.inc, ioctl_cfg.h, ioctl_tab.h are overlaid)
    "SRC/INC/args.h",
    "SRC/INC/bsp.h",
    "SRC/INC/bsp_cfg.h",
    "SRC/INC/dbgserial.h",
    "SRC/INC/dvfs.h",
    "SRC/INC/kitl_cfg.h",
    # OAL common boilerplate
    "SRC/COMMON/ARGS/args.c",
    "SRC/COMMON/ARGS/makefile",
    "SRC/COMMON/ARGS/sources",
    "SRC/COMMON/BSPCMN/bsputils.c",
    "SRC/COMMON/BSPCMN/makefile",
    "SRC/OAL/OALIOCTL/makefile",
    "SRC/OAL/OALIOCTL/oalioctl.def",
    "SRC/OAL/OALIOCTL/sources",
    "SRC/OAL/OALEXE/makefile",
    "SRC/OAL/OALLIB/makefile",
    # CSPDDK (clock/DMA/IOMUX DDK DLL; uses IMAGE_WINCE_DDKCLK_RAM_PA_START from our image_cfg.h)
    "SRC/DRIVERS/CSPDDK/dirs",
    "SRC/DRIVERS/CSPDDK/DDK_CLK/ddk_clk.c",
    "SRC/DRIVERS/CSPDDK/DDK_CLK/makefile",
    "SRC/DRIVERS/CSPDDK/DDK_CLK/sources",
    "SRC/DRIVERS/CSPDDK/DLL/makefile",
    "SRC/DRIVERS/CSPDDK/DLL/sources",
    # LRADC & 4-wire Touch (enabled in BrainDesktop / M5)
    "SRC/DRIVERS/LRADC/dirs",
    "SRC/DRIVERS/LRADC/DLL/makefile",
    "SRC/DRIVERS/LRADC/DLL/sources",
    "SRC/DRIVERS/TOUCH/makefile",
    "SRC/DRIVERS/TOUCH/sources",
    "SRC/DRIVERS/TOUCH/touchbsp.cpp",
    # I2C SDK/build glue (bspi2c.c will be replaced by MIT PW-SH1 implementation in M5)
    "SRC/DRIVERS/I2C/dirs",
    "SRC/DRIVERS/I2C/SDK/makefile",
    "SRC/DRIVERS/I2C/SDK/sources",
    "SRC/DRIVERS/I2C/PDK/makefile",
    "SRC/DRIVERS/I2C/PDK/sources",
]

# Patterns that MUST NEVER appear in active (non-comment) lines of deployed BRAINMX28
FORBIDDEN_PATTERNS: List[Tuple[str, List[str]]] = [
    ("oal_power_", ["SRC/OAL"]),
    ("oal_intr_mx28", ["SRC/OAL"]),
    ("oal_intr_$(_SOCDIR)", ["SRC/OAL"]),
    ("oal_rtc_", ["SRC/OAL"]),
    ("HW_RTC_PERSISTENT0", ["SRC/OAL"]),
    ("ENABLE_WATCH_DOG", ["SRC/OAL"]),
    ("OALInitCpuHclkClock", ["SRC/OAL"]),
    ("SDHC1", ["FILES"]),
    ("BSP_SSP1_SDHC=1", ["FILES", "CATALOG", "BRAINMX28.bat"]),
    ("IF BSP_SSP1_SDHC", ["FILES"]),
    ("DDK_IOMUX_SSP0_", ["SRC/DRIVERS/SDHC"]),
    ("CSP_BASE_REG_PA_SSP0", ["SRC/DRIVERS/SDHC"]),
    ("pv_HWregSSP0", ["SRC/DRIVERS/SDHC"]),
    ("IRQ_SSP0_", ["SRC/DRIVERS/SDHC"]),
    ("DDK_APBH_CHANNEL_SSP0", ["SRC/DRIVERS/SDHC"]),
    ("DDK_CLOCK_SIGNAL_SSP0", ["SRC/DRIVERS/SDHC"]),
    ("DDK_CLOCK_GATE_SSP0_CLK", ["SRC/DRIVERS/SDHC"]),
    ("DDK_IOMUX_SSP1_D4", ["SRC/DRIVERS/SDHC"]),
    ("DDK_IOMUX_SSP1_D5", ["SRC/DRIVERS/SDHC"]),
    ("DDK_IOMUX_SSP1_D6", ["SRC/DRIVERS/SDHC"]),
    ("DDK_IOMUX_SSP1_D7", ["SRC/DRIVERS/SDHC"]),
    ('"AutoFormat"=dword:1', ["FILES"]),
    ('"AutoPart"=dword:1', ["FILES"]),
    ("elftosb", ["FILES"]),
    ("HW_POWER_5VCTRL", ["SRC/DRIVERS/USBCOMMON", "SRC/DRIVERS/USBD", "SRC/DRIVERS/USBH"]),
    ("CHARGE_4P2_ILIMIT", ["SRC/DRIVERS/USBCOMMON", "SRC/DRIVERS/USBD", "SRC/DRIVERS/USBH"]),
    ("DDK_IOMUX_AUART2_TX_1", ["SRC/DRIVERS/USBCOMMON", "SRC/DRIVERS/USBD", "SRC/DRIVERS/USBH"]),
    ("DDK_IOMUX_AUART2_RX_1", ["SRC/DRIVERS/USBCOMMON", "SRC/DRIVERS/USBD", "SRC/DRIVERS/USBH"]),
    ("DDK_IOMUX_USB0_ID_0", ["SRC/DRIVERS/USBCOMMON", "SRC/DRIVERS/USBD", "SRC/DRIVERS/USBH"]),
    ("DDK_CLOCK_GATE_UTMI1", ["SRC/DRIVERS/USBCOMMON", "SRC/DRIVERS/USBD", "SRC/DRIVERS/USBH"]),
    ("CSP_BASE_REG_PA_USBPHY1", ["SRC/DRIVERS/USBCOMMON", "SRC/DRIVERS/USBD", "SRC/DRIVERS/USBH"]),
    ("wavedev2_sgtl5000", ["FILES", "SRC/DRIVERS"]),
]

FORBIDDEN_FILES: List[str] = [
    "iMX28-EVK-PDK1_9.bat",
    "CATALOG/iMX28-EVK-PDK1_9.pbcxml",
    "FILES/PostMakeImg.bat",
    "SRC/DRIVERS/KEYPAD/bspkeypad.cpp",
    "SRC/DRIVERS/NANDFMD/nandfmd.cpp",
]


def verify_prerequisites(wince_root: Path) -> None:
    required = [
        wince_root / "PUBLIC" / "COMMON" / "OAK" / "MISC" / "wince.bat",
        wince_root / "PUBLIC" / "COMMON" / "OAK" / "BIN" / "I386" / "romimage.exe",
        wince_root / "PLATFORM" / "iMX28-EVK-PDK1_9",
        wince_root / "PLATFORM" / "COMMON" / "SRC" / "SOC" / "COMMON_FSL_V2_PDK1_9",
        wince_root / "PLATFORM" / "COMMON" / "SRC" / "SOC" / "MX28_FSL_V2_PDK1_9",
    ]
    missing = [str(p) for p in required if not p.exists()]
    if missing:
        raise RuntimeError(
            "Missing required CE 6.0 / NXP PDK1_9 prerequisites:\n  - "
            + "\n  - ".join(missing)
        )


def copy_file(src: Path, dst: Path, ensure_crlf: bool = False) -> None:
    dst.parent.mkdir(parents=True, exist_ok=True)
    if ensure_crlf:
        raw = src.read_bytes()
        if b"\x00" not in raw:
            norm = raw.replace(b"\r\n", b"\n").replace(b"\n", b"\r\n")
            dst.write_bytes(norm)
            return
    shutil.copy2(src, dst)


def overlay_tree(src_root: Path, dst_root: Path) -> int:
    count = 0
    for path in src_root.rglob("*"):
        if path.is_dir():
            continue
        rel = path.relative_to(src_root)
        dst = dst_root / rel
        if path.suffix.lower() == ".lnk":
            # CE 6.0 Shortcut_GetTarget() passes the entire file after '#' verbatim to
            # MultiByteToWideChar without stripping CR/LF; any trailing newline breaks launch.
            dst.parent.mkdir(parents=True, exist_ok=True)
            dst.write_bytes(path.read_bytes().rstrip(b"\r\n"))
        else:
            copy_file(path, dst, ensure_crlf=True)
        count += 1
    return count


def strip_comments(text: str, suffix: str = "") -> str:
    # Strip inline and multiline C block comments while preserving code on the same line
    cleaned = re.sub(r"/\*.*?\*/", "", text, flags=re.S)
    is_c_like = suffix.lower() in {".c", ".cpp", ".h", ".hpp"}
    active_lines: List[str] = []
    in_if0 = False
    for raw_line in cleaned.splitlines():
        s = raw_line.strip()
        low = s.lower()
        if low.startswith("!if 0"):
            in_if0 = True
            continue
        if in_if0:
            if low.startswith("!endif"):
                in_if0 = False
            continue
        if (
            not s
            or s.startswith(";")
            or (not is_c_like and s.startswith("#"))
            or s.startswith("//")
            or low.startswith("rem ")
            or low.startswith("@rem ")
        ):
            continue
        # Strip trailing // comments without touching URLs
        if "//" in raw_line and "://" not in raw_line:
            raw_line = raw_line.split("//", 1)[0]
        if raw_line.strip():
            active_lines.append(raw_line)
    return "\n".join(active_lines)


def run_safety_checks(plat_dst: Path) -> None:
    for rel in FORBIDDEN_FILES:
        if (plat_dst / rel).exists():
            raise RuntimeError(f"SAFETY FAIL: Forbidden EVK file present: {plat_dst / rel}")

    for needle, scopes in FORBIDDEN_PATTERNS:
        for scope in scopes:
            target = plat_dst / scope
            if not target.exists():
                continue
            files = [target] if target.is_file() else [p for p in target.rglob("*") if p.is_file()]
            for f in files:
                try:
                    text = strip_comments(
                        f.read_text(encoding="utf-8", errors="ignore"),
                        suffix=f.suffix,
                    )
                except OSError:
                    continue
                if needle in text:
                    raise RuntimeError(
                        f"SAFETY FAIL: Forbidden token '{needle}' found in {f}"
                    )

    for lnk in plat_dst.rglob("*.lnk"):
        raw = lnk.read_bytes()
        if b"\r" in raw or b"\n" in raw:
            raise RuntimeError(
                f"SAFETY FAIL: CE shortcut contains CR/LF (breaks SHGetShortcutTarget): {lnk}"
            )


def sync_osdesigns(src_osdesigns: Path, dst_osdesigns: Path, clean: bool) -> List[str]:
    synced: List[str] = []
    if not src_osdesigns.exists():
        return synced

    for design_dir in sorted(p for p in src_osdesigns.iterdir() if p.is_dir()):
        dst_dir = dst_osdesigns / design_dir.name
        if clean and dst_dir.exists():
            shutil.rmtree(dst_dir)
        dst_dir.mkdir(parents=True, exist_ok=True)
        for path in design_dir.rglob("*"):
            if path.is_dir():
                continue
            rel = path.relative_to(design_dir)
            # Never overwrite Wince600/RelDir caches unless clean requested
            copy_file(path, dst_dir / rel, ensure_crlf=True)
        synced.append(design_dir.name)
    return synced


def main() -> int:
    parser = argparse.ArgumentParser(
        description="Clone safe EVK base + apply BRAINMX28 MIT overlay to WINCE600."
    )
    parser.add_argument(
        "--wince-root",
        default=r"C:\WINCE600",
        help="Path to WINCE600 root (default: C:\\WINCE600)",
    )
    parser.add_argument(
        "--src-root",
        default=str(Path(__file__).resolve().parent.parent),
        help="Path to BRAINMX28 MIT repo root (default: parent of tools/)",
    )
    parser.add_argument(
        "--preserve-build",
        action="store_true",
        help="Preserve existing BRAINMX28/obj,lib,target directories when overlaying",
    )
    parser.add_argument(
        "--clean-osdesign",
        action="store_true",
        help="Delete existing OSDesign Wince600/RelDir caches before syncing",
    )
    parser.add_argument(
        "--check-only",
        action="store_true",
        help="Only check prerequisites without copying files",
    )
    args = parser.parse_args()

    wince_root = Path(args.wince_root)
    src_root = Path(args.src_root)
    evk_root = wince_root / "PLATFORM" / "iMX28-EVK-PDK1_9"
    plat_src = src_root / "PLATFORM" / "BRAINMX28"
    plat_dst = wince_root / "PLATFORM" / "BRAINMX28"

    verify_prerequisites(wince_root)
    print(f"Prerequisites OK: {wince_root} (PDK1_9 + iMX28-EVK-PDK1_9 detected)")
    if args.check_only:
        return 0

    if not plat_src.exists():
        raise RuntimeError(f"MIT BSP source directory not found: {plat_src}")

    if plat_dst.exists() and not args.preserve_build:
        shutil.rmtree(plat_dst)
    plat_dst.mkdir(parents=True, exist_ok=True)
    build_dat = plat_dst / "Build.dat"
    if build_dat.exists():
        build_dat.unlink()

    # Step 1: Copy safe EVK allowlist
    evk_copied = 0
    for rel in EVK_ALLOWLIST_FILES:
        src_file = evk_root / rel
        if not src_file.exists():
            raise RuntimeError(f"Expected EVK base file missing: {src_file}")
        copy_file(src_file, plat_dst / rel)
        evk_copied += 1

    # Step 2: Apply MIT BRAINMX28 overlay
    mit_copied = overlay_tree(plat_src, plat_dst)

    # Step 3: Post-deploy safety audit
    run_safety_checks(plat_dst)

    # Step 4: Sync OSDesigns
    designs = sync_osdesigns(
        src_root / "OSDesigns", wince_root / "OSDesigns", clean=args.clean_osdesign
    )

    print(
        f"Deploy PASS: {plat_dst}\n"
        f"  Local EVK allowlist files copied : {evk_copied}\n"
        f"  MIT BRAINMX28 overlay files      : {mit_copied}\n"
        f"  OSDesigns synced                 : {', '.join(designs) or '(none)'}\n"
        f"  Post-deploy safety checks        : ALL PASSED"
    )
    return 0


if __name__ == "__main__":
    sys.exit(main())
