OUTPUT_FORMAT("elf32-i386")
OUTPUT_ARCH(i386)
ENTRY(main)

/* CPU ROM image (256K): code from 00000h (segment 0), .data's initial values at 10000h,
   the timing test's jump chain at 20000h (segment 2000h), the reset vector at 3FFF0h (FFFF0h
   through the ROM mirror). .data and .bss run from work RAM at A0000h (segment A000h). */
SECTIONS
{
    . = 0x0;

    .text 0x00000 : {
        KEEP(*(.vectors .vectors.*));
        . = ALIGN(4);
        *(.entry.text);
        *(.text);
        *(.text.*);
        . = ALIGN(16);
    }

    .data 0x0000 : AT(0xa0000) {
        data_start = . ;
        /* the timing test's results first, at A0000h, where the simulator reads them */
        KEEP(*(.results));
        *(.rodata .rodata.*);
        *(.data .data.*);
        data_end = . ;

        . = ALIGN(4);
        bss_start = . ;
        *(.bss .bss.*);
        *(COMMON);
        bss_end = . ;
        . = ALIGN(16);
    }

    .hops 0x0000 : AT(0x20000) {
        KEEP(*(.hops));
    }

    .reset 0xfff0 : AT(0x3fff0) {
        *(.reset.text);
    }

    /* CPU ROM 3F000h-3F7FFh is the debug link's PicoROM register block (src/debug_link.c) */
    ASSERT(LOADADDR(.hops) + SIZEOF(.hops) <= 0x3f000, "ROM image overlaps the debug link block")

    /* Throw away everything else. */
    /DISCARD/ : { *(*) }
}
