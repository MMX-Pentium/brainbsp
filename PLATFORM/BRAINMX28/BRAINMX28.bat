@REM MIT License - SHARP Brain CE 6.0 BSP (BRAINMX28)
@REM Base BSP environment defaults for PW-SH1.
@REM Toggleable BSP drivers are controlled via Catalog Items (BspFeatures in .pbxml)
@REM so users can enable/disable them directly from the Visual Studio 2005 GUI.

@REM Mandatory PW-SH1 board identity & hardware safety blocks (EVK drivers disabled)
set BSP_BRAIN_BOARD_PWSH1=1
set BSP_NOCSPDDK=
set BSP_NOKEYPAD=1
set BSP_NONAND_FMD=1
set BSP_NONLED=1
set BSP_NOUPDATETOOL=1
set BSP_I2CBUS1=
set BSP_SSP1_SDHC=
set BSP_KEYBD_JPN1=
set BSP_LRADC=

@REM Allow optional subsystems to be enabled by Catalog Items
set BSP_NODISPLAY=
set BSP_NOTOUCH=
set BSP_NOAUDIO=
set BSP_NOBATTERY=
set BSP_NOUSB=
set PRJ_ENABLE_FSREGHIVE=

@REM Catalog-controlled BSP features default to unset here so unchecking them in
@REM VS2005 Catalog Items View actually disables them.
set BSP_BRAIN_EARLY_LCD=
set BSP_BRAIN_CPU_454MHZ=
set BSP_BRAIN_DISPLAY_8080=
set BSP_I2CBUS2=
set BSP_BRAIN_KBD_I2C=
set BSP_BRAIN_TOUCH_4WIRE=
set BSP_SSP2_SDHC=
set BSP_BRAIN_INTERNAL_EMMC=
set BSP_BRAIN_SD_HIVE=
set BSP_BRAIN_SD_USERDIR=
set BSP_BRAIN_BATTERY=
set BSP_BRAIN_BACKLIGHT=
set BSP_USB_HSOTG_CLIENT=
set BSP_USB_HSOTG_HOST=
set BSP_BRAIN_USBAUDIO=
set BSP_BRAIN_USBMODE_APP=
set BSP_BRAIN_BRINGUP_DIAG=
set BSP_BRAIN_M4_TEST=
set BSP_BRAIN_M5_TEST=
set BSP_BRAIN_M6_TEST=
