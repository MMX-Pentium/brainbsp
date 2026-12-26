/*
 * MIT License - SHARP Brain CE 6.0 BSP (BRAINMX28)
 *
 * Clean-room PQOAL interrupt controller for i.MX28 ICOLL + PINCTRL GPIO banks 0..4.
 *
 * Fixes the PDK1_9 oal_intr_mx28_fsl_v2_pdk1_9.lib ICOLL hang bug:
 *   - Saves primary ICOLL IRQ number (primIrq) BEFORE translating GPIO secondary
 *     IRQs (128..287) or spurious interrupts (OAL_INTR_IRQ_UNDEFINED), and ALWAYS
 *     acknowledges HW_ICOLL_LEVELACK using primIrq's priority level.
 *   - Supports multi-IRQ per SYSINTR (up to IRQ_PER_SYSINTR = 4) and all PQOAL
 *     flags (OAL_INTR_STATIC, OAL_INTR_FORCE_STATIC, OAL_INTR_DYNAMIC, OAL_INTR_TRANSLATE).
 */

#pragma warning(push)
#pragma warning(disable: 4115 4201 4204 4214)
#include <windows.h>
#include <ceddk.h>
#include <nkintr.h>
#include <oal.h>
#pragma warning(pop)

#include "bsp.h"

#define BRAIN_ICOLL_PRIMARY_COUNT   128U
#define BRAIN_GPIO_BANK_COUNT       5U
#define BRAIN_IRQ_MAX               IRQ_SOC_NUMBER      /* 288 */
#define BRAIN_SYSINTR_MAX           SYSINTR_MAXIMUM     /* 64 */
#define BRAIN_IRQ_PER_SYSINTR       IRQ_PER_SYSINTR     /* 4 */
#define BRAIN_SYSINTR_UNDEFINED     ((UINT32)SYSINTR_UNDEFINED)

PVOID pv_HWregICOLL   = NULL;
PVOID pv_HWregPINCTRL = NULL;

static UINT32 s_sysIntrToIrqs[BRAIN_SYSINTR_MAX][BRAIN_IRQ_PER_SYSINTR];
static UINT32 s_sysIntrIrqCount[BRAIN_SYSINTR_MAX];
static UINT32 s_irqToSysIntr[BRAIN_IRQ_MAX];

static BOOL IsGpioIrq(UINT32 irq, UINT32 *pBank, UINT32 *pPin)
{
    UINT32 rel;
    if (irq < IRQ_GPIO0_PIN0 || irq >= BRAIN_IRQ_MAX)
    {
        return FALSE;
    }
    rel = irq - IRQ_GPIO0_PIN0;
    *pBank = rel / 32U;
    *pPin  = rel % 32U;
    return (*pBank < BRAIN_GPIO_BANK_COUNT) ? TRUE : FALSE;
}

static UINT32 GpioBankToPrimaryIrq(UINT32 bank)
{
    switch (bank)
    {
    case 0: return IRQ_GPIO0;
    case 1: return IRQ_GPIO1;
    case 2: return IRQ_GPIO2;
    case 3: return IRQ_GPIO3;
    case 4: return IRQ_GPIO4;
    default: return (UINT32)OAL_INTR_IRQ_UNDEFINED;
    }
}

static UINT32 PrimaryIrqToGpioBank(UINT32 primIrq)
{
    switch (primIrq)
    {
    case IRQ_GPIO0: return 0U;
    case IRQ_GPIO1: return 1U;
    case IRQ_GPIO2: return 2U;
    case IRQ_GPIO3: return 3U;
    case IRQ_GPIO4: return 4U;
    default: return BRAIN_GPIO_BANK_COUNT;
    }
}

static UINT32 ReadGpioIrqStat(UINT32 bank)
{
    switch (bank)
    {
    case 0: return HW_PINCTRL_IRQSTAT0_RD() & HW_PINCTRL_IRQEN0_RD();
    case 1: return HW_PINCTRL_IRQSTAT1_RD() & HW_PINCTRL_IRQEN1_RD();
    case 2: return HW_PINCTRL_IRQSTAT2_RD() & HW_PINCTRL_IRQEN2_RD();
    case 3: return HW_PINCTRL_IRQSTAT3_RD() & HW_PINCTRL_IRQEN3_RD();
    case 4: return HW_PINCTRL_IRQSTAT4_RD() & HW_PINCTRL_IRQEN4_RD();
    default: return 0U;
    }
}

static VOID SetGpioIrqEnable(UINT32 bank, UINT32 mask, BOOL enable)
{
    if (enable)
    {
        switch (bank)
        {
        case 0: HW_PINCTRL_IRQEN0_SET(mask); break;
        case 1: HW_PINCTRL_IRQEN1_SET(mask); break;
        case 2: HW_PINCTRL_IRQEN2_SET(mask); break;
        case 3: HW_PINCTRL_IRQEN3_SET(mask); break;
        case 4: HW_PINCTRL_IRQEN4_SET(mask); break;
        default: break;
        }
    }
    else
    {
        switch (bank)
        {
        case 0: HW_PINCTRL_IRQEN0_CLR(mask); break;
        case 1: HW_PINCTRL_IRQEN1_CLR(mask); break;
        case 2: HW_PINCTRL_IRQEN2_CLR(mask); break;
        case 3: HW_PINCTRL_IRQEN3_CLR(mask); break;
        case 4: HW_PINCTRL_IRQEN4_CLR(mask); break;
        default: break;
        }
    }
}

static VOID ClearGpioIrqStat(UINT32 bank, UINT32 mask)
{
    switch (bank)
    {
    case 0: HW_PINCTRL_IRQSTAT0_CLR(mask); break;
    case 1: HW_PINCTRL_IRQSTAT1_CLR(mask); break;
    case 2: HW_PINCTRL_IRQSTAT2_CLR(mask); break;
    case 3: HW_PINCTRL_IRQSTAT3_CLR(mask); break;
    case 4: HW_PINCTRL_IRQSTAT4_CLR(mask); break;
    default: break;
    }
}

VOID OALIntrMapInit(VOID)
{
    UINT32 i, j;
    for (i = 0; i < BRAIN_SYSINTR_MAX; i++)
    {
        s_sysIntrIrqCount[i] = 0;
        for (j = 0; j < BRAIN_IRQ_PER_SYSINTR; j++)
        {
            s_sysIntrToIrqs[i][j] = (UINT32)OAL_INTR_IRQ_UNDEFINED;
        }
    }
    for (i = 0; i < BRAIN_IRQ_MAX; i++)
    {
        s_irqToSysIntr[i] = BRAIN_SYSINTR_UNDEFINED;
    }
}

VOID OALIntrStaticTranslate(UINT32 sysIntr, UINT32 irq)
{
    if (sysIntr >= BRAIN_SYSINTR_MAX || irq >= BRAIN_IRQ_MAX)
    {
        return;
    }
    s_sysIntrToIrqs[sysIntr][0] = irq;
    s_sysIntrIrqCount[sysIntr]  = 1;
    s_irqToSysIntr[irq]         = sysIntr;
}

BOOL OALIntrTranslateSysIntr(UINT32 sysIntr, UINT32 *pCount, const UINT32 **ppIrqs)
{
    if (sysIntr >= BRAIN_SYSINTR_MAX || pCount == NULL || ppIrqs == NULL)
    {
        return FALSE;
    }
    if (s_sysIntrIrqCount[sysIntr] == 0U)
    {
        *pCount = 0;
        *ppIrqs = NULL;
        return FALSE;
    }
    *pCount = s_sysIntrIrqCount[sysIntr];
    *ppIrqs = s_sysIntrToIrqs[sysIntr];
    return TRUE;
}

UINT32 OALIntrTranslateIrq(UINT32 irq)
{
    if (irq >= BRAIN_IRQ_MAX)
    {
        return BRAIN_SYSINTR_UNDEFINED;
    }
    return s_irqToSysIntr[irq];
}

UINT32 OALIntrRequestSysIntr(UINT32 count, const UINT32 *pIrqs, UINT32 flags)
{
    UINT32 i, j, sysIntr;

    if (pIrqs == NULL || count == 0U || count > BRAIN_IRQ_PER_SYSINTR)
    {
        return BRAIN_SYSINTR_UNDEFINED;
    }
    for (i = 0; i < count; i++)
    {
        if (pIrqs[i] >= BRAIN_IRQ_MAX)
        {
            return BRAIN_SYSINTR_UNDEFINED;
        }
    }

    /* Check if an identical mapping already exists for OAL_INTR_TRANSLATE / STATIC */
    if ((flags & (OAL_INTR_TRANSLATE | OAL_INTR_STATIC)) != 0U)
    {
        for (sysIntr = SYSINTR_FIRMWARE; sysIntr < BRAIN_SYSINTR_MAX; sysIntr++)
        {
            if (s_sysIntrIrqCount[sysIntr] == count)
            {
                BOOL match = TRUE;
                for (j = 0; j < count; j++)
                {
                    if (s_sysIntrToIrqs[sysIntr][j] != pIrqs[j])
                    {
                        match = FALSE;
                        break;
                    }
                }
                if (match)
                {
                    return sysIntr;
                }
            }
        }
    }

    /* Allocate first free SYSINTR slot starting at SYSINTR_FIRMWARE */
    for (sysIntr = SYSINTR_FIRMWARE; sysIntr < BRAIN_SYSINTR_MAX; sysIntr++)
    {
        if (s_sysIntrIrqCount[sysIntr] == 0U)
        {
            s_sysIntrIrqCount[sysIntr] = count;
            for (i = 0; i < count; i++)
            {
                s_sysIntrToIrqs[sysIntr][i] = pIrqs[i];
                if ((flags & (OAL_INTR_STATIC | OAL_INTR_FORCE_STATIC | OAL_INTR_TRANSLATE)) != 0U ||
                    s_irqToSysIntr[pIrqs[i]] == BRAIN_SYSINTR_UNDEFINED)
                {
                    s_irqToSysIntr[pIrqs[i]] = sysIntr;
                }
            }
            return sysIntr;
        }
    }

    return BRAIN_SYSINTR_UNDEFINED;
}

BOOL OALIntrReleaseSysIntr(UINT32 sysIntr)
{
    UINT32 i, irq;
    if (sysIntr < SYSINTR_FIRMWARE || sysIntr >= BRAIN_SYSINTR_MAX)
    {
        return FALSE;
    }
    for (i = 0; i < s_sysIntrIrqCount[sysIntr]; i++)
    {
        irq = s_sysIntrToIrqs[sysIntr][i];
        if (irq < BRAIN_IRQ_MAX && s_irqToSysIntr[irq] == sysIntr)
        {
            s_irqToSysIntr[irq] = BRAIN_SYSINTR_UNDEFINED;
        }
        s_sysIntrToIrqs[sysIntr][i] = (UINT32)OAL_INTR_IRQ_UNDEFINED;
    }
    s_sysIntrIrqCount[sysIntr] = 0;
    return TRUE;
}

BOOL OALIntrRequestIrqs(DEVICE_LOCATION *pDevLoc, UINT32 *pCount, UINT32 *pIrqs)
{
    UNREFERENCED_PARAMETER(pDevLoc);
    UNREFERENCED_PARAMETER(pCount);
    UNREFERENCED_PARAMETER(pIrqs);
    return FALSE;
}

BOOL OALIntrEnableIrqs(UINT32 count, const UINT32 *pIrqs)
{
    UINT32 i, irq, bank, pin, primIrq;

    if (pv_HWregICOLL == NULL || pIrqs == NULL)
    {
        return FALSE;
    }

    for (i = 0; i < count; i++)
    {
        irq = pIrqs[i];
        if (irq < BRAIN_ICOLL_PRIMARY_COUNT)
        {
            HW_ICOLL_INTERRUPTn_SET(irq, BM_ICOLL_INTERRUPTn_ENABLE);
        }
        else if (IsGpioIrq(irq, &bank, &pin))
        {
            primIrq = GpioBankToPrimaryIrq(bank);
            ClearGpioIrqStat(bank, (1U << pin));
            SetGpioIrqEnable(bank, (1U << pin), TRUE);
            if (primIrq < BRAIN_ICOLL_PRIMARY_COUNT)
            {
                HW_ICOLL_INTERRUPTn_SET(primIrq, BM_ICOLL_INTERRUPTn_ENABLE);
            }
        }
        else
        {
            return FALSE;
        }
    }
    return TRUE;
}

VOID OALIntrDisableIrqs(UINT32 count, const UINT32 *pIrqs)
{
    UINT32 i, irq, bank, pin;

    if (pv_HWregICOLL == NULL || pIrqs == NULL)
    {
        return;
    }

    for (i = 0; i < count; i++)
    {
        irq = pIrqs[i];
        if (irq < BRAIN_ICOLL_PRIMARY_COUNT)
        {
            HW_ICOLL_INTERRUPTn_CLR(irq, BM_ICOLL_INTERRUPTn_ENABLE | BM_ICOLL_INTERRUPTn_SOFTIRQ);
        }
        else if (IsGpioIrq(irq, &bank, &pin))
        {
            SetGpioIrqEnable(bank, (1U << pin), FALSE);
        }
    }
}

VOID OALIntrDoneIrqs(UINT32 count, const UINT32 *pIrqs)
{
    UINT32 i, irq, bank, pin, primIrq;

    if (pv_HWregICOLL == NULL || pIrqs == NULL)
    {
        return;
    }

    /* Re-enable IRQ sources WITHOUT clearing GPIO IRQSTAT, preserving edges
     * latched while the IST was running. */
    for (i = 0; i < count; i++)
    {
        irq = pIrqs[i];
        if (irq < BRAIN_ICOLL_PRIMARY_COUNT)
        {
            HW_ICOLL_INTERRUPTn_SET(irq, BM_ICOLL_INTERRUPTn_ENABLE);
        }
        else if (IsGpioIrq(irq, &bank, &pin))
        {
            SetGpioIrqEnable(bank, (1U << pin), TRUE);
            primIrq = GpioBankToPrimaryIrq(bank);
            if (primIrq < BRAIN_ICOLL_PRIMARY_COUNT)
            {
                HW_ICOLL_INTERRUPTn_SET(primIrq, BM_ICOLL_INTERRUPTn_ENABLE);
            }
        }
    }
}

BOOL OALIntrInit(VOID)
{
    UINT32 i;

    OALIntrMapInit();

    pv_HWregICOLL   = (PVOID)OALPAtoUA(CSP_BASE_REG_PA_ICOLL);
    pv_HWregPINCTRL = (PVOID)OALPAtoUA(CSP_BASE_REG_PA_PINCTRL);
    if (pv_HWregICOLL == NULL || pv_HWregPINCTRL == NULL)
    {
        OALMSG(1, (L"[INTR] ERROR: ICOLL/PINCTRL map failed\r\n"));
        return FALSE;
    }

    /* Cleanly reset ICOLL (masks all 128 primary IRQs) */
    HW_ICOLL_CTRL_SET(BM_ICOLL_CTRL_SFTRST);
    HW_ICOLL_CTRL_RD();
    HW_ICOLL_CTRL_CLR(BM_ICOLL_CTRL_SFTRST);
    HW_ICOLL_CTRL_RD();
    HW_ICOLL_CTRL_CLR(BM_ICOLL_CTRL_CLKGATE);
    HW_ICOLL_CTRL_RD();

    /* Mask all GPIO bank interrupts before enabling final IRQ */
    for (i = 0; i < BRAIN_GPIO_BANK_COUNT; i++)
    {
        SetGpioIrqEnable(i, 0xFFFFFFFFU, FALSE);
        ClearGpioIrqStat(i, 0xFFFFFFFFU);
    }

    /* Configure ARM RSE mode, no nesting, enable final IRQ/FIQ */
    HW_ICOLL_CTRL_SET(BM_ICOLL_CTRL_FIQ_FINAL_ENABLE |
                      BM_ICOLL_CTRL_IRQ_FINAL_ENABLE |
                      BM_ICOLL_CTRL_NO_NESTING       |
                      BM_ICOLL_CTRL_ARM_RSE_MODE);

    /* Give system timer highest priority (3) */
    HW_ICOLL_INTERRUPTn_SET(IRQ_TIMER0, BF_ICOLL_INTERRUPTn_PRIORITY(3));

    /* Acknowledge any lingering interrupt levels */
    HW_ICOLL_LEVELACK_WR(0x0FU);

    OALMSG(1, (L"[INTR] MIT ICOLL+GPIO ready (128 primary + 160 GPIO IRQs)\r\n"));
    return TRUE;
}

BOOL OEMInterruptEnable(DWORD sysIntr, LPVOID pvData, DWORD cbData)
{
    UINT32 count;
    const UINT32 *pIrqs;
    UNREFERENCED_PARAMETER(pvData);
    UNREFERENCED_PARAMETER(cbData);

    if (sysIntr == SYSINTR_RESCHED)
    {
        return TRUE;
    }
    if (!OALIntrTranslateSysIntr(sysIntr, &count, &pIrqs))
    {
        return FALSE;
    }
    return OALIntrEnableIrqs(count, pIrqs);
}

VOID OEMInterruptDisable(DWORD sysIntr)
{
    UINT32 count;
    const UINT32 *pIrqs;

    if (OALIntrTranslateSysIntr(sysIntr, &count, &pIrqs))
    {
        OALIntrDisableIrqs(count, pIrqs);
    }
}

VOID OEMInterruptDone(DWORD sysIntr)
{
    UINT32 count;
    const UINT32 *pIrqs;

    if (OALIntrTranslateSysIntr(sysIntr, &count, &pIrqs))
    {
        OALIntrDoneIrqs(count, pIrqs);
    }
}

VOID OEMInterruptMask(DWORD sysIntr, BOOL fDisable)
{
    UINT32 count;
    const UINT32 *pIrqs;

    if (!OALIntrTranslateSysIntr(sysIntr, &count, &pIrqs))
    {
        return;
    }
    if (fDisable)
    {
        OALIntrDisableIrqs(count, pIrqs);
    }
    else
    {
        OALIntrEnableIrqs(count, pIrqs);
    }
}

ULONG OEMInterruptHandler(ULONG ra)
{
    UINT32 sysIntr = SYSINTR_NOP;
    UINT32 primIrq, effIrq, prio;
    UINT32 bank, stat, pin;

    UNREFERENCED_PARAMETER(ra);

    /* Reading HW_ICOLL_VECTOR signals in-service in ARM_RSE_MODE */
    primIrq = (HW_ICOLL_VECTOR_RD() >> 2) & 0x7FU;
    prio    = HW_ICOLL_INTERRUPTn_RD(primIrq) & BM_ICOLL_INTERRUPTn_PRIORITY;

    if (primIrq == IRQ_TIMER0)
    {
        sysIntr = OALTimerIntrHandler();
    }
    else
    {
        effIrq = primIrq;
        bank = PrimaryIrqToGpioBank(primIrq);
        if (bank < BRAIN_GPIO_BANK_COUNT)
        {
            stat = ReadGpioIrqStat(bank);
            if (stat == 0U)
            {
                effIrq = (UINT32)OAL_INTR_IRQ_UNDEFINED;
            }
            else
            {
                /* Find lowest set pending GPIO pin */
                pin = 0U;
                while (((stat & (1U << pin)) == 0U) && (pin < 32U))
                {
                    pin++;
                }
                if (pin < 32U)
                {
                    SetGpioIrqEnable(bank, (1U << pin), FALSE);
                    ClearGpioIrqStat(bank, (1U << pin));
                    effIrq = IRQ_GPIO0_PIN0 + (bank * 32U) + pin;
                }
                else
                {
                    effIrq = (UINT32)OAL_INTR_IRQ_UNDEFINED;
                }
            }
        }
        else
        {
            /* Mask primary non-GPIO IRQ until IST calls InterruptDone() */
            HW_ICOLL_INTERRUPTn_CLR(primIrq, BM_ICOLL_INTERRUPTn_ENABLE);
        }

        if (effIrq < BRAIN_IRQ_MAX)
        {
            sysIntr = OALIntrTranslateIrq(effIrq);
            if (sysIntr == BRAIN_SYSINTR_UNDEFINED)
            {
                sysIntr = SYSINTR_NOP;
            }
            else if (s_sysIntrIrqCount[sysIntr] > 1U)
            {
                /* Mask all companion IRQs for multi-IRQ SYSINTR until InterruptDone */
                OALIntrDisableIrqs(s_sysIntrIrqCount[sysIntr], s_sysIntrToIrqs[sysIntr]);
            }
        }
    }

    /* CRITICAL FIX: Always acknowledge using the saved PRIMARY ICOLL IRQ priority */
    HW_ICOLL_LEVELACK_WR(1U << prio);
    return sysIntr;
}

VOID OEMInterruptHandlerFIQ(VOID)
{
}
