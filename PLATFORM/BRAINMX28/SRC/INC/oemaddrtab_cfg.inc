; MIT License - SHARP Brain CE 6.0 BSP (BRAINMX28)
; ARM OEMAddressTable for PW-SH1 (i.MX28, 128 MiB LPDDR + 128 KiB OCRAM + SoC regs)
;
; Format: DCD cached_VA, physical_PA, size_in_MB
; Uncached alias is automatically cached_VA + 0x20000000 by CE ARM KernelStart.

        EXPORT  g_oalAddressTable[DATA]

        ALIGN
g_oalAddressTable
        DCD     0x90000000, 0x80000000, 1       ; SoC registers (UA: 0xB0000000)
        DCD     0x80000000, 0x40000000, 128     ; 128 MiB LPDDR (UA: 0xA0000000)
        DCD     0x88000000, 0x00000000, 1       ; 128 KiB OCRAM (UA: 0xA8000000)
        DCD     0x00000000, 0x00000000, 0       ; Table terminator

        END
