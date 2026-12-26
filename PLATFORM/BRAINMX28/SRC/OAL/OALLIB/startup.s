; MIT License - SHARP Brain CE 6.0 BSP (BRAINMX28)
; ARM926EJ-S StartUp entry point for PW-SH1 (i.MX28).
;
; Captures entry CPU/MMU state, cleanly flushes caches + Drain Write Buffer + clears
; FCSE PID, safely transitions out of MMU if EBOOT entered with MMU ON, zero-fills
; and populates BRAIN_BOOT_STATE at PA 0x400F8000 (after MMU is OFF), and branches
; to KernelStart(PA(g_oalAddressTable)).

        OPT     2
        INCLUDE kxarm.h
        OPT     1

        IMPORT  KernelStart

BRAIN_BOOT_STATE_PA     EQU     0x400F8000
BRAIN_BOOT_STATE_MAGIC  EQU     0x42524E31

        STARTUPTEXT
        LEAF_ENTRY StartUp

        ; Snapshot approximate entry PC, CPSR, SP before altering state
        mov     r4, pc
        mrs     r5, cpsr
        mov     r6, sp

        ; Enter SVC32 mode with IRQ and FIQ disabled
        bic     r0, r5, #0x1F
        orr     r0, r0, #0xD3
        msr     cpsr_c, r0

        ; Read CP15 Control (c1), TTB (c2), FCSE PID (c13)
        mrc     p15, 0, r7, c1, c0, 0
        mrc     p15, 0, r8, c2, c0, 0
        mrc     p15, 0, r9, c13, c0, 0

        tst     r7, #1
        movne   r11, #1
        moveq   r11, #0

        ; Clean and invalidate entire D-cache (ARM926EJ-S test-clean-invalidate)
CleanDCacheLoop
        mrc     p15, 0, r15, c7, c14, 3
        bne     CleanDCacheLoop

        ; Drain write buffer (required before disabling caches/MMU on ARM926EJ-S)
        mov     r0, #0
        mcr     p15, 0, r0, c7, c10, 4

        ; Clear FCSE PID to 0
        mcr     p15, 0, r0, c13, c0, 0

        ; Invalidate I-cache and unified/I/D TLBs
        mcr     p15, 0, r0, c7, c5, 0
        mcr     p15, 0, r0, c8, c7, 0

        ; Check if MMU is currently enabled (r7 bit 0)
        tst     r7, #1
        beq     MmuAlreadyOff

        ; MMU ON fallback path: build temporary 1 MiB identity section for PA(MmuOffCode)
        ldr     r1, =0xFFFFC000
        and     r2, r8, r1              ; TTB PA
        add     r2, r2, #0x60000000     ; TTB UA (in 0xA0000000 window)

        adr     r3, MmuOffCode          ; Current VA of MmuOffCode
        bic     r3, r3, #0xE0000000     ; Offset within 512M window
        add     r3, r3, #0x40000000     ; Physical address of MmuOffCode
        ldr     r1, =0xFFF00000
        and     r0, r3, r1              ; 1 MiB aligned PA
        orr     r1, r0, #(1 :SHL: 10)   ; Section descriptor: AP=RW priv
        orr     r1, r1, #2              ; Section descriptor: 1 MiB section, uncached
        orr     r2, r2, r0, LSR #18     ; &L1D[PA >> 20]
        str     r1, [r2]

        mov     r0, #0
        mcr     p15, 0, r0, c7, c10, 4  ; Drain write buffer
        mcr     p15, 0, r0, c8, c7, 0   ; Invalidate TLBs
        mov     pc, r3                  ; Jump to identity-mapped physical address

MmuAlreadyOff
MmuOffCode
        ; Disable MMU, D-cache, I-cache, write buffer, ROM/System protection; enable align check
        mrc     p15, 0, r0, c1, c0, 0
        bic     r0, r0, #(1 :SHL: 12)   ; I-cache off
        bic     r0, r0, #(1 :SHL: 9)    ; ROM protection off
        bic     r0, r0, #(1 :SHL: 8)    ; System protection off
        bic     r0, r0, #(1 :SHL: 3)    ; Write buffer off
        bic     r0, r0, #(1 :SHL: 2)    ; D-cache off
        orr     r0, r0, #(1 :SHL: 1)    ; Alignment fault on
        bic     r0, r0, #(1 :SHL: 0)    ; MMU off
        mcr     p15, 0, r0, c1, c0, 0

        mov     r0, #0
        mcr     p15, 0, r0, c8, c7, 0   ; Flush TLBs after MMU disable
        mcr     p15, 0, r0, c7, c5, 0   ; Flush I-cache

        ; Now safely at PA with MMU OFF: zero 128-byte BRAIN_BOOT_STATE and store snapshot
        ldr     r10, =BRAIN_BOOT_STATE_PA
        mov     r0, #0
        mov     r1, #0
ZeroBootStateLoop
        str     r0, [r10, r1]
        add     r1, r1, #4
        cmp     r1, #0x80
        blt     ZeroBootStateLoop

        ldr     r0, =BRAIN_BOOT_STATE_MAGIC
        str     r0,  [r10, #0x00]
        str     r4,  [r10, #0x04]
        str     r5,  [r10, #0x08]
        str     r6,  [r10, #0x0C]
        str     r7,  [r10, #0x10]
        str     r8,  [r10, #0x14]
        str     r9,  [r10, #0x18]
        str     r11, [r10, #0x1C]

        ; Pass physical address of g_oalAddressTable in r0 to CE KernelStart
        add     r0, pc, #g_oalAddressTable - (. + 8)
        b       KernelStart
        nop
        nop
        nop
        nop

StartUpStall
        b       StartUpStall

        INCLUDE oemaddrtab_cfg.inc

        END
