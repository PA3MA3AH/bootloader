ENTRY(_start)
PHDRS {
    code PT_LOAD FLAGS(5);
    data PT_LOAD FLAGS(6);
}
SECTIONS {
    . = 0x00007f8000200000;
    .text : ALIGN(16) {
        *(.text.start)
        *(.text*)
        *(.ltext*)
        *(.rodata*)
        *(.lrodata*)
    } :code
    . = ALIGN(4096);
    .data : {
        *(.data*)
        *(.ldata*)
    } :data
    .bss : {
        *(.bss*)
        *(.lbss*)
        *(COMMON)
    } :data
    /DISCARD/ : {
        *(.comment)
        *(.note*)
        *(.eh_frame*)
    }
}
