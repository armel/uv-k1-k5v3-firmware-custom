/* AirCopy paged overlay: compact setup root plus UI/transfer phase leaves. */
APP_VMA       = DEFINED(APP_VMA) ? APP_VMA : 0x20000280;
APP_LENGTH    = 0x1000;
LEAF_WIN_SIZE = DEFINED(LEAF_WIN_SIZE) ? LEAF_WIN_SIZE : 0x08E0;
LEAF_WIN_VMA  = APP_VMA + APP_LENGTH - LEAF_WIN_SIZE;

ENTRY(app_main)
MEMORY { APP (rwx) : ORIGIN = APP_VMA, LENGTH = APP_LENGTH }

SECTIONS {
    .app APP_VMA : {
        KEEP(*(.text.entry))
        EXCLUDE_FILE(*aircopy_ui.o *transfer_air_rx_hash.o
                     *transfer_air_rx_data.o *transfer_air_tx.o
                     *transfer_cable_rx_hash.o *transfer_cable_rx_data.o
                     *transfer_cable_tx.o
                     *transfer_flash_rx.o *transfer_flash_tx.o) *(.text .text.*)
        EXCLUDE_FILE(*aircopy_ui.o *transfer_air_rx_hash.o
                     *transfer_air_rx_data.o *transfer_air_tx.o
                     *transfer_cable_rx_hash.o *transfer_cable_rx_data.o
                     *transfer_cable_tx.o
                     *transfer_flash_rx.o *transfer_flash_tx.o) *(.rodata .rodata.*)
        . = ALIGN(4);
        *(.data .data.*)
        . = ALIGN(4);
        *(.bss .bss.* COMMON)
        . = ALIGN(4);
    } > APP

    __app_end = .;
    ASSERT(__app_end <= LEAF_WIN_VMA, "AirCopy root overlaps the transfer window")
    ASSERT(LEAF_WIN_SIZE % 4 == 0, "AirCopy leaf window must be word-aligned")

    OVERLAY LEAF_WIN_VMA : NOCROSSREFS {
        .leaf0 { *aircopy_ui.o(.text .text.* .rodata .rodata.*) }
        .leaf1 { *transfer_air_rx_hash.o(.text .text.* .rodata .rodata.*) }
        .leaf2 { *transfer_air_rx_data.o(.text .text.* .rodata .rodata.*) }
        .leaf3 { *transfer_air_tx.o(.text .text.* .rodata .rodata.*) }
        .leaf4 { *transfer_cable_rx_hash.o(.text .text.* .rodata .rodata.*) }
        .leaf5 { *transfer_cable_rx_data.o(.text .text.* .rodata .rodata.*) }
        .leaf6 { *transfer_cable_tx.o(.text .text.* .rodata .rodata.*) }
        .leaf7 { *transfer_flash_rx.o(.text .text.* .rodata .rodata.*) }
        .leaf8 { *transfer_flash_tx.o(.text .text.* .rodata .rodata.*) }
    } > APP

    /DISCARD/ : { *(.ARM.exidx*) *(.ARM.extab*) *(.eh_frame*) *(.comment) *(.note.*) }
}
