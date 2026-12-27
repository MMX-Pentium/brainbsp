# BRAINMX28 (`v0.4`) — Windows Embedded CE 6.0 BSP for SHARP Brain (i.MX28)

Independent, MIT-licensed Windows Embedded CE 6.0 BSP targeting SHARP Brain PW-Sx1 electronic dictionaries (reference hardware: **PW-SH1**, NXP i.MX28 ARM926EJ-S, 128 MiB LPDDR).

Boots directly from external microSD (`EDSA1EXE.BIN`) via the stock SHARP EBOOT bootloader into a full Japanese Windows Embedded CE 6.0 Desktop with Visual Studio 2005 Platform Builder GUI-editable OS Designs, lid/tablet hinge sensor control, external microSD Hive persistence, USB0 Function/ActiveSync/Host, UAC1 USB Audio, and optional surface-protected internal eMMC block access (`DSK9:`).

---

## v0.4 Feature Status (Verified on PW-SH1)

| Subsystem | Status | Implementation Summary |
|---|---|---|
| Boot & Memory | **Verified** | Stock EBOOT microSD boot (`0xA0200000` XIP `EDSA1EXE.BIN`), 128 MiB LPDDR + 128 KiB OCRAM, safe `StartUp` MMU handoff |
| OAL Core & Hardware RTC | **Verified** | Independent ICOLL + PINCTRL GPIO interrupt controller (fixes PDK1_9 `LEVELACK` hang), TIMROT0 12 MHz timer, safe persistent hardware RTC (`HW_RTC_SECONDS` only, `HW_RTC_PERSISTENT0` untouched), safe CPU 454.7 MHz / HBUS 151.6 MHz boost, safe `OEMPowerOff` stub, read-only `IOCTL_BRAIN_READ_RINGLOG` |
| Early Console / Serial | **Verified** | UART-less 800×480 early LCD console (`BrainEarlyLcd`), 28 KiB RAM ring log, DUART on `AUART0_RTS`/`CTS` (`TP302`/`TP301`) |
| Display (800×480) | **Verified** | 16-bit 8080-MPU GPE driver (`ddi_brain_lcd.dll`), cached DMA framebuffer + ILI9805 `0x2B`/`0x2C` dirty-row partial transfer, `SETPOWERMANAGEMENT` & lid-closed DMA pause/resume, 1.8V pads & panel reset preserved |
| Backlight (`BKL1:`) | **Verified** | `backlight_brain.dll` (`PWM_0` on `AUART1_RX` + `GPIO3_5` enable, preserves EBOOT PWM period, forces PWM_0 LOW on `D4` off) + Control Panel brightness applet (`AdvBacklight.dll`) |
| Battery & AC/5V (`BAT1:`) | **Verified** | Strictly read-only PMU monitor (`battdrvr.dll` via CE 6.0 `battdrvr_mdd.lib`): reads `HW_POWER_BATTMONITOR` & `HW_POWER_STS` with zero PMU/LRADC writes |
| Japanese Desktop & IME | **Verified** | Standard Shell + AYGShell + XP Skin, Japanese locale `0411`, `msgothic_1_70.ac3` (AC3 font compression, 256 KiB glyph cache), Japanese IME 3.1 (`SYSGEN_IMEJPN`), WordPad, Command Prompt, IE (`iesample`), Windows Media Player (`ceplayer`), .NET CF 3.5, DirectDraw / Direct3D Mobile, CAB Installer (`wceload`), Solitaire / FreeCell |
| Keyboard & Hinge Sensor (I²C1) | **Verified** | `I2C2:` (`PWM0`/`PWM1`, 3.3V) + `kbd_brain.dll` (`BKB1:`, `0x28`, `GPIO4_2` IRQ) + `KbdNopJpn2.dll`; full QWERTY, Symbol (`0x19`) number/symbol layer, IME toggle (`Memo` or `Symbol+Fn`), `HOME` -> Start; decodes MCU hinge switches (`0x86`–`0x8F`) for lid-closed backlight OFF / LCD DMA pause / key+touch lock and 360° tablet-mode physical keyboard lock (`HingeControlEnable=1`) |
| Touchscreen & Bezel Keys | **Verified** | Single-IRQ 4-wire LRADC driver (`touch_brain_lradc.c`) with PW-SH1 calibrated defaults, lid-closed input lock (zero IRQ storm), and 7 right-hand bezel touch soft-buttons (`HOME`, `大`, `小`, `決定`, `戻る`, `ツール`, `操作機能`) |
| External microSD (`SSP1`) | **Verified** | 4-bit `SDHC2` (`Index=2`, `GPMI_D00..D03`, `GPIO2_21` Active-Low power), in-spec 144 MHz SSP1 clock (`REF_IO0=432 MHz`), Boot Phase 1 sync wait, software hot-plug polling (`CMD13` / `CMD0+CMD8/CMD55/CMD1`); `sdhc.dll` strictly rejects `Index != 2` |
| Internal eMMC (`SSP0` / `DSK9:`) | **Verified (block/MBR)** | Standalone PIO block driver (`emmc_brain.dll`, `Order=0x30` Boot Phase 2, `Index=9` -> `DSK9:`, `Profile="InternalEMMC"`, 4-bit 24 MHz, >2 GiB `EXT_CSD` sector mode). Surface-protected via `MountSystem=1`, `MountAsBootable=0`, `AutoPart=0`, `AutoFormat=0`, `DisableFormat=1`, `IOCTL_DISK_FORMAT_MEDIA` refusal, and immutable Sector 0 (in-RAM MBR normalization for SHARP `boot=0x02` entries). Note: stock PW-SH1 proprietary NAND layout (`P0` LBA `198912` all-zero first sector) is left untouched (`ERROR_BAD_FORMAT`, never auto-formatted) |
| Persistent Hive & User Storage | **Verified** | Hive-Based Registry (`\Storage Card\System\system.hv`, `Profile\default\user.hv`, `default.vol`) and persistent Shell Folders (`My Documents`, `Favorites`, `Application Data`, `Program Files`, `Recent`, `StartUp`) initialized safely at boot (`brain_userdir.exe`) |
| USB0 Function (RNDIS / ActiveSync / Serial / MSC) | **Verified** | `USB0` PHY/clock/board glue (`usbclock_brain.c`, `usbutils_brain.c`, `usbfn.dll` linking PDK1_9 MDD/PDD) with zero PMU/EVK-GPIO writes. RNDIS uses `InternetSharing=1` (`Class E0/01/03`) for automatic Windows 10/11 `wceisvista.inf` binding + ActiveSync (`repllog`/`rapisrv`/`cefobj`). USB Serial (`Serial_Class`) and USB Mass Storage (`usbmsfn.dll`, no disk bound by default to protect SD Hive) are switchable via `brain_usbmode.exe` |
| USB0 Host & USB Audio (UAC1) | **Implemented** *(unverified on HW pending self-powered OTG hub)* | `hcd_hsotg.dll` glue (HID keyboard/mouse + USB Storage, no VBUS boost on PW-SH1 — requires externally powered OTG hub) + USB Audio Class 1.0 playback driver (`usbaudio_brain.dll` -> dynamic `WAV1:`) + 440 Hz tone test in `brain_usbmode.exe` |
| VS2005 Platform Builder GUI | **Verified** | `BrainDesktop.sln` / `BrainBringup.sln` conform to `PBCommon.xsd` with BSP drivers exposed under `BspFeatures` so users can customize and build directly in Visual Studio 2005 GUI |

### Out of Scope for v0.4 (Known Hardware Constraints)
- **Built-in Audio (Yamaha YMU818B)**: PW-SH1 does **not** use an NXP SGTL5000 codec; its internal Yamaha YMU818B audio IC has no public datasheet. Use USB Audio Class 1.0 (`usbaudio_brain.dll`) in USB Host mode instead.
- **Stock SHARP Proprietary eMMC Volume Format**: `emmc_brain.dll` exposes the internal eMMC safely as `DSK9:` (`Profile="InternalEMMC"`) and parses standard MBR/FAT partitions, but does not implement SHARP's proprietary internal `\NAND`..`\NAND4` container format.
- **Deep suspend/resume (`OEMPowerOff`)**: Safe stub only (lid-close handles backlight OFF + LCD DMA pause + input lock safely without touching PMU/LPDDR).

---

## Prerequisites on Your Build Host (Windows)

1. Visual Studio 2005 + Windows Embedded CE 6.0 Platform Builder (**SP1 + R2 + R3**, ARMV4I, Japanese `0411` locale & IME 3.1 for `BrainDesktop`) installed at `C:\WINCE600`
2. NXP/Freescale i.MX28 EVK CE 6.0 BSP (`PDK1_9`: `iMX28-EVK-PDK1_9`, `COMMON_FSL_V2_PDK1_9`, `MX28_FSL_V2_PDK1_9`)
3. Python 3.10+

`tools/deploy_bsp.py` copies only an explicit 34-file safe allowlist of boilerplate/SoC-glue files from your local `C:\WINCE600\PLATFORM\iMX28-EVK-PDK1_9`, overlays `PLATFORM/BRAINMX28` on top, and enforces automated post-deploy hardware-safety checks before any build runs.

---

## Quick Start

```powershell
# 1. Run host unit tests (BIN validator & keyboard/hinge protocol decoder)
python tools\check_nkbin.py --self-test
python tools\test_kbd_proto.py

# 2. Clean-deploy local EVK allowlist + BRAINMX28 overlay into C:\WINCE600
python tools\deploy_bsp.py

# 3. Clean-build BrainBringup (minimal OAL + early LCD console + bringup_diag)
python tools\build_bsp.py --design BrainBringup --config Retail

# 4. Clean-build BrainDesktop (Japanese CE 6.0 GUI + keyboard/hinge + touch + external microSD)
python tools\build_bsp.py --design BrainDesktop --config Retail
```

Copy the generated `out\BrainDesktop\sd_a0\EDSA1EXE.BIN` (`0xA0200000` uncached-VA layout required by PW-SH1 EBOOT) to the root directory of a FAT32-formatted external microSD card, insert it into the PW-SH1, and press Reset / Power. Removing the microSD card boots the stock SHARP OS normally.

> **Important**: Never run bare `blddemo` without `-q` or `-qbsp` (doing so recompiles `C:\WINCE600\PUBLIC\*`). Always use `tools/build_bsp.py` (which uses `blddemo clean -q` / `blddemo -qbsp`) or the Platform Builder IDE (`C:\WINCE600\OSDesigns\BrainDesktop\BrainDesktop.sln`).

---

## Hardware Safety Design

- **Storage & Internal eMMC (`SSP0`) Guardrails**:
  - `sdhc.dll` remains strictly external microSD (`SSP1` / `Index=2`) only: compile-time `!ERROR` if `BSP_SSP1_SDHC=1`, deploy-time safety scan blocks `SDHC1` / `SSP0` / `GPMI_D04..D07` in `SRC/DRIVERS/SDHC`, and runtime `SHC_Init=BrainShcInit` rejects `Index != 2`.
  - Internal eMMC (`SSP0`) is handled separately by `emmc_brain.dll` (`BSP_BRAIN_INTERNAL_EMMC=1`, `Order=0x30` Boot Phase 2, fixed `Index=9` -> `DSK9:`) with `MountSystem=1`, `MountAsBootable=0`, `IOCTL_DISK_FORMAT_MEDIA` refusal, and immutable Sector 0 write protection so stock SHARP MBR/boot partitions stay intact.
  - Storage Manager `AutoPart=0`, `AutoFormat=0`, `DisableAutoFormat=1`, `DisableFormat=1` are enforced on all `SDMemory`, `MMC`, `InternalEMMC`, `USBHDProfile`, and `USBFDProfile` keys (`FATFS` and `EXFAT`).
  - Deploy-time static audit (`tools/deploy_bsp.py`) blocks `AutoFormat=1`, `AutoPart=1`, `oal_power_*`, `oal_intr_mx28`, `HW_RTC_PERSISTENT0`, `ENABLE_WATCH_DOG`, `HW_POWER_5VCTRL`, `CHARGE_4P2_ILIMIT`, `USB1`/`UTMI1`, EVK USB GPIOs, `wavedev2_sgtl5000`, and CR/LF in `.lnk` shortcuts.
- **Electrical / Memory / PMU Protection**:
  - PDK1_9 `oal_power_mx28_fsl_v2_pdk1_9.lib` (DDR2/PMU rewrite) is excluded. EBOOT's LPDDR timings, PMU voltage rails, PLL0, LCD 1.8V pads, and RTC persistent registers remain untouched.
  - All IOMUX pad voltage calls specify explicit `1V8` or `3V3` (never `DDK_IOMUX_PAD_VOLTAGE_RESERVED`, which aliases `0 == 1V8`).

---

## Documentation

- [Build & Installation Guide](docs/build_and_install.md)
- [PW-SH1 Hardware Specification & Source Attribution](docs/hardware_spec_sources.md)
- [v0.4 Verification & Acceptance Checklist](docs/verification_checklist.md)

---

## Licensing Scope

The MIT License applies to the original source code,
configuration files, documentation, and tools authored
for this project.

Microsoft Windows Embedded CE 6.0, Platform Builder,
Freescale/NXP BSPs, third-party libraries, and SHARP
firmware remain subject to their respective licenses.

Users must independently obtain appropriate licenses
for all required third-party components.

The deployed BSP directory contains third-party files
copied from the user's local development environment.

The MIT License does not grant redistribution rights
for those files, linked third-party components,
or generated Windows CE operating system images.

This project does not distribute prebuilt OS images
or proprietary firmware.

SHARP, Brain, Microsoft, Windows, Freescale, and NXP
are trademarks of their respective owners.
This project is independent and unaffiliated with them.

## License

MIT License — see [LICENSE](LICENSE).
