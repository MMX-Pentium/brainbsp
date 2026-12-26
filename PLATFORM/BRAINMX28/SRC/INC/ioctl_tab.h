/*
 * MIT License - SHARP Brain CE 6.0 BSP (BRAINMX28)
 *
 * OAL IOCTL dispatch table entries.
 */

#include <oal_ioctl_tab.h>

{ IOCTL_HAL_POSTINIT,           0,  OALIoCtlHalPostInit     },
{ IOCTL_HAL_PRESUSPEND,         0,  OALIoCtlHalPresuspend   },
{ IOCTL_BRAIN_GET_BOOT_STATE,   0,  BrainIoCtlGetBootState  },
{ IOCTL_BRAIN_LCD_HANDOFF,      0,  BrainIoCtlLcdHandoff    },
{ IOCTL_BRAIN_READ_RINGLOG,     0,  BrainIoCtlReadRingLog   },
{ 0,                            0,  NULL                    }
