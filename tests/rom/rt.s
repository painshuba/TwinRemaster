    .syntax unified
    .thumb
    .macro divmod64 name, impl
    .global \name
    .thumb_func
\name:
    push {r4, lr}
    sub sp, #24
    add r4, sp, #8
    str r4, [sp]
    bl \impl
    ldr r0, [sp, #8]
    ldr r1, [sp, #12]
    ldr r2, [sp, #16]
    ldr r3, [sp, #20]
    add sp, #24
    pop {r4, pc}
    .endm
    divmod64 __aeabi_ldivmod, sdiv64
    divmod64 __aeabi_uldivmod, udiv64
