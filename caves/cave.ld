SECTIONS {
    . = 0x0;
    .ctx : {
        *(.ctx)
        . = ALIGN(0x400);
    }
    .text : {
        *(.text*)
    }
    .rodata : {
        *(.rodata*)
    }
    /DISCARD/ : {
        *(.eh_frame*)
        *(.comment*)
        *(.note*)
        *(.bss*)
        *(.data*)
    }
}
