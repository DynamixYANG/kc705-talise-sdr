/* JTAG-loadable application only. KC705 reserves 0x80000000..0x83ffffff for
 * firmware. Link 16 MiB into that window to avoid the existing BSP image. */
ENTRY(_start)
MEMORY {
    DDR (rwx) : ORIGIN = 0x81000000, LENGTH = 16M
}
PHDRS {
    text PT_LOAD FLAGS(5);
    data PT_LOAD FLAGS(6);
}
SECTIONS {
    .text : {
        KEEP(*(.text.start))
        *(.text .text.* .gnu.linkonce.t.*)
    } > DDR :text
    .rodata : {
        *(.rodata .rodata.* .gnu.linkonce.r.*)
        . = ALIGN(8);
        _SDA2_BASE_ = .;
        *(.sdata2 .sdata2.* .sbss2 .sbss2.*)
    } > DDR :text
    .data ALIGN(0x1000) : {
        *(.data .data.* .gnu.linkonce.d.*)
        . = ALIGN(8);
        _SDA_BASE_ = .;
        *(.sdata .sdata.*)
    } > DDR :data
    .bss (NOLOAD) : {
        . = ALIGN(8);
        __bss_start = .;
        *(.sbss .sbss.* .bss .bss.* COMMON)
        . = ALIGN(8);
        __bss_end = .;
    } > DDR :data
    .heap_stack (NOLOAD) : {
        . = ALIGN(16);
        _heap = .;
        . += 0x10000;
        _heap_end = .;
        . += 0x4000;
        _stack = .;
    } > DDR :data
}
