/*
 * MIT License - SHARP Brain CE 6.0 BSP (BRAINMX28)
 *
 * Clean-room strictly READ-ONLY Battery & AC/5V status PDD for PW-SH1 (i.MX28).
 *
 * Hardware safety invariants:
 *   - Reads ONLY HW_POWER_BATTMONITOR (+0xE0) and HW_POWER_STS (+0xC0).
 *   - NEVER writes any PMU, DCDC, VDDD/VDDIO/VDDA, charger, or LRADC register.
 *   - Zero contention with 4-wire LRADC touchscreen driver (touch_brain_lradc.c).
 */

#pragma warning(push)
#pragma warning(disable: 4100 4115 4127 4201 4204 4214)
#include <windows.h>
#include <ceddk.h>
#include <battimpl.h>
#include <battery.h>
#pragma warning(pop)

/* i.MX28 POWER block physical base and read-only status register offsets */
#define MX28_PA_POWER                   0x80044000UL
#define MX28_POWER_MAP_SIZE             0x00001000UL

#define REG_POWER_STS                   0x0C0U
#define REG_POWER_BATTMONITOR           0x0E0U

#define POWER_STS_VBUSVALID0            0x00000002U  /* bit 1 */
#define POWER_STS_VDD5V_GT_VDDIO        0x00000020U  /* bit 5 */
#define POWER_STS_CHRGSTS               0x00000800U  /* bit 11 */
#define POWER_BATTMON_VAL_MASK          0x03FF0000U  /* bits [25:16], 8 mV/LSB */
#define POWER_BATTMON_VAL_SHIFT         16U

/* Piecewise-linear 1S Li-Ion voltage-to-percent anchors (mV) */
#define BATT_MV_EMPTY                   3400U
#define BATT_MV_LOW                     3600U
#define BATT_MV_MID                     3750U
#define BATT_MV_HIGH                    3900U
#define BATT_MV_NEAR_FULL               4050U
#define BATT_MV_FULL                    4150U

static volatile UINT8 *s_powerBase = NULL;

static __inline UINT32 PwrRd(UINT32 off)
{
    return *(volatile UINT32 *)(s_powerBase + off);
}

static BYTE VoltageToPercent(UINT32 mv)
{
    if (mv <= BATT_MV_EMPTY)
    {
        return 0;
    }
    if (mv < BATT_MV_LOW)
    {
        return (BYTE)(((mv - BATT_MV_EMPTY) * 15U) / (BATT_MV_LOW - BATT_MV_EMPTY));
    }
    if (mv < BATT_MV_MID)
    {
        return (BYTE)(15U + (((mv - BATT_MV_LOW) * 25U) / (BATT_MV_MID - BATT_MV_LOW)));
    }
    if (mv < BATT_MV_HIGH)
    {
        return (BYTE)(40U + (((mv - BATT_MV_MID) * 30U) / (BATT_MV_HIGH - BATT_MV_MID)));
    }
    if (mv < BATT_MV_NEAR_FULL)
    {
        return (BYTE)(70U + (((mv - BATT_MV_HIGH) * 20U) / (BATT_MV_NEAR_FULL - BATT_MV_HIGH)));
    }
    if (mv < BATT_MV_FULL)
    {
        return (BYTE)(90U + (((mv - BATT_MV_NEAR_FULL) * 10U) / (BATT_MV_FULL - BATT_MV_NEAR_FULL)));
    }
    return 100;
}

BOOL WINAPI BatteryPDDInitialize(LPCTSTR pszRegistryContext)
{
    PHYSICAL_ADDRESS pa;
    UINT32 sts, mon, mv;

    UNREFERENCED_PARAMETER(pszRegistryContext);

    if (s_powerBase == NULL)
    {
        pa.QuadPart = MX28_PA_POWER;
        s_powerBase = (volatile UINT8 *)MmMapIoSpace(pa, MX28_POWER_MAP_SIZE, FALSE);
        if (s_powerBase == NULL)
        {
            RETAILMSG(1, (L"[BATT] ERROR: MmMapIoSpace(POWER) failed\r\n"));
            return FALSE;
        }
    }

    sts = PwrRd(REG_POWER_STS);
    mon = PwrRd(REG_POWER_BATTMONITOR);
    mv  = ((mon & POWER_BATTMON_VAL_MASK) >> POWER_BATTMON_VAL_SHIFT) * 8U;
    RETAILMSG(1, (L"[BATT] Read-only PMU monitor ready (STS=0x%08X MON=0x%08X Vbatt=%umV)\r\n",
                  sts, mon, mv));
    return TRUE;
}

void WINAPI BatteryPDDDeinitialize(void)
{
    if (s_powerBase != NULL)
    {
        MmUnmapIoSpace((PVOID)s_powerBase, MX28_POWER_MAP_SIZE);
        s_powerBase = NULL;
    }
}

void WINAPI BatteryPDDResume(void)
{
}

void WINAPI BatteryPDDPowerHandler(BOOL bOff)
{
    UNREFERENCED_PARAMETER(bOff);
}

BOOL WINAPI BatteryPDDGetStatus(PSYSTEM_POWER_STATUS_EX2 pstatus,
                                PBOOL pfBatteriesChangedSinceLastCall)
{
    UINT32 sts, mon, mv;
    BOOL acOnline, charging;
    BYTE pct, flag;

    if (pstatus == NULL || pfBatteriesChangedSinceLastCall == NULL)
    {
        return FALSE;
    }

    memset(pstatus, 0, sizeof(*pstatus));
    pstatus->ACLineStatus             = AC_LINE_UNKNOWN;
    pstatus->BatteryFlag              = BATTERY_FLAG_UNKNOWN;
    pstatus->BatteryLifePercent       = BATTERY_PERCENTAGE_UNKNOWN;
    pstatus->BatteryLifeTime          = BATTERY_LIFE_UNKNOWN;
    pstatus->BatteryFullLifeTime      = BATTERY_LIFE_UNKNOWN;
    pstatus->BackupBatteryFlag        = BATTERY_FLAG_UNKNOWN;
    pstatus->BackupBatteryLifePercent = BATTERY_PERCENTAGE_UNKNOWN;
    pstatus->BackupBatteryLifeTime    = BATTERY_LIFE_UNKNOWN;
    pstatus->BackupBatteryFullLifeTime = BATTERY_LIFE_UNKNOWN;
    pstatus->BatteryChemistry         = BATTERY_CHEMISTRY_LION;
    *pfBatteriesChangedSinceLastCall  = FALSE;

    if (s_powerBase == NULL)
    {
        return FALSE;
    }

    sts = PwrRd(REG_POWER_STS);
    mon = PwrRd(REG_POWER_BATTMONITOR);
    mv  = ((mon & POWER_BATTMON_VAL_MASK) >> POWER_BATTMON_VAL_SHIFT) * 8U;

    acOnline = ((sts & (POWER_STS_VDD5V_GT_VDDIO | POWER_STS_VBUSVALID0)) != 0U) ? TRUE : FALSE;
    charging = ((sts & POWER_STS_CHRGSTS) != 0U) ? TRUE : FALSE;

    pstatus->ACLineStatus = acOnline ? AC_LINE_ONLINE : AC_LINE_OFFLINE;

    /* Sanity bounds for 1S Li-Ion pack (1.8 V .. 5.0 V) */
    if (mv >= 1800U && mv <= 5000U)
    {
        pct = VoltageToPercent(mv);
        pstatus->BatteryLifePercent = pct;
        pstatus->BatteryVoltage     = mv;

        if (pct >= 66U)
        {
            flag = BATTERY_FLAG_HIGH;
        }
        else if (pct >= 20U)
        {
            flag = BATTERY_FLAG_LOW;
        }
        else
        {
            flag = BATTERY_FLAG_CRITICAL;
        }
        if (charging)
        {
            flag |= BATTERY_FLAG_CHARGING;
        }
        pstatus->BatteryFlag = flag;
    }
    else
    {
        pstatus->BatteryFlag = acOnline ? BATTERY_FLAG_NO_BATTERY : BATTERY_FLAG_UNKNOWN;
    }

    return TRUE;
}

LONG BatteryPDDGetLevels(void)
{
    /* Main battery supports 3 levels (High/Low/Critical); no backup battery */
    return MAKELONG(3, 0);
}

BOOL BatteryPDDSupportsChangeNotification(void)
{
    return FALSE;
}
