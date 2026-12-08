/* MiniOS MiniCC runtime blob linker script.
 * Fixed UMP1 virtual base 0x00400000.  All mutable runtime state is merged
 * into .data so the produced rt_blob.bin has no external runtime BSS.
 */
OUTPUT_FORMAT(elf32-i386)
ENTRY(_start)

SECTIONS
{
    . = 0x00400000;

    .ump_header : {
        KEEP(*(.ump_header))
    }

    .text : ALIGN(16) {
        *(.text)
        *(.text.*)
    }

    .rodata : ALIGN(16) {
        *(.rodata)
        *(.rodata.*)
        __init_array_start = .;
        KEEP(*(.init_array*))
        __init_array_end = .;
    }

    .data : ALIGN(16) {
        *(.data)
        *(.data.*)
        *(.bss)
        *(.bss.*)
        *(COMMON)
        /* Force the linker to emit the merged zero-filled tail into the file. */
        LONG(0)
    }

    __image_end = .;

    . = ALIGN(16);
    __bss_start = .;
    __bss_end = .;
    __bss_size = 0;

    __entry_offset = _start - 0x00400000;
    __image_size   = __image_end - 0x00400000;
    __ro_size      = 0;

    /DISCARD/ : {
        *(.eh_frame)
        *(.eh_frame_hdr)
        *(.comment)
        *(.note*)
    }
}
