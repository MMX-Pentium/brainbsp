# Verification & Acceptance Checklist (`BRAINMX28` v0.4)

This checklist defines the automated host checks and real-hardware verification criteria for `v0.4` on **SHARP Brain PW-SH1**.

---

## 1. Automated Host & Build Gates

| Check | Command | Pass Criterion | v0.4 Status |
|---|---|---|---|
| BIN validator self-test | `python tools\check_nkbin.py --self-test` | Valid fixture PASS + overlapping/corrupt fixtures rejected | PASS (7/7) |
| Keyboard & hinge unit test | `python tools\test_kbd_proto.py` | 14/14 cases PASS (press/release, multi-key, `Symbol` layer, lid close/open, 360° tablet lock, power failsafe, `HingeControlEnable=0`) | PASS (14/14) |
| Clean BSP deploy & safety scan | `python tools\deploy_bsp.py --clean` | 34 EVK allowlist + MIT overlay synced; all forbidden file/token checks PASS | Verified in M7 |
| Clean `BrainBringup` Retail build | `python tools\build_bsp.py --design BrainBringup --config Retail` | `blddemo clean -q` exits 0; `check_nkbin.py` PASS for `sd/` & `sd_a0/` | Verified in M7 |
| Clean `BrainDesktop` Retail build | `python tools\build_bsp.py --design BrainDesktop --config Retail` | `blddemo clean -q` exits 0; `check_nkbin.py` PASS for `sd/` & `sd_a0/`; `sdhc.dll` exports `SHC_Init=BrainShcInit` & `SHC_Deinit=BrainShcDeinit` | Verified in M7 |
| Registry eMMC guardrail check | Inspect `reginit.ini` | `SDHC1` absent; `SDHC2` (`Index=2`) present; all 6 `SDMemory`/`MMC` keys enforce `AutoPart=0`, `AutoFormat=0`, `DisableAutoFormat=1`, `DisableFormat=1` | Verified in M7 |
| Pure-ASCII & IP audit | Source scan on `PLATFORM/BRAINMX28/**` and full `src/` | 0 non-ASCII bytes in BSP sources; 0 Microsoft/NXP/GPL/SHARP source or binary artifacts | Verified in M7 |

---

## 2. Real-Hardware Verification Matrix (SHARP Brain PW-SH1)

| Milestone | Test Scenario | Pass Criterion | PW-SH1 Result |
|---|---|---|---|
| **M0 / M2 / M3** | Boot `BrainBringup` (`sd_a0\EDSA1EXE.BIN`) | Early LCD console logs `StartUp` -> `OEMInit` -> `TIMROT0` -> `bringup_diag.exe` (`RAMFS=PASS`, `THREAD=PASS`, >60s tick stability); no 4.5s WDOG reset | **PASS** |
| **M4** | Boot `BrainDesktop` (800×480 8080-MPU GPE + Standard Shell) | Correct geometry, RGB/BGR color order, crisp Japanese desktop rendering, fast window redraw & drag | **PASS** |
| **M5 (Keyboard)** | Physical I²C1 keyboard & `Symbol` layer | Alphanumerics, arrows, Enter/Esc/Backspace/Shift/Ctrl/Alt, `Symbol` (`0x19`) numbers/symbols, `HOME` -> Start menu, no stuck keys, zero CPU busy-spin | **PASS** |
| **M5 (Japanese & IME)** | Japanese `0411` + `msgothic_1_70.ac3` + IME 3.1 | Japanese UI/text renders crisply; `Memo` or `Symbol+Fn` toggles IME 3.1; hiragana -> kanji conversion & commit work in Edit control and WordPad | **PASS** |
| **M5 (Touch & Bezel)** | 4-wire LRADC touch + right-hand bezel keys | Accurate calibrated touch across 800×480 screen; `TouchCalibrate` works; all 7 right-hand bezel touch buttons (`HOME`, `大`, `小`, `決定`, `戻る`, `ツール`, `操作機能`) trigger expected actions | **PASS** |
| **M6 (eMMC Isolation)** | `FindFirstStore()` & `HKLM\Drivers\Active` | Exactly **1** store (`DSK1:` / `\Storage Card`) exposed; internal eMMC (`SSP0` / `SDHC1`) completely absent | **PASS** |
| **M6 (SD Read/Write)** | Full `EDSA1EXE.BIN` read verify + 64 KiB write/readback/delete | 100% consistent `PASS`, matching `FNV32` checksum across repeated runs, clean temp-file cleanup | **PASS** |
| **M6 (SD Hot-Plug)** | Unplug microSD (~2s) -> Rescan -> Reinsert (~2s) -> Rescan -> R/W | Unmounts cleanly on removal (`NONE detected`), remounts automatically on reinsertion, and passes R/W again | **PASS** |
| **v0.2 (SD Hive & UserDirs)** | Boot `BrainDesktop` with `SYSGEN_FSREGHIVE=1`, `BSP_BRAIN_SD_HIVE=1`, `BSP_BRAIN_SD_USERDIR=1` | `\Storage Card` mounts in Boot Phase 1 with Storage Card drive icon; `\Storage Card\System\{system.hv, Profile\default\user.hv, My Documents, ...}` created and registry/user files persist across reboot | **PASS** |
| **v0.2 (HW RTC)** | Set date/time -> cold reboot -> check taskbar clock | `HW_RTC_SECONDS` persists across reboot without touching `HW_RTC_PERSISTENT0` | **PASS** |
| **v0.2 (Battery `BAT1:`)** | Check taskbar battery/AC status & Power Control Panel | Main 1S Li-Ion battery level and 5V/charging status reported accurately; no bogus backup battery low warning | **PASS** |
| **v0.2 (Backlight `BKL1:`)** | Adjust brightness via Control Panel Display -> Backlight -> Advanced (`AdvBacklight.dll`) | Smooth live PWM brightness adjustment on `PWM_0` + `GPIO3_5`; setting persists across reboot via SD Hive | **PASS** |
| **v0.3 (USB0 RNDIS & ActiveSync)** | Default `RNDIS` mode connected to Windows 10/11 PC (`InternetSharing=1`, `Class E0/01/03`) | Auto-binds Windows `wceisvista.inf` (RNDIS network adapter, not `usbser.inf`); ActiveSync (`repllog`/`rapisrv`) connects cleanly | **PASS** |
| **v0.3 (USB0 Serial & Mode Switcher)** | Start -> Programs -> `Brain USB Audio` (`brain_usbmode.exe`); switch modes & reboot | Shortcut launches cleanly; Hive mode switch persists across `POWER_STATE_RESET`; `Serial_Class` enumerates cleanly | **PASS** |
| **v0.3 (USB Mass Storage Driver)** | Switch to `Mass_Storage_Class` (`usbmsfn.dll`, no disk bound by default) | Enumerates in Device Manager as USB Mass Storage Device without touching internal eMMC or corrupting active SD Hive | **PASS** |
| **v0.3 (Internal eMMC `DSK9:`)** | Boot `BrainDesktop` with `emmc_brain.dll` (`SSP0`, `Order=0x30`, `Index=9`); inspect via `brain_usbmode.exe` `eMMC/Storage Info` | `DSK9:` initializes 7456 MiB eMMC (4-bit, 24 MHz, sector-mode), reads MBR/BCB/OS sectors accurately, exposes `Part00..Part02` via `mspart.dll` without disturbing `DSK1:` SD Hive or auto-formatting stock SHARP partitions | **PASS** |
| **v0.3 (USB0 Host & UAC1 Audio)** | Switch to USB Host + externally powered OTG hub + HID / USB Storage / UAC1 DAC | `hcd_hsotg.dll` + `usbaudio_brain.dll` (`WAV1:`) + 440 Hz tone test | **Pending** *(awaiting self-powered OTG hub)* |
| **v0.4 (VS2005 GUI & Expanded Desktop)** | Open `BrainDesktop.sln` in Visual Studio 2005 PB GUI, edit Catalog items, build & boot | `PBCommon.xsd` / `PbcXml600.xsd` 0 errors; GUI build boots PW-SH1 with .NET CF 3.5, IE, CEPlayer, AYGShell, XP Skin, CAB installer | **PASS** |
| **v0.4 (Lid & Tablet Hinge Sensor)** | Close lid -> verify screen/backlight off & input locked -> reopen; fold 360° -> verify keyboard locked while touch remains active | Backlight turns completely off on lid close (`0x8E -> 0x86 -> 0x8C`), resumes immediately on open (`0x8D -> 0x8F -> 0x87`); physical keyboard locks cleanly in 360° tablet mode | **PASS** |
| **Safety Gate** | Power off -> remove microSD -> Power on | Stock SHARP OS boots normally with internal eMMC intact | **PASS** |

---

## 3. Recommended v0.1 Release Endurance Sign-Off (Target Device)

When validating a freshly built `v0.1` `BrainDesktop` `sd_a0\EDSA1EXE.BIN` on a PW-SH1 unit:
1. **Consecutive Boot Stability**: Cold-boot `BrainDesktop` from external microSD 10 consecutive times (verify clean desktop every boot, no hangs).
2. **Endurance Run**: Operate desktop, WordPad + Japanese IME input, touch/bezel buttons, and `\Storage Card` file access intermittently over 30 minutes (verify responsiveness and zero leaks/freezes).
3. **Stock OS Recovery**: Power off, remove microSD, and confirm normal stock SHARP OS boot.
