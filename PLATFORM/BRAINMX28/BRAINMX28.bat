@REM MIT License - SHARP Brain CE 6.0 BSP (BRAINMX28)
@REM Default BSP feature flags for PW-SH1 (used by new VS2005 GUI OS Designs and BrainDesktop).
@REM Headless/bringup profiles (e.g. BrainBringup) override display/input/SD in their .pbxml.

set BSP_NOCSPDDK=
set BSP_NOKEYPAD=1
set BSP_NONAND_FMD=1
set BSP_NOAUDIO=
set BSP_NOBATTERY=
set BSP_NOUSB=
set BSP_NONLED=1
set BSP_NOUPDATETOOL=1
set BSP_NOTOUCH=
set BSP_NODISPLAY=
set PRJ_ENABLE_FSREGHIVE=

@REM Brain PW-SH1 core hardware defaults
set BSP_BRAIN_BOARD_PWSH1=1
set BSP_BRAIN_EARLY_LCD=1
set BSP_BRAIN_CPU_454MHZ=1
set BSP_BRAIN_DISPLAY_8080=1
set BSP_BRAIN_BACKLIGHT=1
set BSP_BRAIN_SD_HIVE=1
set BSP_BRAIN_SD_USERDIR=1
set BSP_USB_HSOTG_CLIENT=1
set BSP_USB_HSOTG_HOST=1
set BSP_BRAIN_USBAUDIO=1
set BSP_BRAIN_USBMODE_APP=1
set BSP_BRAIN_BRINGUP_DIAG=
set BSP_BRAIN_M4_TEST=
set BSP_BRAIN_M5_TEST=
set BSP_BRAIN_M6_TEST=

@REM PW-SH1 input peripherals (I2C1 keyboard + 4-wire LRADC touch + bezel keys)
set BSP_I2CBUS1=
set BSP_I2CBUS2=1
set BSP_LRADC=
set BSP_BRAIN_TOUCH_4WIRE=1
set BSP_BRAIN_KBD_I2C=1
set BSP_KEYBD_JPN1=

@REM External microSD (SSP1 / SDHC2) + surface-protected internal eMMC block driver (SSP0 / DSK9: / MountSystem=1)
set BSP_SSP1_SDHC=
set BSP_SSP2_SDHC=1
set BSP_BRAIN_INTERNAL_EMMC=1
