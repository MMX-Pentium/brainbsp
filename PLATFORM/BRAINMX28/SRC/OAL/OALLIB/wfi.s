; MIT License - SHARP Brain CE 6.0 BSP (BRAINMX28)
; ARM926EJ-S errata-safe Wait-For-Interrupt helper for OEMIdle.
; Drains write buffer, masks FIQ, disables I-cache across WFI (preserving D-cache),
; then restores CP15 control and CPSR on wake.

        OPT     2
        INCLUDE kxarm.h
        OPT     1

        TEXTAREA

        LEAF_ENTRY OALCPUEnterWFI
        mov     r0, #0
        mcr     p15, 0, r0, c7, c10, 4          ; Drain write buffer

        mrs     r3, cpsr                        ; Save CPSR (IRQ already disabled by OEMIdle)
        orr     r12, r3, #0x40                  ; Mask FIQ across WFI
        msr     cpsr_c, r12

        mrc     p15, 0, r1, c1, c0, 0           ; Save CP15 control
        bic     r2, r1, #(1 :SHL: 12)           ; Disable I-cache for ARM926 WFI errata
        mcr     p15, 0, r2, c1, c0, 0

        mcr     p15, 0, r0, c7, c0, 4           ; Wait For Interrupt (WFI)
        nop
        nop
        nop
        nop

        mcr     p15, 0, r1, c1, c0, 0           ; Restore CP15 control (I-cache)
        msr     cpsr_c, r3                      ; Restore CPSR
        mov     pc, lr
        ENTRY_END OALCPUEnterWFI

        END
