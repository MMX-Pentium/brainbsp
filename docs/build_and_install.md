# Build & Installation Guide (`BRAINMX28` v0.4)

This guide covers setting up the build host, clean-deploying the MIT BSP overlay into `C:\WINCE600`, building both `BrainBringup` and `BrainDesktop`, installing `EDSA1EXE.BIN` onto an external microSD card, and recovering to the stock SHARP OS.

---

## 1. Host Prerequisites

Verified reference build host:
- **OS**: Windows 10 (x64)
- **IDE / SDK**: Visual Studio 2005 + Windows Embedded CE 6.0 Platform Builder (**SP1 + R2 + R3**, ARMV4I architecture) installed at `C:\WINCE600`
- **CE 6.0 Japanese Pack** (required for `BrainDesktop`): Locale `0411`, `msgothic_1_70.ac3` (`SYSGEN_FONTS_MSGOTHIC_1_70`), and Japanese IME 3.1 (`SYSGEN_IMEJPN`)
- **NXP / Freescale i.MX28 EVK BSP (`PDK1_9`)** installed locally under:
  - `C:\WINCE600\PLATFORM\iMX28-EVK-PDK1_9`
  - `C:\WINCE600\PLATFORM\COMMON\SRC\SOC\COMMON_FSL_V2_PDK1_9`
  - `C:\WINCE600\PLATFORM\COMMON\SRC\SOC\MX28_FSL_V2_PDK1_9`
- **Python**: Python 3.10+ on `PATH`

---

## 2. Clean Deployment into `C:\WINCE600`

All edits live in this repository (SSOT). Do not edit deployed files under `C:\WINCE600\PLATFORM\BRAINMX28` directly.

```powershell
# Verify host tooling and unit tests first
python tools\check_nkbin.py --self-test
python tools\test_kbd_proto.py

# Clean-deploy the 34-file local EVK allowlist + MIT BRAINMX28 overlay + OSDesigns
python tools\deploy_bsp.py --clean
```

`deploy_bsp.py` performs the following checks automatically:
1. Verifies `C:\WINCE600` and all required NXP PDK1_9 directories exist.
2. Copies only the explicit safe allowlist of non-board-specific glue files from `C:\WINCE600\PLATFORM\iMX28-EVK-PDK1_9`.
3. Overlays every MIT-licensed file from `PLATFORM\BRAINMX28` on top.
4. Syncs `OSDesigns\BrainBringup` and `OSDesigns\BrainDesktop` into `C:\WINCE600\OSDesigns\`.
5. Runs post-deploy safety assertions (blocks `SDHC1`, `SSP0` tokens, `GPMI_D04..D07`, `AutoFormat=1`, `oal_power_*`, `oal_intr_mx28`, `HW_RTC_PERSISTENT0`, `ENABLE_WATCH_DOG`, `HW_POWER_5VCTRL`, `CHARGE_4P2_ILIMIT`, `USB1`/`UTMI1`, EVK USB GPIOs, `wavedev2_sgtl5000`, CR/LF in `.lnk` shortcuts, and forbidden EVK files).

---

## 3. Building OS Images (CLI)

On 64-bit Windows, Platform Builder's AnyCPU `pbxmlutils.exe` fails to find 32-bit registry keys when run directly from a 64-bit shell. `tools/build_bsp.py` avoids this by parsing `.pbxml` directly, initializing `wince.bat` with `PBWORKSPACE` unset, and invoking **`blddemo clean -q`** (or **`blddemo -qbsp`** for fast BSP-only rebuilds).

> **Safety warning**: Never run bare `blddemo` without `-q` or `-qbsp` — it attempts to recompile `C:\WINCE600\PUBLIC\*`.

### Full Clean Build (First Build or After `.pbxml` / SYSGEN Changes)

```powershell
# Minimal kernel / OAL bringup image (~1.3 MiB)
python tools\build_bsp.py --design BrainBringup --config Retail

# Full Japanese desktop + input + external microSD + USB + ActiveSync + IE/.NET CF 3.5 image (~27 MiB)
python tools\build_bsp.py --design BrainDesktop --config Retail
```

### Fast Incremental BSP Rebuild (~25 seconds)

After modifying only BSP OAL, drivers, `.reg`, `.bib`, or test apps (without changing `.pbxml` SYSGEN features):

```powershell
python tools\build_bsp.py --design BrainDesktop --config Retail --quick-bsp
```

### Optional Diagnostic Verifier Apps

`BrainDesktop` boots cleanly to the Japanese desktop by default in `v0.4` with persistent Hive-Based Registry and user Shell Folders under `\Storage Card\System\`, hardware RTC, read-only PMU battery monitor, PWM backlight control, lid/tablet hinge sensor control, USB0 Function (RNDIS + ActiveSync default, switchable to USB Serial / Mass Storage / USB Host + UAC1 USB Audio via **Start -> Programs -> `Brain USB Audio`**). Note: when upgrading from `v0.2` to `v0.3`/`v0.4`, delete or rename `\Storage Card\System\system.hv` once so the newer ROM registry keys are populated into the Hive. To enable one of the built-in interactive diagnostic apps on boot (`Launch95` / `Launch96` / `Launch97`), select it in the Platform Builder Catalog under `Device Drivers\Diagnostics` (or add the item under `<FeatureCollection Name="BspFeatures">` in `BrainDesktop.pbxml`):
- `BSP_BRAIN_M4_TEST=1` -> `m4_disp_test.exe` (800×480 display geometry/color verifier)
- `BSP_BRAIN_M5_TEST=1` -> `m5_input_test.exe` (I²C1 keyboard, touch pad, IME 3.1, calibration verifier)
- `BSP_BRAIN_M6_TEST=1` -> `m6_sd_test.exe` (external microSD store isolation, read/write, and OAL ring log verifier)

### Editing & Building OS Designs in Visual Studio 2005 Platform Builder GUI

After running `tools\deploy_bsp.py`, you can open and customize `C:\WINCE600\OSDesigns\BrainDesktop\BrainDesktop.sln` (or `BrainBringup.sln`) directly in Visual Studio 2005 Platform Builder:
- Select configuration **`SHARP Brain PW-SH1 iMX28 ARMV4I Release`** (or `Debug`) and toggle OS/BSP features directly in **Catalog Items View** (`Third Party -> BSP -> SHARP Brain PW-SH1 iMX28: ARMV4I`).
- When creating a brand-new OS Design via `File -> New -> Project -> Platform Builder for CE 6.0 -> OS Design`, choose **`SHARP Brain PW-SH1 iMX28: ARMV4I`** and check the desired PW-SH1 drivers under `Third Party -> BSP -> SHARP Brain PW-SH1 iMX28: ARMV4I` in Catalog Items View (`BRAINMX28.bat` keeps hardware safety guards enabled while leaving individual BSP drivers toggleable via the Catalog).
- For smaller Release images, unchecking `Enable KITL (no IMGNOKITL)` and `Enable Kernel Debugger (no IMGNODEBUGGER)` in `Project Properties -> Configuration Properties -> Build Options` is recommended (a safe no-op `kitl.dll` stub is also built so default VS2005 GUI builds succeed out of the box).
- After VS2005 builds `nk.bin` (which uses cached VA `0x80200000`), convert and validate it for PW-SH1 stock EBOOT (`0xA0200000`) using:
  ```powershell
  python tools\check_nkbin.py <RelDir>\nk.bin --shift-uncached --out <out_dir>\EDSA1EXE.BIN
  ```

---

## 4. Build Outputs & microSD Installation

Each successful build runs `tools/check_nkbin.py` to verify the WinCE `.bin` structure, record checksums, physical memory span, reserved-region non-overlap, and entry address, and emits two output directories under `out\<Design>\` (outside the Git repository):

| Output File | Header VA | Target Bootloader Usage |
|---|---|---|
| `out\<Design>\sd_a0\EDSA1EXE.BIN` | `0xA0200000` (uncached VA) | **Use this for PW-SH1 stock SHARP EBOOT** |
| `out\<Design>\sd\EDSA1EXE.BIN` | `0x80200000` (cached VA) | Standard CE `romimage` VA reference |
| `out\<Design>\sd_a0\manifest.json` | — | Build timestamp, SHA-256, PA span, record count |

### Installing onto PW-SH1
1. Use a dedicated FAT32-formatted microSD card (keep a backup copy of any existing files).
2. Copy `out\BrainDesktop\sd_a0\EDSA1EXE.BIN` to the **root directory** of the microSD card as `EDSA1EXE.BIN`.
3. Insert the microSD card into the PW-SH1 external microSD slot.
4. Power on (or press the rear Reset button): stock EBOOT loads `EDSA1EXE.BIN` into RAM (`PA 0x40200000`) and boots Windows Embedded CE 6.0.

### Returning to Stock SHARP OS
1. Power off the device and remove the test microSD card.
2. Power on normally: stock SHARP OS boots untouched from internal eMMC (`SSP0`).

---

## 5. UART-less Troubleshooting

No UART or JTAG soldering is required for normal debugging:
- **Early OAL / kernel boot (`BrainBringup`)**: `BrainEarlyLcd` draws every `OALMSG`/`RETAILMSG` line directly onto PW-SH1's 800×480 LCD before GWES starts.
- **After GWES starts (`BrainDesktop`)**: All kernel and driver `RETAILMSG` output continues to be captured in the 28 KiB uncached RAM ring buffer (`PA 0x400F9000`) and can be read from user-mode via the read-only OAL IOCTL `IOCTL_BRAIN_READ_RINGLOG` (displayed in `m6_sd_test.exe`).
- **Optional DUART mirror**: Output is simultaneously mirrored at `115200 8N1` (3.3V) on `TP302` (`AUART0_RTS` = `DUART_TX_0`) / `TP301` (`AUART0_CTS` = `DUART_RX_0`).
