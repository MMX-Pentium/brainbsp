@REM MIT License - SHARP Brain CE 6.0 BSP (BRAINMX28)
@REM Default BSP feature flags for PW-SH1 bringup and desktop profiles.

set BSP_NOCSPDDK=
set BSP_NOKEYPAD=1
set BSP_NONAND_FMD=1
set BSP_NOAUDIO=1
set BSP_NOBATTERY=1
set BSP_NOUSB=1
set BSP_NONLED=1
set BSP_NOUPDATETOOL=1
set BSP_NOTOUCH=1
set BSP_NODISPLAY=1
set PRJ_ENABLE_FSREGHIVE=

@REM Brain-specific features
set BSP_BRAIN_BOARD_PWSH1=1
set BSP_BRAIN_EARLY_LCD=1
set BSP_BRAIN_CPU_454MHZ=
set BSP_BRAIN_DISPLAY_8080=
set BSP_BRAIN_BRINGUP_DIAG=1
set BSP_BRAIN_M4_TEST=
set BSP_BRAIN_M5_TEST=
set BSP_BRAIN_M6_TEST=

@REM M5 input peripherals (disabled by default for BrainBringup; enabled in BrainDesktop)
set BSP_I2CBUS1=
set BSP_I2CBUS2=
set BSP_LRADC=
set BSP_BRAIN_TOUCH_4WIRE=
set BSP_BRAIN_KBD_I2C=
set BSP_KEYBD_JPN1=

@REM Safety: Never enable EVK SDHC1 (SSP0 = internal eMMC)
set BSP_SSP1_SDHC=
set BSP_SSP2_SDHC=
