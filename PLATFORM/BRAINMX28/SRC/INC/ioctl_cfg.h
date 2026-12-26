/*
 * MIT License - SHARP Brain CE 6.0 BSP (BRAINMX28)
 *
 * OAL IOCTL identifiers and platform metadata for PW-SH1.
 */

#ifndef __IOCTL_CFG_H
#define __IOCTL_CFG_H

#ifdef __cplusplus
extern "C" {
#endif

#define IOCTL_PLATFORM_TYPE                 (L"SHARP Brain PW-SH1")
#define IOCTL_PLATFORM_OEM                  (L"BRAINMX28 Clean-Room BSP")

#define IOCTL_PROCESSOR_VENDOR              (L"NXP/Freescale")
#define IOCTL_PROCESSOR_NAME                (L"i.MX28")
#define IOCTL_PROCESSOR_CORE                (L"ARM926EJ-S")

#define IOCTL_PROCESSOR_INSTRUCTION_SET     (0)
#define IOCTL_PROCESSOR_CLOCK_SPEED         (0)

/* Custom Brain BSP IOCTLs (no RTC persistent register writes) */
#define IOCTL_BRAIN_GET_BOOT_STATE  CTL_CODE(FILE_DEVICE_HAL, 3100, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_BRAIN_LCD_HANDOFF     CTL_CODE(FILE_DEVICE_HAL, 3101, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_BRAIN_READ_RINGLOG    CTL_CODE(FILE_DEVICE_HAL, 3102, METHOD_BUFFERED, FILE_ANY_ACCESS)

BOOL BrainIoCtlGetBootState(UINT32 code, VOID *pIn, UINT32 inSize,
                            VOID *pOut, UINT32 outSize, UINT32 *pOutSize);
BOOL BrainIoCtlLcdHandoff(UINT32 code, VOID *pIn, UINT32 inSize,
                          VOID *pOut, UINT32 outSize, UINT32 *pOutSize);
BOOL BrainIoCtlReadRingLog(UINT32 code, VOID *pIn, UINT32 inSize,
                           VOID *pOut, UINT32 outSize, UINT32 *pOutSize);

#ifdef __cplusplus
}
#endif

#endif /* __IOCTL_CFG_H */
