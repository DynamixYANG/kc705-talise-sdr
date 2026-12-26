// SPDX-License-Identifier: MIT
/* Entry point for XSCT "dow" into reserved DDR, with the CPU halted.
 * Initialize the C ABI without replacing the FPGA design's BRAM vectors. */
    .section .text.start,"ax",@progbits
    .global _start
    .type _start,@function
_start:
    mfs   r18,rmsr
    andni r18,r18,0x1a2 /* IE, instruction/data cache enables, and exception enable */
    mts   rmsr,r18
    nop
    nop

    addik r1,r0,_stack-32
    addik r2,r0,_SDA2_BASE_
    addik r13,r0,_SDA_BASE_
    addik r5,r0,__bss_start
    addik r6,r0,__bss_end
.Lclear_bss:
    rsub  r18,r5,r6
    blei  r18,.Lstart_c
    swi   r0,r5,0
    addik r5,r5,4
    bri   .Lclear_bss
.Lstart_c:
    addik r5,r0,0
    addik r6,r0,0
    addik r7,r0,0
    brlid r15,main
    nop
.Lhalt:
    bri   .Lhalt
    .size _start,.-_start
