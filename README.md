# BRAINMX28 (`v0.2`) — Clean-Room Windows Embedded CE 6.0 BSP for SHARP Brain (i.MX28)

MIT-licensed, clean-room Windows Embedded CE 6.0 BSP targeting SHARP Brain PW-Sx1 electronic dictionaries (reference hardware: **PW-SH1**, NXP i.MX28 ARM926EJ-S, 128 MiB LPDDR).

Boots directly from external microSD (`EDSA1EXE.BIN`) via the stock SHARP EBOOT bootloader into a full Japanese Windows Embedded CE 6.0 Desktop while keeping internal eMMC (`SSP0`) completely untouched.

---

## v0.2 Feature Status (Verified on PW-SH1)

| Subsystem | Status | Implementation Summary |
|---|---|---|
| Boot & Memory | **Verified** | Stock EBOOT microSD boot (`0xA0200000` XIP `EDSA1EXE.BIN`), 128 MiB LPDDR + 128 KiB OCRAM, safe `StartUp` MMU handoff |
| OAL Core & Hardware RTC | **Verified** | Clean-room MIT ICOLL + PINCTRL GPIO interrupt controller (fixes PDK1_9 `LEVELACK` hang), TIMROT0 12 MHz timer, safe persistent hardware RTC (`HW_RTC_SECONDS` only, `HW_RTC_PERSISTENT0` untouched), safe CPU 454.7 MHz / HBUS 151.6 MHz boost, safe `OEMPowerOff` stub, read-only `IOCTL_BRAIN_READ_RINGLOG` |
| Early Console / Serial | **Verified** | UART-less 800×480 early LCD console (`BrainEarlyLcd`), 28 KiB RAM ring log, DUART on `AUART0_RTS`/`CTS` (`TP302`/`TP301`) |
| Display (800×480) | **Verified** | Clean-room MIT 16-bit 8080-MPU GPE driver (`ddi_brain_lcd.dll`), cached DMA framebuffer + ILI9805 `0x2B`/`0x2C` dirty-row partial transfer, 1.8V pads & panel reset preserved |
| Backlight (`BKL1:`) | **Verified** | Clean-room MIT `backlight_brain.dll` (`PWM_0` on `AUART1_RX` + `GPIO3_5` enable, preserves EBOOT PWM period) + Control Panel brightness applet (`AdvBacklight.dll`) |
| Battery & AC/5V (`BAT1:`) | **Verified** | Clean-room strictly read-only PMU monitor (`battdrvr.dll` via CE 6.0 `battdrvr_mdd.lib`): reads `HW_POWER_BATTMONITOR` & `HW_POWER_STS` with zero PMU/LRADC writes |
| Japanese Desktop & IME | **Verified** | Standard Shell, Japanese locale `0411`, `msgothic_1_70.ac3` (2.45 MiB) + 256 KiB glyph cache, Japanese IME 3.1 (`SYSGEN_IMEJPN`), WordPad, Command Prompt |
| Keyboard (I²C1) | **Verified** | `I2C2:` (`PWM0`/`PWM1`, 3.3V) + clean-room `kbd_brain.dll` (`BKB1:`, `0x28`, `GPIO4_2` IRQ) + `KbdNopJpn2.dll`; full QWERTY, Symbol (`0x19`) number/symbol layer, IME toggle (`Memo` or `Symbol+Fn`), `HOME` -> Start |
| Touchscreen & Bezel Keys | **Verified** | Clean-room single-IRQ 4-wire LRADC driver (`touch_brain_lradc.c`) with PW-SH1 calibrated defaults + 7 right-hand bezel touch soft-buttons (`HOME`, `大`, `小`, `決定`, `戻る`, `ツール`, `操作機能`) |
| External microSD (`SSP1`) | **Verified** | 4-bit `SDHC2` (`Index=2`, `GPMI_D00..D03`, `GPIO2_21` Active-Low power), in-spec 144 MHz SSP1 clock (`REF_IO0=432 MHz`), Boot Phase 1 sync wait, software hot-plug polling (`CMD13` / `CMD0+CMD8/CMD55/CMD1`), multi-layer internal eMMC (`SSP0`) isolation |
| Persistent Hive & User Storage | **Verified** | Hive-Based Registry (`\Storage Card\System\system.hv`, `Profile\default\user.hv`, `default.vol`) and persistent Shell Folders (`My Documents`, `Favorites`, `Application Data`, `Program Files`, `Recent`, `StartUp`) initialized safely at boot (`brain_userdir.exe`) |

### Out of Scope for v0.2 (Future Work — v0.3+)
- USB Host / Function (`USB0`)
- Audio (`I2C0` SGTL5000 + `SAIF0`/`SAIF1` with clean-room PW-SH1 board glue avoiding `GPMI_D00` SD conflict)
- Hinge/lid power transitions and suspend/resume (`OEMPowerOff`)

---

## Distribution & Licensing Model

This repository contains **only original MIT-licensed source code, OS Design definitions, clean-room documentation, and build/validation tools**. It intentionally does **not** redistribute any Microsoft CE 6.0 EULA files, Freescale/NXP PDK1_9 source files, GPL-licensed code, SHARP firmware binaries, or prebuilt OS images.

### Prerequisites on Your Build Host (Windows)
1. Visual Studio 2005 + Windows Embedded CE 6.0 Platform Builder (**SP1 + R2 + R3**, ARMV4I, Japanese `0411` locale & IME 3.1 for `BrainDesktop`) installed at `C:\WINCE600`
2. NXP/Freescale i.MX28 EVK CE 6.0 BSP (`PDK1_9`: `iMX28-EVK-PDK1_9`, `COMMON_FSL_V2_PDK1_9`, `MX28_FSL_V2_PDK1_9`)
3. Python 3.10+

`tools/deploy_bsp.py` copies only an explicit 34-file safe allowlist of boilerplate/SoC-glue files from your local `C:\WINCE600\PLATFORM\iMX28-EVK-PDK1_9`, overlays `PLATFORM/BRAINMX28` on top, and enforces automated post-deploy hardware-safety checks before any build runs.

---

## Quick Start

```powershell
# 1. Run host unit tests (BIN validator & keyboard protocol decoder)
python tools\check_nkbin.py --self-test
python tools\test_kbd_proto.py

# 2. Clean-deploy local EVK allowlist + MIT BRAINMX28 overlay into C:\WINCE600
python tools\deploy_bsp.py --clean

# 3. Clean-build BrainBringup (minimal OAL + early LCD console + bringup_diag)
python tools\build_bsp.py --design BrainBringup --config Retail

# 4. Clean-build BrainDesktop (Japanese CE 6.0 GUI + keyboard + touch + external microSD)
python tools\build_bsp.py --design BrainDesktop --config Retail
```

Copy the generated `out\BrainDesktop\sd_a0\EDSA1EXE.BIN` (`0xA0200000` uncached-VA layout required by PW-SH1 EBOOT) to the root directory of a FAT32-formatted external microSD card, insert it into the PW-SH1, and press Reset / Power. Removing the microSD card boots the stock SHARP OS normally.

> **Important**: Never run bare `blddemo` without `-q` or `-qbsp` (doing so recompiles `C:\WINCE600\PUBLIC\*`). Always use `tools/build_bsp.py` (which uses `blddemo clean -q` / `blddemo -qbsp`) or the Platform Builder IDE.

---

## Hardware Safety Design

- **Internal eMMC (`SSP0`) Strict Isolation**:
  - Compile-time `!ERROR` abort if `BSP_SSP1_SDHC=1` in `SRC/DRIVERS/SDHC/sources`.
  - Deploy-time AST/text safety scan (`tools/deploy_bsp.py`) blocks `SDHC1`, `DDK_IOMUX_SSP0_*`, `CSP_BASE_REG_PA_SSP0`, `DDK_IOMUX_SSP1_D4..D7`, `AutoFormat=1`, `AutoPart=1`, `oal_power_*`, `oal_intr_mx28`, `HW_RTC_PERSISTENT0`, and `ENABLE_WATCH_DOG`.
  - Runtime `SHC_Init=BrainShcInit` gate rejects any registry instance with `Index != 2` before PDK1_9 `SHC_Init()` / `SDInitialize()` can map or ungate `SSP0`.
  - Storage Manager `AutoPart=0`, `AutoFormat=0`, `DisableAutoFormat=1`, `DisableFormat=1` are set on all `SDMemory` and `MMC` keys (`FATFS` and `EXFAT`).
- **Electrical / Memory / PMU Protection**:
  - PDK1_9 `oal_power_mx28_fsl_v2_pdk1_9.lib` (DDR2/PMU rewrite) is excluded. EBOOT's LPDDR timings, PMU voltage rails, PLL0, LCD 1.8V pads, and RTC persistent registers remain untouched.
  - All IOMUX pad voltage calls specify explicit `1V8` or `3V3` (never `DDK_IOMUX_PAD_VOLTAGE_RESERVED`, which aliases `0 == 1V8`).

---

## Documentation

- [Build & Installation Guide](docs/build_and_install.md)
- [PW-SH1 Hardware Specification & Source Attribution](docs/hardware_spec_sources.md)
- [v0.2 Verification & Acceptance Checklist](docs/verification_checklist.md)

## License

MIT License — see [LICENSE](LICENSE).
