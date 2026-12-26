/*
 * MIT License - SHARP Brain CE 6.0 BSP (BRAINMX28)
 *
 * Clean-room I2C BSP pin-mux and timeout callbacks for PW-SH1 (i.MX28).
 *
 * Hardware safety invariants:
 *   - PW-SH1 I2C1 (PDK1_9 Index=2, 0-based index=1) uses PWM0/PWM1
 *     (DDK_IOMUX_I2C1_SCL_1=0x70, DDK_IOMUX_I2C1_SDA_1=0x71, MODE_01).
 *   - NEVER uses DDK_IOMUX_PAD_VOLTAGE_RESERVED (which equals 0 = 1.8V!).
 *     Explicitly sets DDK_IOMUX_PAD_VOLTAGE_3V3 verified by real-HW DRV14=0x44400444.
 */

#pragma warning(push)
#pragma warning(disable: 4115 4201 4204 4214)
#include <windows.h>
#pragma warning(pop)

#include "bsp.h"

#define BRAIN_I2C_TIMEOUT_MS    2000U

BOOL BSPI2CIOMUXConfig(DWORD index)
{
    switch (index)
    {
    case 0:
        /* I2C0 (I2C1:): reserved for SGTL5000 audio codec (3.3V explicit) */
        DDKIomuxSetPinMux(DDK_IOMUX_I2C0_SCL_1, DDK_IOMUX_MODE_00);
        DDKIomuxSetPadConfig(DDK_IOMUX_I2C0_SCL_1,
                             DDK_IOMUX_PAD_DRIVE_8MA,
                             DDK_IOMUX_PAD_PULL_ENABLE,
                             DDK_IOMUX_PAD_VOLTAGE_3V3);

        DDKIomuxSetPinMux(DDK_IOMUX_I2C0_SDA_1, DDK_IOMUX_MODE_00);
        DDKIomuxSetPadConfig(DDK_IOMUX_I2C0_SDA_1,
                             DDK_IOMUX_PAD_DRIVE_8MA,
                             DDK_IOMUX_PAD_PULL_ENABLE,
                             DDK_IOMUX_PAD_VOLTAGE_3V3);
        return TRUE;

    case 1:
        /* I2C1 (I2C2:): PW-SH1 keyboard MCU @ 0x28 on PWM0/PWM1 (MODE_01, 3.3V) */
        DDKIomuxSetPinMux(DDK_IOMUX_I2C1_SCL_1, DDK_IOMUX_MODE_01);
        DDKIomuxSetPadConfig(DDK_IOMUX_I2C1_SCL_1,
                             DDK_IOMUX_PAD_DRIVE_8MA,
                             DDK_IOMUX_PAD_PULL_ENABLE,
                             DDK_IOMUX_PAD_VOLTAGE_3V3);

        DDKIomuxSetPinMux(DDK_IOMUX_I2C1_SDA_1, DDK_IOMUX_MODE_01);
        DDKIomuxSetPadConfig(DDK_IOMUX_I2C1_SDA_1,
                             DDK_IOMUX_PAD_DRIVE_8MA,
                             DDK_IOMUX_PAD_PULL_ENABLE,
                             DDK_IOMUX_PAD_VOLTAGE_3V3);
        return TRUE;

    default:
        return FALSE;
    }
}

DWORD BSPI2CGetTimeout(VOID)
{
    return BRAIN_I2C_TIMEOUT_MS;
}
