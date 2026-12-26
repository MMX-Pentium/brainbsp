/*
 * MIT License - SHARP Brain CE 6.0 BSP (BRAINMX28)
 *
 * Early debug output for PW-SH1:
 *   1. Renders live text onto the EBOOT-initialized 800x480 LCD (no UART/JTAG needed).
 *   2. Appends all bytes into a fixed uncached RAM ring buffer (0x400F9000).
 *   3. Mirrors output to DUART on PW-SH1's AUART0_RTS/CTS (TP302/TP301, MUXSEL6 MODE_02),
 *      NEVER touching EVK's PWM0/PWM1 pins (which are I2C1 keyboard on PW-SH1!).
 */

#pragma warning(push)
#pragma warning(disable: 4115 4201 4204 4214)
#include <windows.h>
#include <nkintr.h>
#include <nkglobal.h>
#include <oal.h>
#pragma warning(pop)

#include "bsp.h"
#include "dbgserial.h"
#include "pwsh1_board.h"

static PVOID s_pvUartDbg = NULL;
static volatile BRAIN_RINGLOG_HEADER *s_pRingHdr = NULL;
static volatile UINT8 *s_pRingBuf = NULL;

extern BOOL OALBspArgsInit(VOID);

static VOID RingLogInit(VOID)
{
    UINT8 *base = (UINT8 *)OALPAtoVA(PWSH1_RINGLOG_PA, FALSE);
    if (base == NULL)
    {
        return;
    }
    s_pRingHdr = (volatile BRAIN_RINGLOG_HEADER *)base;
    s_pRingBuf = (volatile UINT8 *)(base + sizeof(BRAIN_RINGLOG_HEADER));
    s_pRingHdr->magic      = BRAIN_RINGLOG_MAGIC;
    s_pRingHdr->writePos   = 0;
    s_pRingHdr->totalBytes = 0;
    s_pRingHdr->capacity   = PWSH1_RINGLOG_SIZE - sizeof(BRAIN_RINGLOG_HEADER);
}

static BOOL SafeDbgInterruptsEnable(BOOL enable)
{
    if (g_pNKGlobal != NULL && g_pNKGlobal->pfnINT_ENABLE != NULL)
    {
        return g_pNKGlobal->pfnINT_ENABLE(enable);
    }
    return FALSE;
}

static VOID RingLogPut(UINT8 ch)
{
    UINT32 pos;
    BOOL prevIrq;

    if (s_pRingHdr == NULL || s_pRingBuf == NULL || s_pRingHdr->capacity == 0U)
    {
        return;
    }

    prevIrq = SafeDbgInterruptsEnable(FALSE);
    pos = s_pRingHdr->writePos;
    s_pRingBuf[pos] = ch;
    pos++;
    if (pos >= s_pRingHdr->capacity)
    {
        pos = 0;
    }
    s_pRingHdr->writePos = pos;
    s_pRingHdr->totalBytes++;
    SafeDbgInterruptsEnable(prevIrq);
}

VOID OEMInitDebugSerial(VOID)
{
    PVOID pv_HWregUARTDbg;
    PVOID pv_HWregPINCTRL;
    UINT32 dummy;
#ifndef SHIP_BUILD
    ULONG savedZoneMask = dpCurSettings.ulZoneMask;
    /* Suppress OALMSG inside OALPAtoVA() until debug output is initialized */
    dpCurSettings.ulZoneMask = 0;
#endif

    /* Sync DDK_CLK_CONFIG from current hardware clock tree */
    OALBspArgsInit();

    /* Initialize RAM ring log first */
    RingLogInit();

    /* Configure PW-SH1 DUART on AUART0_CTS (Bank3 Pin2) / AUART0_RTS (Bank3 Pin3)
     * MUXSEL6 bits [5:4] = 10b (MODE_02 = DUART_RX_0), bits [7:6] = 10b (MODE_02 = DUART_TX_0).
     * NEVER touch MUXSEL7 bits [3:0] (PWM0/PWM1 = I2C1 keyboard on PW-SH1!).
     */
    pv_HWregPINCTRL = (PVOID)OALPAtoVA(CSP_BASE_REG_PA_PINCTRL, FALSE);
    pv_HWregUARTDbg = (PVOID)OALPAtoVA(CSP_BASE_REG_PA_UARTDBG, FALSE);
    s_pvUartDbg = pv_HWregUARTDbg;

    if (pv_HWregPINCTRL != NULL)
    {
        HW_PINCTRL_CTRL_CLR(BM_PINCTRL_CTRL_SFTRST | BM_PINCTRL_CTRL_CLKGATE);
        HW_PINCTRL_MUXSEL6_SET(0x000000F0U);   /* Set bits [7:4] to 11b */
        HW_PINCTRL_MUXSEL6_CLR(0x00000050U);   /* Clear bits 4 and 6 -> 10b (MODE_02) */
    }

    if (pv_HWregUARTDbg != NULL)
    {
        HW_UARTDBGIMSC_WR(0x0U);
        HW_UARTDBGIBRD_WR((HW_UARTDBGIBRD_RD() & BM_UARTDBGIBRD_UNAVAILABLE) |
                          GET_UARTDBG_BAUD_DIVINT(DEBUG_BAUD));
        HW_UARTDBGFBRD_WR((HW_UARTDBGFBRD_RD() & BM_UARTDBGFBRD_UNAVAILABLE) |
                          GET_UARTDBG_BAUD_DIVFRAC(DEBUG_BAUD));
        HW_UARTDBGLCR_H_WR(BF_UARTDBGLCR_H_SPS(0)  |
                           BF_UARTDBGLCR_H_WLEN(3) |
                           BF_UARTDBGLCR_H_FEN(1)  |
                           BF_UARTDBGLCR_H_STP2(0) |
                           BF_UARTDBGLCR_H_EPS(0)  |
                           BF_UARTDBGLCR_H_PEN(0)  |
                           BF_UARTDBGLCR_H_BRK(0));

        while ((HW_UARTDBGFR_RD() & BM_UARTDBGFR_RXFE) == 0U)
        {
            dummy = HW_UARTDBGDR_RD();
            UNREFERENCED_PARAMETER(dummy);
        }

        HW_UARTDBGRSR_ECR_WR((HW_UARTDBGRSR_ECR_RD() & ~BM_UARTDBGRSR_ECR_EC) |
                             BF_UARTDBGRSR_ECR_EC(0xF));
        HW_UARTDBGIFLS_WR(0x9U);
        HW_UARTDBGCR_WR(BM_UARTDBGCR_UARTEN | BM_UARTDBGCR_RXE | BM_UARTDBGCR_TXE);
    }

#ifdef BSP_BRAIN_EARLY_LCD
    /* Bring up visual 800x480 early LCD console (no UART/JTAG required) */
    BrainEarlyLcdInit();
#endif

#ifndef SHIP_BUILD
    dpCurSettings.ulZoneMask = savedZoneMask;
#endif
}

VOID OEMWriteDebugByte(UINT8 ch)
{
    PVOID pv_HWregUARTDbg = s_pvUartDbg;
    UINT32 loop = 0;

    RingLogPut(ch);

#ifdef BSP_BRAIN_EARLY_LCD
    BrainEarlyLcdPutChar(ch);
#endif

    if (pv_HWregUARTDbg != NULL)
    {
        while ((BF_RD(UARTDBGFR, TXFF) != 0U) && (loop < 0x2000U))
        {
            loop++;
        }
        if (BF_RD(UARTDBGFR, TXFF) == 0U)
        {
            BF_WR(UARTDBGDR, DATA, ch);
        }
    }
}

int OEMReadDebugByte(VOID)
{
    PVOID pv_HWregUARTDbg = s_pvUartDbg;
    int val;

    if (pv_HWregUARTDbg == NULL)
    {
        return OEM_DEBUG_READ_NODATA;
    }
    if ((HW_UARTDBGFR_RD() & BM_UARTDBGFR_RXFE) != 0U)
    {
        return OEM_DEBUG_READ_NODATA;
    }

    val = (int)HW_UARTDBGDR_RD();
    if ((val & (int)(BM_UARTDBGDR_OE | BM_UARTDBGDR_BE | BM_UARTDBGDR_PE | BM_UARTDBGDR_FE)) != 0)
    {
        return OEM_DEBUG_COM_ERROR;
    }
    return val & 0xFF;
}

VOID OEMClearDebugCommError(VOID)
{
    while (OEMReadDebugByte() == OEM_DEBUG_COM_ERROR)
    {
    }
}

VOID OEMWriteDebugString(UINT16 *string)
{
    if (string == NULL)
    {
        return;
    }
    while (*string != L'\0')
    {
        OEMWriteDebugByte((UINT8)(*string & 0xFFU));
        string++;
    }
}
