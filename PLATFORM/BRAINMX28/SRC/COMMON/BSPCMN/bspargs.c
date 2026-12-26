/*
 * MIT License - SHARP Brain CE 6.0 BSP (BRAINMX28)
 *
 * Synchronizes shared DDK_CLK_CONFIG at fixed physical RAM (0x400F3000) by
 * reading current i.MX28 HW_CLKCTRL_* registers WITHOUT mutating any clock,
 * PLL, or voltage rails left configured by stock EBOOT.
 */

#pragma warning(push)
#pragma warning(disable: 4115 4201 4204 4214)
#include <windows.h>
#include <ceddk.h>
#include <oal.h>
#pragma warning(pop)

#include "bsp.h"

PDDK_CLK_CONFIG g_pDdkClkConfig = NULL;

/* PFD frequency table for FRAC values 18..35 (480 MHz * 18 / frac) */
static const UINT32 s_pfdFreqHz[18] = {
    480000000U, 454736842U, 432000000U, 411428571U,
    392727272U, 375652173U, 360000000U, 345600000U,
    332307692U, 320000000U, 308571428U, 297931034U,
    288000000U, 278709677U, 270000000U, 261818181U,
    254117647U, 246857142U
};

static UINT32 DecodePfdFreq(UINT32 fracVal)
{
    if (fracVal < 18U || fracVal > 35U)
    {
        return 480000000U;
    }
    return s_pfdFreqHz[fracVal - 18U];
}

static UINT32 SafeDiv(UINT32 num, UINT32 den)
{
    if (den == 0U)
    {
        return num;
    }
    return num / den;
}

static UINT32 ApplyClkDiv(UINT32 parentHz, UINT32 divVal, BOOL fracEn, UINT32 fracWidth)
{
    if (divVal == 0U)
    {
        return parentHz;
    }
    if (fracEn)
    {
        return (UINT32)(((UINT64)parentHz * (UINT64)divVal) >> fracWidth);
    }
    return parentHz / divVal;
}

BOOL OALBspArgsInit(VOID)
{
    PVOID pv_HWregCLKCTRL;
    UINT32 i;
    UINT32 frac0, frac1, clkseq;
    UINT32 regVal, divVal, xtalDiv;
    DDK_CLOCK_BAUD_SOURCE src;
    UINT32 refFreq;

    g_pDdkClkConfig = (PDDK_CLK_CONFIG)IMAGE_WINCE_DDKCLK_RAM_UA_START;
    if (g_pDdkClkConfig == NULL)
    {
        return FALSE;
    }

    pv_HWregCLKCTRL = (PVOID)OALPAtoUA(CSP_BASE_REG_PA_CLKCTRL);
    if (pv_HWregCLKCTRL == NULL)
    {
        return FALSE;
    }

    /* Zero-initialize clock state and keep DVFC strictly disabled */
    memset(g_pDdkClkConfig, 0, sizeof(DDK_CLK_CONFIG));
    g_pDdkClkConfig->bDvfcActive = FALSE;
    g_pDdkClkConfig->bSetpointPending = FALSE;
    g_pDdkClkConfig->setpointCur[DDK_DVFC_DOMAIN_CPU] = DDK_DVFC_SETPOINT_HIGH;
    g_pDdkClkConfig->setpointMin[DDK_DVFC_DOMAIN_CPU] = DDK_DVFC_SETPOINT_LOW;
    g_pDdkClkConfig->setpointMax[DDK_DVFC_DOMAIN_CPU] = DDK_DVFC_SETPOINT_HIGH;
    for (i = 0; i < DDK_DVFC_DOMAIN_ENUM_END; i++)
    {
        g_pDdkClkConfig->setpointLoad[i] = DDK_DVFC_SETPOINT_ENUM_END - 1;
    }

    /* Fixed reference clocks */
    g_pDdkClkConfig->clockFreq[DDK_CLOCK_SIGNAL_REF_XTAL] = XTAL_24MHZ;
    g_pDdkClkConfig->clockFreq[DDK_CLOCK_SIGNAL_PLL0]     = PLL_480MHZ;
    g_pDdkClkConfig->clockFreq[DDK_CLOCK_SIGNAL_PLL1]     = PLL_480MHZ;
    g_pDdkClkConfig->clockFreq[DDK_CLOCK_SIGNAL_REF_PLL]  = PLL_480MHZ;
    g_pDdkClkConfig->clockFreq[DDK_CLOCK_SIGNAL_UTMI0]    = PLL_480MHZ;
    g_pDdkClkConfig->clockFreq[DDK_CLOCK_SIGNAL_UTMI1]    = PLL_480MHZ;
    g_pDdkClkConfig->root[DDK_CLOCK_GATE_UTMI0_CLK480M_CLK] = DDK_CLOCK_BAUD_SOURCE_PLL0;
    g_pDdkClkConfig->root[DDK_CLOCK_GATE_UTMI1_CLK480M_CLK] = DDK_CLOCK_BAUD_SOURCE_PLL1;
    g_pDdkClkConfig->root[DDK_CLOCK_GATE_ENET_CLK]          = DDK_CLOCK_BAUD_SOURCE_PLL2;

    frac0 = HW_CLKCTRL_FRAC0_RD();
    frac1 = HW_CLKCTRL_FRAC1_RD();
    clkseq = HW_CLKCTRL_CLKSEQ_RD();

    g_pDdkClkConfig->clockFreq[DDK_CLOCK_SIGNAL_REF_CPU] =
        DecodePfdFreq((frac0 & BM_CLKCTRL_FRAC0_CPUFRAC) >> BP_CLKCTRL_FRAC0_CPUFRAC);
    g_pDdkClkConfig->clockFreq[DDK_CLOCK_SIGNAL_REF_EMI] =
        DecodePfdFreq((frac0 & BM_CLKCTRL_FRAC0_EMIFRAC) >> BP_CLKCTRL_FRAC0_EMIFRAC);
    g_pDdkClkConfig->clockFreq[DDK_CLOCK_SIGNAL_REF_IO0] =
        DecodePfdFreq((frac0 & BM_CLKCTRL_FRAC0_IO0FRAC) >> BP_CLKCTRL_FRAC0_IO0FRAC);
    g_pDdkClkConfig->clockFreq[DDK_CLOCK_SIGNAL_REF_IO1] =
        DecodePfdFreq((frac0 & BM_CLKCTRL_FRAC0_IO1FRAC) >> BP_CLKCTRL_FRAC0_IO1FRAC);
    g_pDdkClkConfig->clockFreq[DDK_CLOCK_SIGNAL_REF_PIX] =
        DecodePfdFreq((frac1 & BM_CLKCTRL_FRAC1_PIXFRAC) >> BP_CLKCTRL_FRAC1_PIXFRAC);
    g_pDdkClkConfig->clockFreq[DDK_CLOCK_SIGNAL_REF_HSADC] =
        DecodePfdFreq((frac1 & BM_CLKCTRL_FRAC1_HSADCFRAC) >> BP_CLKCTRL_FRAC1_HSADCFRAC);
    g_pDdkClkConfig->clockFreq[DDK_CLOCK_SIGNAL_REF_GPMI] =
        DecodePfdFreq((frac1 & BM_CLKCTRL_FRAC1_GPMIFRAC) >> BP_CLKCTRL_FRAC1_GPMIFRAC);

    /* CPU clock (P_CLK) - supports both integer and fractional divider modes */
    regVal  = HW_CLKCTRL_CPU_RD();
    divVal  = regVal & BM_CLKCTRL_CPU_DIV_CPU;
    xtalDiv = (regVal & BM_CLKCTRL_CPU_DIV_XTAL) >> BP_CLKCTRL_CPU_DIV_XTAL;
    if ((clkseq & BM_CLKCTRL_CLKSEQ_BYPASS_CPU) != 0U)
    {
        g_pDdkClkConfig->clockFreq[DDK_CLOCK_SIGNAL_P_CLK] =
            ApplyClkDiv(g_pDdkClkConfig->clockFreq[DDK_CLOCK_SIGNAL_REF_XTAL],
                        xtalDiv,
                        ((regVal & BM_CLKCTRL_CPU_DIV_XTAL_FRAC_EN) != 0U),
                        10U);
    }
    else
    {
        g_pDdkClkConfig->clockFreq[DDK_CLOCK_SIGNAL_P_CLK] =
            ApplyClkDiv(g_pDdkClkConfig->clockFreq[DDK_CLOCK_SIGNAL_REF_CPU],
                        divVal,
                        ((regVal & BM_CLKCTRL_CPU_DIV_CPU_FRAC_EN) != 0U),
                        6U);
    }

    /* HBUS (H_CLK) and XBUS (X_CLK) */
    regVal = HW_CLKCTRL_HBUS_RD();
    divVal = regVal & BM_CLKCTRL_HBUS_DIV;
    g_pDdkClkConfig->clockFreq[DDK_CLOCK_SIGNAL_H_CLK] =
        ApplyClkDiv(g_pDdkClkConfig->clockFreq[DDK_CLOCK_SIGNAL_P_CLK],
                    divVal,
                    ((regVal & BM_CLKCTRL_HBUS_DIV_FRAC_EN) != 0U),
                    5U);

    regVal = HW_CLKCTRL_XBUS_RD();
    divVal = regVal & BM_CLKCTRL_XBUS_DIV;
    g_pDdkClkConfig->clockFreq[DDK_CLOCK_SIGNAL_X_CLK] =
        ApplyClkDiv(g_pDdkClkConfig->clockFreq[DDK_CLOCK_SIGNAL_REF_XTAL],
                    divVal,
                    ((regVal & BM_CLKCTRL_XBUS_DIV_FRAC_EN) != 0U),
                    10U);

    /* EMI clock */
    regVal  = HW_CLKCTRL_EMI_RD();
    divVal  = regVal & BM_CLKCTRL_EMI_DIV_EMI;
    xtalDiv = (regVal & BM_CLKCTRL_EMI_DIV_XTAL) >> BP_CLKCTRL_EMI_DIV_XTAL;
    if ((regVal & BM_CLKCTRL_EMI_SYNC_MODE_EN) != 0U)
    {
        src = DDK_CLOCK_BAUD_SOURCE_PLL0;
        g_pDdkClkConfig->clockFreq[DDK_CLOCK_SIGNAL_EMI] =
            g_pDdkClkConfig->clockFreq[DDK_CLOCK_SIGNAL_H_CLK];
    }
    else if ((clkseq & BM_CLKCTRL_CLKSEQ_BYPASS_EMI) != 0U)
    {
        src = DDK_CLOCK_BAUD_SOURCE_REF_XTAL;
        g_pDdkClkConfig->clockFreq[DDK_CLOCK_SIGNAL_EMI] =
            SafeDiv(g_pDdkClkConfig->clockFreq[DDK_CLOCK_SIGNAL_REF_XTAL], xtalDiv);
    }
    else
    {
        src = DDK_CLOCK_BAUD_SOURCE_REF_EMI;
        g_pDdkClkConfig->clockFreq[DDK_CLOCK_SIGNAL_EMI] =
            SafeDiv(g_pDdkClkConfig->clockFreq[DDK_CLOCK_SIGNAL_REF_EMI], divVal);
    }
    g_pDdkClkConfig->root[DDK_CLOCK_GATE_EMI_CLK] = src;

    /* SSP0..SSP3 */
    regVal = HW_CLKCTRL_SSP0_RD();
    divVal = regVal & BM_CLKCTRL_SSP0_DIV;
    if ((clkseq & BM_CLKCTRL_CLKSEQ_BYPASS_SSP0) != 0U)
    {
        src = DDK_CLOCK_BAUD_SOURCE_REF_XTAL;
        refFreq = g_pDdkClkConfig->clockFreq[DDK_CLOCK_SIGNAL_REF_XTAL];
    }
    else
    {
        src = DDK_CLOCK_BAUD_SOURCE_REF_IO0;
        refFreq = g_pDdkClkConfig->clockFreq[DDK_CLOCK_SIGNAL_REF_IO0];
    }
    g_pDdkClkConfig->clockFreq[DDK_CLOCK_SIGNAL_SSP0] =
        ApplyClkDiv(refFreq, divVal, ((regVal & BM_CLKCTRL_SSP0_DIV_FRAC_EN) != 0U), 9U);
    g_pDdkClkConfig->root[DDK_CLOCK_GATE_SSP0_CLK] = src;

    regVal = HW_CLKCTRL_SSP1_RD();
    divVal = regVal & BM_CLKCTRL_SSP1_DIV;
    if ((clkseq & BM_CLKCTRL_CLKSEQ_BYPASS_SSP1) != 0U)
    {
        src = DDK_CLOCK_BAUD_SOURCE_REF_XTAL;
        refFreq = g_pDdkClkConfig->clockFreq[DDK_CLOCK_SIGNAL_REF_XTAL];
    }
    else
    {
        src = DDK_CLOCK_BAUD_SOURCE_REF_IO0;
        refFreq = g_pDdkClkConfig->clockFreq[DDK_CLOCK_SIGNAL_REF_IO0];
    }
    g_pDdkClkConfig->clockFreq[DDK_CLOCK_SIGNAL_SSP1] =
        ApplyClkDiv(refFreq, divVal, ((regVal & BM_CLKCTRL_SSP1_DIV_FRAC_EN) != 0U), 9U);
    g_pDdkClkConfig->root[DDK_CLOCK_GATE_SSP1_CLK] = src;

    regVal = HW_CLKCTRL_SSP2_RD();
    divVal = regVal & BM_CLKCTRL_SSP2_DIV;
    if ((clkseq & BM_CLKCTRL_CLKSEQ_BYPASS_SSP2) != 0U)
    {
        src = DDK_CLOCK_BAUD_SOURCE_REF_XTAL;
        refFreq = g_pDdkClkConfig->clockFreq[DDK_CLOCK_SIGNAL_REF_XTAL];
    }
    else
    {
        src = DDK_CLOCK_BAUD_SOURCE_REF_IO1;
        refFreq = g_pDdkClkConfig->clockFreq[DDK_CLOCK_SIGNAL_REF_IO1];
    }
    g_pDdkClkConfig->clockFreq[DDK_CLOCK_SIGNAL_SSP2] =
        ApplyClkDiv(refFreq, divVal, ((regVal & BM_CLKCTRL_SSP2_DIV_FRAC_EN) != 0U), 9U);
    g_pDdkClkConfig->root[DDK_CLOCK_GATE_SSP2_CLK] = src;

    regVal = HW_CLKCTRL_SSP3_RD();
    divVal = regVal & BM_CLKCTRL_SSP3_DIV;
    if ((clkseq & BM_CLKCTRL_CLKSEQ_BYPASS_SSP3) != 0U)
    {
        src = DDK_CLOCK_BAUD_SOURCE_REF_XTAL;
        refFreq = g_pDdkClkConfig->clockFreq[DDK_CLOCK_SIGNAL_REF_XTAL];
    }
    else
    {
        src = DDK_CLOCK_BAUD_SOURCE_REF_IO1;
        refFreq = g_pDdkClkConfig->clockFreq[DDK_CLOCK_SIGNAL_REF_IO1];
    }
    g_pDdkClkConfig->clockFreq[DDK_CLOCK_SIGNAL_SSP3] =
        ApplyClkDiv(refFreq, divVal, ((regVal & BM_CLKCTRL_SSP3_DIV_FRAC_EN) != 0U), 9U);
    g_pDdkClkConfig->root[DDK_CLOCK_GATE_SSP3_CLK] = src;

    /* LCDIF pixel clock - preserve refcount if already active from EBOOT */
    regVal = HW_CLKCTRL_DIS_LCDIF_RD();
    divVal = regVal & BM_CLKCTRL_DIS_LCDIF_DIV;
    if ((clkseq & BM_CLKCTRL_CLKSEQ_BYPASS_DIS_LCDIF) != 0U)
    {
        src = DDK_CLOCK_BAUD_SOURCE_REF_XTAL;
        refFreq = g_pDdkClkConfig->clockFreq[DDK_CLOCK_SIGNAL_REF_XTAL];
    }
    else
    {
        src = DDK_CLOCK_BAUD_SOURCE_REF_PIX;
        refFreq = g_pDdkClkConfig->clockFreq[DDK_CLOCK_SIGNAL_REF_PIX];
    }
    g_pDdkClkConfig->clockFreq[DDK_CLOCK_SIGNAL_DIS_LCDIF] =
        ApplyClkDiv(refFreq, divVal, ((regVal & BM_CLKCTRL_DIS_LCDIF_DIV_FRAC_EN) != 0U), 13U);
    g_pDdkClkConfig->root[DDK_CLOCK_GATE_DIS_LCDIF_CLK] = src;
    if ((regVal & BM_CLKCTRL_DIS_LCDIF_CLKGATE) == 0U)
    {
        g_pDdkClkConfig->clockRefCount[DDK_CLOCK_GATE_DIS_LCDIF_CLK] = 1;
        g_pDdkClkConfig->rootRefCount[src] = 1;
    }

    /* Always-on XTAL peripherals */
    g_pDdkClkConfig->clockFreq[DDK_CLOCK_SIGNAL_UART]      = XTAL_24MHZ;
    g_pDdkClkConfig->clockFreq[DDK_CLOCK_SIGNAL_PWM24M]    = XTAL_24MHZ;
    g_pDdkClkConfig->clockFreq[DDK_CLOCK_SIGNAL_TIMROT32K] = TIMROT_CLK32KHZ;
    g_pDdkClkConfig->root[DDK_CLOCK_GATE_UART_CLK]         = DDK_CLOCK_BAUD_SOURCE_REF_XTAL;
    g_pDdkClkConfig->root[DDK_CLOCK_GATE_PWM24M_CLK]       = DDK_CLOCK_BAUD_SOURCE_REF_XTAL;
    g_pDdkClkConfig->root[DDK_CLOCK_GATE_TIMROT32K_CLK]    = DDK_CLOCK_BAUD_SOURCE_REF_XTAL;

    return TRUE;
}

VOID OALBspArgsPrint(VOID)
{
    if (g_pDdkClkConfig == NULL)
    {
        return;
    }

    OALMSG(1, (L"[CLK] CPU=%u HBUS=%u EMI=%u IO0=%u PIX=%u\r\n",
               g_pDdkClkConfig->clockFreq[DDK_CLOCK_SIGNAL_P_CLK],
               g_pDdkClkConfig->clockFreq[DDK_CLOCK_SIGNAL_H_CLK],
               g_pDdkClkConfig->clockFreq[DDK_CLOCK_SIGNAL_EMI],
               g_pDdkClkConfig->clockFreq[DDK_CLOCK_SIGNAL_REF_IO0],
               g_pDdkClkConfig->clockFreq[DDK_CLOCK_SIGNAL_DIS_LCDIF]));
}
