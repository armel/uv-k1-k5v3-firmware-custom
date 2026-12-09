/*
******************************************************************************
**

**  File        : LinkerScript.ld
**
**  Author		: Puya_HC
**
**  Abstract    : Linker script for PY32F071xB series
**                128Kbytes FLASH and 16Kbytes RAM
**
**                Set heap size, stack size and stack location according
**                to application requirements.
**
**                Set memory bank area and size if external memory is used.
**
**  Target      : Puya PY32
**
**  Distribution: The file is distributed “as is,” without any warranty
**                of any kind.
**
*****************************************************************************
** @attention
**
** <h2><center>&copy; COPYRIGHT(c) 2019 Puya Semiconductor</center></h2>
**
** Redistribution and use in source and binary forms, with or without modification,
** are permitted provided that the following conditions are met:
**   1. Redistributions of source code must retain the above copyright notice,
**      this list of conditions and the following disclaimer.
**   2. Redistributions in binary form must reproduce the above copyright notice,
**      this list of conditions and the following disclaimer in the documentation
**      and/or other materials provided with the distribution.
**   3. Neither the name of Puya Semiconductor nor the names of its contributors
**      may be used to endorse or promote products derived from this software
**      without specific prior written permission.
**
** THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS"
** AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
** IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE ARE
** DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT HOLDER OR CONTRIBUTORS BE LIABLE
** FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL
** DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR
** SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER
** CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY,
** OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE
** OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
**
*****************************************************************************
*/

/* Entry Point */
ENTRY(Reset_Handler)

/* Highest address of the user mode stack */
_estack = ORIGIN(RAM) + LENGTH(RAM);    /* end of RAM */
/* Generate a link error if heap and stack don't fit into RAM */
/* ENABLE_NO_HEAP passes --defsym=__min_heap_size=0 to drop the reserved heap
 * (no malloc/sbrk is linked); default stays 0x200 otherwise. */
_Min_Heap_Size = DEFINED(__min_heap_size) ? __min_heap_size : 0x200;      /* required amount of heap  */
_Min_Stack_Size = 0x400; /* required amount of stack */

/* Specify the memory areas */
MEMORY
{
RAM (xrw)      : ORIGIN = 0x20000000, LENGTH = 16K
FLASH (rx)      : ORIGIN = 0x08002800, LENGTH = 118K
/* Firmware assets (ENABLE_FEAT_F4HWN_FW_ASSETS): link-only addresses that do
   not exist on the MCU. The section is stripped from the .bin/.hex images and
   shipped as an asset pack instead (see App/fw_assets.h). 16 KiB zone minus
   the 32-byte pack header. */
FW_ASSETS (r)   : ORIGIN = 0x90000000, LENGTH = 16K - 32
}

/* Define output sections */
SECTIONS
{
  /* The startup code goes first into FLASH */
  .isr_vector :
  {
    . = ALIGN(4);
    KEEP(*(.isr_vector)) /* Startup code */
    . = ALIGN(4);
  } >FLASH

  /* The program code and other data goes into FLASH */
  .text :
  {
    . = ALIGN(4);
    *(.text)           /* .text sections (code) */
    *(.text*)          /* .text* sections (code) */
    *(.glue_7)         /* glue arm to thumb code */
    *(.glue_7t)        /* glue thumb to arm code */
    *(.eh_frame)

    KEEP (*(.init))
    KEEP (*(.fini))

    . = ALIGN(4);
    _etext = .;        /* define a global symbols at end of code */
  } >FLASH

  /* Constant data goes into FLASH */
  .rodata :
  {
    . = ALIGN(4);
    *(.rodata)         /* .rodata sections (constants, strings, etc.) */
    *(.rodata*)        /* .rodata* sections (constants, strings, etc.) */
    . = ALIGN(4);
  } >FLASH

  /* GNU build-id (linked with --build-id=md5 when firmware assets are on):
     identifies this exact build, so the firmware only accepts the asset pack
     produced by the same link. */
  .note.gnu.build-id :
  {
    . = ALIGN(4);
    __fw_build_id = .;
    KEEP(*(.note.gnu.build-id))
  } >FLASH

  /* Firmware assets, read through FW_ASSETS_Read() only. */
  .fw_assets :
  {
    __fw_assets_start = .;
    *(.fw_assets)
    *(.fw_assets.*)
    __fw_assets_end = .;
  } >FW_ASSETS

  .ARM.extab   : { *(.ARM.extab* .gnu.linkonce.armextab.*) } >FLASH
  .ARM : {
    __exidx_start = .;
    *(.ARM.exidx*)
    __exidx_end = .;
  } >FLASH

  .preinit_array     :
  {
    PROVIDE_HIDDEN (__preinit_array_start = .);
    KEEP (*(.preinit_array*))
    PROVIDE_HIDDEN (__preinit_array_end = .);
  } >FLASH
  .init_array :
  {
    PROVIDE_HIDDEN (__init_array_start = .);
    KEEP (*(SORT(.init_array.*)))
    KEEP (*(.init_array*))
    PROVIDE_HIDDEN (__init_array_end = .);
  } >FLASH
  .fini_array :
  {
    PROVIDE_HIDDEN (__fini_array_start = .);
    KEEP (*(SORT(.fini_array.*)))
    KEEP (*(.fini_array*))
    PROVIDE_HIDDEN (__fini_array_end = .);
  } >FLASH

  /* used by the startup to initialize data */
  _sidata = LOADADDR(.data);

  /* Initialized data sections goes into RAM, load LMA copy after code */
  .data :
  {
    . = ALIGN(4);
    _sdata = .;        /* create a global symbol at data start */

    *(.RamFunc)        /* functions that must execute from RAM (e.g. internal */
    *(.RamFunc*)       /* flash reprogramming); copied to RAM with .data      */

    *(.data)           /* .data sections */
    *(.data*)          /* .data* sections */

    . = ALIGN(4);
    _edata = .;        /* define a global symbol at data end */
  } >RAM AT> FLASH

  /* CherryUSB state is zero-initialized RAM. Keep it out of the FLASH load
     image and include it in the range cleared by the startup BSS loop. */
  .noncacheable (NOLOAD) :
  {
    . = ALIGN(4);
    _sbss = .;
    __bss_start__ = _sbss;
    *(.noncacheable)
    *(.noncacheable*)
    . = ALIGN(4);
  } >RAM

  /* Optional multiboot overlay. The restore stub is linked at the same RAM
     address as the 4 KiB PY25Q16 sector cache, but its load image remains in
     FLASH and is copied into the cache only immediately before reflashing.

     The VMA is PINNED to a fixed RAM address (ORIGIN + 0x280) so a single
     overlay-app blob runs on EVERY preset: without pinning, the sector-cache
     VMA shifts with the per-preset .data size (Fusion 0x1dc, Transfer/Max 0x1e0,
     ...), and a blob linked for one preset is refused by the loader's VMA guard
     on another. 0x280 clears the ~0x1ec of RAM used before it; the assert fails
     loudly (raise the anchor) if a preset ever needs more. */
  ASSERT((ADDR(.noncacheable) + SIZEOF(.noncacheable)) <= (ORIGIN(RAM) + 0x280),
         "RAM before the overlay exceeds the fixed 0x280 anchor - raise MB_OVERLAY_VMA")
  OVERLAY (ORIGIN(RAM) + 0x280) : NOCROSSREFS AT (LOADADDR(.data) + SIZEOF(.data))
  {
    .mb_ramfunc
    {
      . = ALIGN(4);
      __mb_ramfunc_start = .;
      KEEP(*(.MBRamFunc))
      KEEP(*(.MBRamFunc*))
      . = ALIGN(4);
      __mb_ramfunc_end = .;
    }

    .mb_workspace
    {
      . = ALIGN(4);
      __mb_workspace_start = .;
      KEEP(*(.bss.mb_workspace))
      KEEP(*(.bss.mb_workspace*))
      . = ALIGN(4);
      __mb_workspace_end = .;
    }
  } >RAM

  __mb_ramfunc_load_start = LOADADDR(.mb_ramfunc);
  __mb_ramfunc_size = SIZEOF(.mb_ramfunc);
  __mb_workspace_size = SIZEOF(.mb_workspace);

  ASSERT(__mb_ramfunc_size <= __mb_workspace_size,
         "Multiboot RAM stub does not fit in PY25Q16 sector-cache overlay")
  ASSERT((__mb_ramfunc_size == 0) || (__mb_workspace_size == 0x1000),
         "Multiboot overlay workspace is not the 4 KiB sector cache")
  ASSERT((__mb_ramfunc_size == 0) ||
         (ADDR(.mb_ramfunc) == ADDR(.mb_workspace)),
         "Multiboot RAM stub and workspace do not share the same VMA")
  ASSERT((__mb_ramfunc_size == 0) ||
         (LOADADDR(.mb_ramfunc) != ADDR(.mb_ramfunc)),
         "Multiboot RAM stub load and execution addresses must differ")
  ASSERT((LOADADDR(.mb_ramfunc) + SIZEOF(.mb_ramfunc)) <=
         (ORIGIN(FLASH) + LENGTH(FLASH)),
         "FLASH overflowed by multiboot RAM-stub load image")

  /* .mb_ramfunc is the final section with a FLASH load image. The
     noncacheable and workspace sections are NOLOAD storage in RAM only. */
  _eflash_used = LOADADDR(.mb_ramfunc) + SIZEOF(.mb_ramfunc);
  
  /* Uninitialized data section */
  . = ALIGN(4);
  .bss :
  {
    /* _sbss starts at .noncacheable so startup also clears the USB state,
       overlay workspace and alignment gaps before reaching this section. */
    *(.bss)
    *(.bss*)
    *(COMMON)

    . = ALIGN(4);
  } >RAM

  /* Resident APRS RX buffers (app/aprs.c), the last static RAM, right below
     the stack. An overlay app runs with APRS RX suspended and its stack may
     grow down into them, as into this RAM before resident APRS took it: the
     firmware rebuilds them before decoding again (the frames are in flash).
     Inside _sbss.._ebss, so startup clears them and the RAM figures and the
     stack watermark count them as used; an app that reaches them reads 0 free
     stack in System Info. NOLOAD: zero-initialized, never in the FLASH image. */
  .aprs_shared (NOLOAD) :
  {
    . = ALIGN(4);
    __aprs_shared_start = .;
    *(.aprs_shared)
    *(.aprs_shared*)
    . = ALIGN(4);
    __aprs_shared_end = .;
    _ebss = .;         /* define a global symbol at bss end */
    __bss_end__ = _ebss;
  } >RAM

  /* User_heap_stack section, used to check that there is enough RAM left */
  ._user_heap_stack :
  {
    . = ALIGN(8);
    PROVIDE ( end = . );
    PROVIDE ( _end = . );
    . = . + _Min_Heap_Size;
    . = . + _Min_Stack_Size;
    . = ALIGN(8);
  } >RAM

  

  /* Remove information from the standard libraries */
  /DISCARD/ :
  {
    libc.a ( * )
    libm.a ( * )
    libgcc.a ( * )
  }

  .ARM.attributes 0 : { *(.ARM.attributes) }
}
