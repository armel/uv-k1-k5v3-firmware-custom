/* Sonde paged overlay: the resident sample loop plus five leaves, one at a
 * time in the window: 0 the keys and the screen, 1 to 4 the M10, M20, MRZ
 * and RS41 decoders. Each decoder leaf opens with its sonde_ops_t (its
 * .sonde_ops section first), which the root reads at the window's address.
 * Writable data stays in the root (any leaf .data/.bss lands there too). */
APP_VMA       = DEFINED(APP_VMA) ? APP_VMA : 0x20000280;
APP_LENGTH    = 0x1000;
LEAF_WIN_SIZE = DEFINED(LEAF_WIN_SIZE) ? LEAF_WIN_SIZE : 0x880;
LEAF_WIN_VMA  = APP_VMA + APP_LENGTH - LEAF_WIN_SIZE;

ENTRY(app_main)

MEMORY { APP (rwx) : ORIGIN = APP_VMA, LENGTH = APP_LENGTH }

SECTIONS {
    .app APP_VMA : {
        KEEP(*(.text.entry))
        EXCLUDE_FILE(*leaf*.o) *(.text .text.*)
        EXCLUDE_FILE(*leaf*.o) *(.rodata .rodata.*)
        . = ALIGN(4);
        *(.data .data.*)
        . = ALIGN(4);
        *(.bss .bss.* COMMON)
        . = ALIGN(4);
    } > APP

    __app_end = .;
    ASSERT(__app_end <= LEAF_WIN_VMA, "Sonde root overlaps the leaf window")
    ASSERT(LEAF_WIN_SIZE % 4 == 0, "LEAF_WIN_SIZE must be a multiple of 4")

    OVERLAY LEAF_WIN_VMA : NOCROSSREFS {
        .leaf0 { *leaf0.o(.text .text.* .rodata .rodata.*) }
        .leaf1 { KEEP(*leaf1.o(.sonde_ops)) *leaf1.o(.text .text.* .rodata .rodata.*) }
        .leaf2 { KEEP(*leaf2.o(.sonde_ops)) *leaf2.o(.text .text.* .rodata .rodata.*) }
        .leaf3 { KEEP(*leaf3.o(.sonde_ops)) *leaf3.o(.text .text.* .rodata .rodata.*) }
        .leaf4 { KEEP(*leaf4.o(.sonde_ops)) *leaf4.o(.text .text.* .rodata .rodata.*) }
    } > APP

    /* The loaded decoder's interface, whichever leaf holds the window. */
    sonde_ops = LEAF_WIN_VMA;
    ASSERT(sonde_m10 == LEAF_WIN_VMA && sonde_m20 == LEAF_WIN_VMA &&
           sonde_mrz == LEAF_WIN_VMA && sonde_rs41 == LEAF_WIN_VMA,
           "each decoder leaf must open with its sonde_ops_t")

    /DISCARD/ : { *(.ARM.exidx*) *(.ARM.extab*) *(.eh_frame*) *(.comment) *(.note.*) }
}
