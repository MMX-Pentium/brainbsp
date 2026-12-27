# PW-SH1 Hardware Specification & Source Attribution (`v0.4`)

This document records the hardware facts, memory map, pin assignments, clocks, and protocol parameters implemented in `BRAINMX28` for the **SHARP Brain PW-SH1** (NXP i.MX28 ARM926EJ-S), together with their public/hardware-verified sources.

No source code, headers, or register initialization tables from GPL projects (`linux-brain`, `u-boot-brain`), NXP/Freescale PDK1_9, Microsoft CE 6.0, or SHARP firmware are redistributed in this repository. Original drivers and OAL modules under `PLATFORM/BRAINMX28` are authored under the MIT License (see `README.md` Licensing Scope).

---

## 1. SoC & Memory Map (Verified on PW-SH1)

- **SoC**: NXP i.MX28 (ARM926EJ-S, ARMv5TEJ, 16 KiB L1I + 16 KiB L1D)
- **DRAM**: 128 MiB LPDDR at `PA 0x40000000..0x47FFFFFF` (initialized by stock EBOOT; **never reconfigured to DDR2**)
- **OCRAM**: 128 KiB on-chip SRAM at `PA 0x00000000..0x0001FFFF`
- **EBOOT XIP Entry Convention**: `EDSA1EXE.BIN` header/records rebased to uncached VA `0xA0200000` (`Launch VA = 0xA0201000`, `PA = 0x40201000`)

| Physical Address Range | Size | Purpose | `config.bib` Type |
|---|---|---|---|
| `0x40000000 - 0x400F2FFF` | 972 KiB | Low RAM / EBOOT handoff & kernel vectors | Reserved |
| `0x400F3000 - 0x400F6FFF` | 16 KiB | Shared `DDK_CLK_CONFIG` (OAL <-> `cspddk.dll`) | `RESERVED` |
| `0x400F7000 - 0x400F7FFF` | 4 KiB | `BSP_ARGS` (zero-initialized by OAL on boot) | `RESERVED` |
| `0x400F8000 - 0x400F8FFF` | 4 KiB | `BRAIN_BOOT_STATE` telemetry snapshot | `RESERVED` |
| `0x400F9000 - 0x400FFFFF` | 28 KiB | Uncached OAL `RETAILMSG` RAM ring log | `RESERVED` |
| `0x40100000 - 0x401FFFFF` | 1 MiB | Low reserved gap below NK image | Reserved |
| `0x40200000 - 0x43FFFFFF` | 62 MiB | `NK` (`RAMIMAGE`, `AUTOSIZE=ON`, `COMPRESSION=ON`) | `RAMIMAGE` |
| `0x44000000 - 0x47DFFFFF` | 62 MiB | System `RAM` (extended dynamically by `AUTOSIZE`) | `RAM` |
| `0x47E00000 - 0x47FFFFFF` | 2 MiB | Contiguous LCD DMA framebuffer (`ddi_brain_lcd.dll`) | `RESERVED` |
| `0x00001000 - 0x00001FFF` | 4 KiB | OCRAM SDHC APBH DMA descriptor slot (`SSP1` @ `0x1200`) | On-chip SRAM |

---

## 2. Clocking & Power Observations (Verified on PW-SH1)

| Domain | Stock EBOOT State | BRAINMX28 State | Safety Invariant |
|---|---|---|---|
| `VDDD` | `TRG=28` (`1.500 V`) | Preserved untouched | Never writes PMU voltage rails |
| `PLL0` | Powered (`480 MHz`) | Preserved untouched | Verified powered before any CPU divider update |
| `EMI` (LPDDR) | Async mode (`EMI_SYNC_MODE_EN=0`, `EMIFRAC=22`) | Preserved untouched | Never touches EMI/LPDDR timing or DDR2 mode |
| `CPU` / `HBUS` | `240 MHz` / `120 MHz` (`DIV_CPU=2`) | `454.7 MHz` (`CPUFRAC=19`, `DIV_CPU=1`) / `151.6 MHz` (`HBUS=CPU/3`) when `VDDD >= 1.500 V` | 8-bit `FRAC0` byte-0 access only; verifies `VDDD`, `PLL0`, async EMI, and all `BUSY`/`STABLE` flags |
| `REF_IO0` / `SSP1` | `IO0FRAC=18` (gated), `BYPASS_SSP1=1` (XTAL 24 MHz) | `REF_IO0=432 MHz` (`IO0FRAC=20`, stably ungated), `SSP1=144 MHz` (`DIV=3`) | Strictly `<= 160 MHz` i.MX28 RM max; yields `100 kHz` / `24 MHz` / `36 MHz` SD clocks |
| `TIMROT0` | 24 MHz XTAL | `12 MHz` (`DIV=2`), `1 ms` tick (`IRQ_TIMER0 = 48`) | Independent MIT timer |
| `RTC` / `WDOG` | EBOOT state | Safe HW RTC (`HW_RTC_SECONDS` `0x80056030`, 2000-01-01 1-based day offset, `FORCE_UPDATE=bit 5`); `HW_RTC_PERSISTENT0` untouched; WDOG disabled | Prevents stock-OS persistent flag corruption |

---

## 3. Peripheral & Pin Attribution Table

| Peripheral | Base PA / IRQ | PW-SH1 Pins & Voltage | Implementation Notes | Reference Sources |
|---|---|---|---|---|
| **DUART** | `0x80074000` | `AUART0_RTS` (`0x63`, `MODE_02`, TX, `TP302`), `AUART0_CTS` (`0x62`, `MODE_02`, RX, `TP301`), 3.3V | Avoids EVK `PWM0`/`PWM1` (which conflict with PW-SH1 I²C1 keyboard) | i.MX28 RM; Brainux `imx28-brain.dtsi` & `pwsh1/iomux.c`; real-HW verified |
| **ICOLL + GPIO** | `0x80000000` / `0x80018000` | 128 primary IRQs + 160 GPIO IRQs (`Banks 0..4`) | Independent `oal_intr_brain.c`: saves primary IRQ priority before GPIO translation for safe `LEVELACK`; supports multi-IRQ `OAL_INTR_TRANSLATE` | i.MX28 RM Ch. 5 & 9; real-HW verified |
| **LCD (ILI9805)** | `0x80030000` (`LCDIF`), `APBH CH13` | `LCD_D0..D15`, `RD_E`, `WR_RWN`, `RS`, `CS`, `LCD_RESET` (`0x7E`): **all 1.8V**; enable GPIOs `0_26` (1.8V), `0_27` (3.3V), `4_16` (1.8V) | 16-bit 8080 System/MPU (DBI Type B), 800×480 RGB565 (panel transposed/BGR configured by EBOOT). Preserves EBOOT init & 1.8V pads; dirty-row `0x2B`/`0x2C` DMA with `CacheRangeFlush`; supports `SETPOWERMANAGEMENT` & lid-closed DMA pause | i.MX28 RM Ch. 33; ILI9805 datasheet; Brainux `imx28-pwsh1.dts`; real-HW verified |
| **Backlight** | `0x80064000` (`PWM`) | `AUART1_RX` (`PWM_0`, `0x64`, `MODE_02`), `AUART1_TX` (`GPIO3_5`, `0x65`, Active High), 3.3V | `backlight_brain.dll` (`BKL1:`) + `AdvBacklight.dll`: preserves EBOOT PWM period (`PERIOD0=499`, `CDIV=1`, 24 kHz measured on PW-SH1), forces PWM_0 LOW on `D4` off, responds to `BackLightChangeEvent` & `IOCTL_POWER_*`; never touches EVK `PWM_CHANNEL_2` | i.MX28 RM Ch. 26; Brainux `imx28-brain.dtsi`; real-HW verified |
| **Battery / PMU** | `0x80044000` (`POWER`) | Read-only `HW_POWER_STS` (`+0xC0`) & `HW_POWER_BATTMONITOR` (`+0xE0`, 8 mV/LSB) | Strictly read-only `battdrvr.dll` (`BAT1:`) via CE 6.0 `battdrvr_mdd.lib`: reports 1S Li-Ion voltage/percentage, AC/5V (`VDD5V_GT_VDDIO`/`VBUSVALID0`), charging (`CHRGSTS`), `BackupBatteryFlag=BATTERY_FLAG_UNKNOWN`. Zero PMU/LRADC writes | i.MX28 RM Ch. 11; real-HW verified |
| **Keyboard MCU & Hinge Sensor** | `0x8005A000` (`I2C1` -> CE `I2C2:`), `IRQ_I2C1_DMA=69`, `IRQ_I2C1_ERROR=110`, `IRQ_GPIO4_PIN2` | `PWM0` (`0x70`, `I2C1_SCL_1`, `MODE_01`, **3.3V**), `PWM1` (`0x71`, `I2C1_SDA_1`, `MODE_01`, **3.3V**), IRQ `GPIO4_2` (High-level) | 7-bit slave `0x28`, command `0x04` 2-byte read (`[count, ev1]` + optional `[ev2, ev3]`, max 3 events); bit 6 = release, bit 7 = switch (`code=(raw>>1)&0x1F`, `on=(raw&1)==0`: `3`=TO_TABLET, `5`=USB_VBUS, `6`=FULLY_TRANSFORMED, `7`=TO_CLOSED). Verified PW-SH1 close sequence `0x8E -> 0x86 -> 0x8C`, open `0x8D -> 0x8F -> 0x87`. Coordinates lid-closed backlight OFF (`BKL1:` `D4`), LCD DMA pause & touch lock (`BrainLidClosedEvent` / `BrainLidWakeEvent`), and 360° tablet-mode physical keyboard lock. Uses `KbdNopJpn2.dll` + `keybd_event()` | i.MX28 RM Ch. 27; Brainux `imx28-pwsh1.dts` & keyboard/switch protocol spec; real-HW verified |
| **Touchscreen & Bezel Keys** | `0x80050000` (`LRADC`), `IRQ_LRADC_TOUCH=10` | 4-wire resistive (`CH2..CH5`, `DELAY` CH0); EVK `keypad.dll` disabled (`BSP_NOKEYPAD=1`) | Single-IRQ PDD (`touch_brain_lradc.c`): active LCD area (`rawX < 3600`) calibrated to `1890,2052 856,3140 869,1040 2968,1040 2955,3140`; right bezel (`rawX >= 3600`) decoded into 7 async soft-buttons (`HOME`, `大`, `小`, `決定`, `戻る`, `ツール`, `操作機能`); masks LRADC IRQ while `BrainLidClosedEvent` is set | i.MX28 RM Ch. 25; real-HW calibrated on PW-SH1 |
| **External microSD** | `0x80012000` (`SSP1` -> CE `SDHC2` / `Index=2`), `IRQ_SSP1_DMA=83`, `IRQ_SSP1_ERROR=97`, `APBH CH1` | 4-bit ONLY: `GPMI_D00..D03`, `GPMI_RDY1` (CMD), `GPMI_WRN` (SCK), **3.3V**; slot power `GPIO2_21` (`DDK_IOMUX_SSP2_D5`, `0x55`, Active Low) | Internal eMMC (`SSP0`/`Index=1`) strictly forbidden. `GPMI_D04..D07` untouched. PW-SH1 has no wired hardware CD GPIO (verified across all 160 GPIOs); uses 1 Hz idle `CMD13` / `CMD0+CMD8/CMD55/CMD1` hot-plug polling | i.MX28 RM Ch. 17; SD Physical Layer Spec; Brainux `pwsh1.c` / `imx28-brain.dtsi`; real-HW verified |
| **USB0 (Function / Host)** | `0x80080000` (`USBCTRL0`), `0x8007C000` (`USBPHY0`), `IRQ_USB0=93` | Dedicated USB0 D+/D- micro-USB port; **no 5V VBUS boost** on PW-SH1 | `USBCOMMON` (`usbclock_brain.c`, `usbutils_brain.c`) + `USBD` (`usbfn.dll`) + `USBH\HSOTG` (`hcd_hsotg.dll`), mutually exclusive via Hive `Flags` (`0` vs `4`) & `brain_usbmode.exe`. Strictly avoids `HW_POWER_5VCTRL`/`CHARGE_4P2_ILIMIT`, `USB1`/`UTMI1`/`PLL1`, and EVK VBUS/ID GPIOs (`GPIO3_9`/`GPMI_RDY0`). RNDIS uses `InternetSharing=1` (`Class E0/01/03`) for Windows 10/11 `wceisvista.inf` auto-install; Mass Storage (`usbmsfn.dll`) ships with `"DeviceName"=-` (no disk bound by default) to avoid conflicting with active SD Hive on `DSK1:` | i.MX28 RM Ch. 31-32; USB 2.0 / RNDIS / BOT specs; Brainux `imx28-brain.dtsi`; USB Function real-HW verified |
| **USB Audio (UAC1)** | USB0 Host (`bInterfaceClass=0x01`, `bInterfaceSubClass=0x01`) | External UAC1 USB DAC / headset via externally powered OTG hub | `usbaudio_brain.dll`: parses UAC1 AudioControl (Output Terminals + Feature Units) & AudioStreaming 16-bit PCM Type I Isoch OUT endpoints; dynamically registers `WAV1:` on attach (`4x8 ms` pipelined isoch playback) | USB Device Class Definition for Audio Devices v1.0 |
| **Built-in Audio IC** | `I2C0` / `SAIF` | **Yamaha YMU818B** (NOT SGTL5000) — **Excluded** | No public datasheet; excluded from this BSP | Public PW-SH1 teardown / hardware identification |
| **Internal eMMC** | `0x80010000` (`SSP0` -> CE `DSK9:`) | 4-bit `SSP0_SCK`, `SSP0_CMD`, `SSP0_D0..D3` (`MODE_00`, **3.3V**); EBOOT power rail (`PWM3`/`GPIO3_28`) left untouched | Standalone PIO block driver (`emmc_brain.dll`, `Order=0x30` Boot Phase 2, `Profile="InternalEMMC"`, shared `REF_IO0=432 MHz` -> `SSP0=144 MHz`, 4-bit 24 MHz HS, >2 GiB `EXT_CSD` sector mode + post-switch verification). Surface-protected (`MountSystem=1`, `MountAsBootable=0`, `AutoPart=0`, `DisableFormat=1`, Sector 0 write-protected, in-RAM MBR normalization for SHARP `boot=0x02`). Verified on PW-SH1 7456 MiB eMMC (`P0=0x0B` @ 198912 [all-zero VBR / proprietary SHARP container], `P1=0x53` BCB @ 256, `P2=0x10` OS @ 2304) | i.MX28 RM Ch. 17; JEDEC eMMC 4.41/4.5; Brainux `pwsh1/iomux.c`; real-HW verified |

---

## 4. Reference Links (Public Specifications Only)

- NXP *i.MX28 Applications Processor Reference Manual* (`MCIMX28RM`)
- NXP *i.MX28 EVK Windows Embedded CE 6.0 User's Guide* & *BSP Reference Manual* (`PDK1_9`)
- SD Association *SD Physical Layer Simplified Specification*
- Brain Hackers hardware documentation (`wiki.brainux.org`, `linux-brain` DTS, `u-boot-brain` board profile — hardware pinout/protocol facts only)
