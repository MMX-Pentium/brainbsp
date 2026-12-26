# BRAINMX28 — Clean-Room Windows Embedded CE 6.0 BSP for SHARP Brain (i.MX28)

MIT-licensed clean-room Windows Embedded CE 6.0 BSP targeting SHARP Brain PW-Sx1 series (reference model: **PW-SH1**, NXP i.MX28 ARM926EJ-S).

## Distribution & Licensing Model

This repository contains **only original MIT-licensed source code, OS Design definitions, and build/verification tooling**. It intentionally does **not** redistribute any Microsoft CE 6.0 EULA files, Freescale/NXP PDK1_9 source files, GPL-licensed code, or SHARP firmware binaries.

To build locally, you must have the following installed on your Windows build machine:
1. Visual Studio 2005 + Windows Embedded CE 6.0 Platform Builder (SP1 / R2 / R3, ARMV4I) at `C:\WINCE600`
2. NXP/Freescale i.MX28 EVK CE 6.0 BSP (`PDK1_9`: `iMX28-EVK-PDK1_9`, `COMMON_FSL_V2_PDK1_9`, `MX28_FSL_V2_PDK1_9`)
3. Python 3.10+

`tools/deploy_bsp.py` clones only an explicit safe allowlist of boilerplate/SoC-glue files from your local `C:\WINCE600\PLATFORM\iMX28-EVK-PDK1_9`, overlays `PLATFORM/BRAINMX28` on top, and runs automated hardware-safety assertions before building.

## Quick Start (M1–M3 `BrainBringup`)

```powershell
# 1. Run BIN validator unit tests
python tools\check_nkbin.py --self-test

# 2. Deploy EVK allowlist + MIT BRAINMX28 overlay into C:\WINCE600
python tools\deploy_bsp.py

# 3. Clean build BrainBringup (runs blddemo clean -q, validates NK.bin, emits EDSA1EXE.BIN)
python tools\build_bsp.py --design BrainBringup --config Retail
```

## Hardware Safety Design

- **Internal eMMC (`SSP0`) Untouched**: `SDHC1` (`Index=1`) is never registered; Storage Manager `AutoPart=0`, `AutoFormat=0`, `DisableAutoFormat=1`, `DisableFormat=1` are enforced across `SDMemory` and `MMC` profiles.
- **LPDDR / PMU Safety**: PDK1_9's `oal_power_mx28_fsl_v2_pdk1_9.lib` (DDR2/PMU rewrite) is strictly excluded; EBOOT's LPDDR, voltage rails, PLLs, and RTC persistent flags are preserved untouched.
- **ICOLL Safety**: Clean-room MIT ICOLL + PINCTRL GPIO interrupt controller fixes PDK1_9's secondary GPIO `LEVELACK` hang bug.
- **No-UART / No-JTAG Early Console**: `BrainEarlyLcd` renders `OALMSG`/`RETAILMSG` boot telemetry and `bringup_diag.exe` output directly onto PW-SH1's EBOOT-initialized 800×480 RGB565 LCD without touching 1.8V pads or panel reset.

## License

MIT License — see [LICENSE](LICENSE).
