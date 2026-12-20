APP_VMA       = DEFINED(APP_VMA) ? APP_VMA : 0x20000280;
APP_LENGTH    = 0x1000;
LEAF_WIN_SIZE = DEFINED(LEAF_WIN_SIZE) ? LEAF_WIN_SIZE : 0xB04;
LEAF_WIN_VMA  = APP_VMA + APP_LENGTH - LEAF_WIN_SIZE;

ENTRY(app_main)

MEMORY { APP (rwx) : ORIGIN = APP_VMA, LENGTH = APP_LENGTH }

SECTIONS {
    .app APP_VMA : {
        KEEP(*(.text.entry))
        EXCLUDE_FILE(*leaf*.o) *(.text .text.*)
        EXCLUDE_FILE(*leaf*.o) *(.rodata .rodata.*)
        . = ALIGN(4);
        EXCLUDE_FILE(*leaf*.o) *(.data .data.*)
        . = ALIGN(4);
    } > APP

    /* Keep GNU ld's synthetic, normally empty sections out of the middle of
     * the OVERLAY. Its orphan-placement heuristic otherwise inserts them
     * after leaf3 and restarts the automatic LMA sequence at leaf4. */
    .glue_7        : { *(.glue_7) } > APP
    .glue_7t       : { *(.glue_7t) } > APP
    .vfp11_veneer  : { *(.vfp11_veneer) } > APP
    .v4_bx         : { *(.v4_bx) } > APP
    .iplt          : { *(.iplt) } > APP
    .igot.plt      : { *(.igot.plt) } > APP
    .rel.dyn       : { *(.rel.dyn) *(.rel.iplt) } > APP

    /* The loader zeroes the whole overlay before it copies the root in, so the
     * root's .bss takes no bytes of the image (objcopy -j .app), only its room
     * before the leaf window: the ASSERT below checks that room. */
    .app_bss (NOLOAD) : {
        EXCLUDE_FILE(*leaf*.o) *(.bss .bss.* COMMON)
        . = ALIGN(4);
    } > APP

    __app_end = .;
    ASSERT(__app_end <= LEAF_WIN_VMA, "APRS root/state overlaps the leaf window")
    ASSERT(LEAF_WIN_SIZE % 4 == 0, "leaf window must be word aligned")

    /* The leaf binaries are extracted section by section; their ELF LMA is
     * otherwise irrelevant. Give ld one explicit consecutive load range so
     * zero-sized orphan sections cannot reset it halfway through the overlay. */
    OVERLAY LEAF_WIN_VMA : NOCROSSREFS AT (APP_VMA + APP_LENGTH) {
        .leaf0 { KEEP(*leaf_rx.o(.aprs_ops)) *leaf_rx.o(.text .text.* .rodata .rodata.* .data .data.* .bss .bss.* COMMON) }
        .leaf1 { KEEP(*leaf_msg.o(.aprs_ops)) *leaf_msg.o(.text .text.* .rodata .rodata.* .data .data.* .bss .bss.* COMMON) }
        .leaf2 { KEEP(*leaf_tx.o(.aprs_ops)) *leaf_tx.o(.text .text.* .rodata .rodata.* .data .data.* .bss .bss.* COMMON) }
        .leaf3 {
            KEEP(*leaf_codec.o(.aprs_ops))
            *leaf_codec.o(.text .text.* .rodata .rodata.* .data .data.* .bss .bss.* COMMON)
            *leaf_modem.o(.text .text.* .rodata .rodata.* .data .data.* .bss .bss.* COMMON)
        }
        .leaf4 { KEEP(*leaf_edit.o(.aprs_ops)) *leaf_edit.o(.text .text.* .rodata .rodata.* .data .data.* .bss .bss.* COMMON) }
        .leaf5 { KEEP(*leaf_edit_render.o(.aprs_ops)) *leaf_edit_render.o(.text .text.* .rodata .rodata.* .data .data.* .bss .bss.* COMMON) }
        .leaf6 { KEEP(*leaf_digi.o(.aprs_ops)) *leaf_digi.o(.text .text.* .rodata .rodata.* .data .data.* .bss .bss.* COMMON) }
    } > APP

    aprs_ops = LEAF_WIN_VMA;
    ASSERT(aprs_rx_ops == LEAF_WIN_VMA && aprs_msg_ops == LEAF_WIN_VMA &&
           aprs_tx_ops == LEAF_WIN_VMA && aprs_transport_ops == LEAF_WIN_VMA &&
           aprs_edit_ops == LEAF_WIN_VMA && aprs_edit_render_ops == LEAF_WIN_VMA &&
           aprs_digi_ops == LEAF_WIN_VMA,
           "every APRS leaf must open with aprs_leaf_ops_t")

    /DISCARD/ : { *(.ARM.exidx*) *(.ARM.extab*) *(.eh_frame*) *(.comment) *(.note.*) }
}
